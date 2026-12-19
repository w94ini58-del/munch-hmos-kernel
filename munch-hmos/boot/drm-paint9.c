/*
 * drm-paint3.c —— 走“正确地”GETRESOURCES 拿真实 id 的方案。
 * 上一版（drm-paint2.c）暴力 1..4095 探测 GETCONNECTOR 全部 -ENOENT，
 * 但 GETRESOURCES 的 count_crtcs/count_connectors 都是 2，说明 idr 里确实有对象，
 * 只是 id 不在暴力范围内（或那台机器上 id 分配带偏移）。这里直接读 id 数组。
 *
 * 内核语义核对（4.19.325，drivers/gpu/drm/drm_mode_config.c::drm_mode_getresources）：
 *   if (count < card_res->count_xxx && put_user(id, ptr + count)) -> 只有 count 足够才写；
 *   指针为 NULL 且 count>=1 会 -EFAULT（v6 就死在这）。所以这里三组指针全部给真实数组、
 *   count 全部给 8。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <dirent.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef uint16_t u16;

struct modeinfo {
	u32 clock;
	u16 hdisplay, hsync_start, hsync_end, htotal, hskew;
	u16 vdisplay, vsync_start, vsync_end, vtotal, vscan;
	u32 vrefresh;
	u32 flags;
	u32 type;
	char name[32];
};

struct card_res {
	u64 fb_ptr, crtc_ptr, conn_ptr, enc_ptr;
	u32 count_fbs, count_crtcs, count_conns, count_encs;
	u32 min_w, max_w, min_h, max_h;
};

struct get_conn {
	u64 enc_ptr, modes_ptr, props_ptr, prop_vals_ptr;
	u32 count_modes, count_props, count_encs;
	u32 encoder_id, connector_id, connector_type, connector_type_id;
	u32 connection, mm_w, mm_h, subpixel, pad;
};

struct get_enc {
	u32 encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones;
};

struct create_dumb {
	u32 height, width, bpp, flags, handle, pitch;
	u64 size;
};

struct map_dumb {
	u32 handle, pad;
	u64 offset;
};

struct fb_cmd {
	u32 fb_id, width, height, pitch, bpp, depth, handle;
};

struct crtc_set {
	u64 set_conns_ptr;
	u32 count_conns, crtc_id, fb_id, x, y, gamma_size, mode_valid;
	struct modeinfo mode;
};

#define IOR(nr, t) _IOWR('d', nr, t)
#define DRM_GETRES  IOR(0xA0, struct card_res)
#define DRM_GETCRTC IOR(0xA1, struct crtc_set)
#define DRM_SETCRTC IOR(0xA2, struct crtc_set)
#define DRM_GETENC  IOR(0xA6, struct get_enc)
#define DRM_GETCONN IOR(0xA7, struct get_conn)
#define DRM_ADDFB   IOR(0xAE, struct fb_cmd)
#define DRM_CREATE_DUMB IOR(0xB2, struct create_dumb)
#define DRM_MAP_DUMB    IOR(0xB3, struct map_dumb)

typedef char _chk_res[(sizeof(struct card_res) == 64) ? 1 : -1];
typedef char _chk_conn[(sizeof(struct get_conn) == 80) ? 1 : -1];
typedef char _chk_enc[(sizeof(struct get_enc) == 20) ? 1 : -1];
typedef char _chk_dumb[(sizeof(struct create_dumb) == 32) ? 1 : -1];
typedef char _chk_map[(sizeof(struct map_dumb) == 16) ? 1 : -1];
typedef char _chk_fb[(sizeof(struct fb_cmd) == 28) ? 1 : -1];
typedef char _chk_mode[(sizeof(struct modeinfo) == 68) ? 1 : -1];
typedef char _chk_crtc[(sizeof(struct crtc_set) == 104) ? 1 : -1];

extern void init_log(const char *s);

static int gi_fd = -1;

static void L(const char *fmt, ...)
{
	char b[400];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	init_log(b);
}

static void grep_file(const char *path, const char *a, const char *b, int maxn)
{
	FILE *f = fopen(path, "r");
	char line[512];
	int n = 0;

	if (!f) {
		L("  %s: open fail\n", path);
		return;
	}
	while (fgets(line, sizeof(line), f) && n < maxn) {
		size_t k;

		if (!strstr(line, a) && (!b || !strstr(line, b)))
			continue;
		k = strlen(line);
		while (k && (line[k - 1] == '\n' || line[k - 1] == '\r'))
			line[--k] = 0;
		L("  %s\n", line);
		n++;
	}
	fclose(f);
}

static double read_uptime(void)
{
	FILE *f = fopen("/proc/uptime", "r");
	double v = -1.0;

	if (!f)
		return -1.0;
	if (fscanf(f, "%lf", &v) != 1)
		v = -1.0;
	fclose(f);
	return v;
}

/* regulator_late_cleanup 在内核 init 后约 33s 会关掉无 consumer 的 panel 电源 */
static void wait_uptime(double target)
{
	int i;

	for (i = 0; i < 120; i++) {
		double u = read_uptime();

		if (u < 0 || u >= target)
			break;
		sleep(1);
	}
}

static void uptime_tag(const char *tag)
{
	FILE *f = fopen("/proc/uptime", "r");
	char b[64];

	if (!f) {
		L("[up] %s: n/a\n", tag);
		return;
	}
	if (!fgets(b, sizeof(b), f))
		b[0] = 0;
	fclose(f);
	L("[up] %s @ %s", tag, b);
}


static void dump_reg(const char *tag)
{
	DIR *d = opendir("/sys/class/regulator");
	struct dirent *e;
	char path[160], buf[80], nm[64];
	int fd, n, cnt = 0;

	L("[reg] --- %s ---\n", tag);
	if (!d) {
		L("[reg] opendir fail\n");
		return;
	}
	while ((e = readdir(d)) && cnt < 40) {
		if (strncmp(e->d_name, "regulator", 9))
			continue;
		snprintf(path, sizeof(path), "/sys/class/regulator/%s/name", e->d_name);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		n = (int)read(fd, nm, sizeof(nm) - 1);
		close(fd);
		if (n <= 0)
			continue;
		nm[n] = 0;
		while (n > 0 && (nm[n - 1] == '\n' || nm[n - 1] == '\r'))
			nm[--n] = 0;
		if (!strstr(nm, "panel") && !strstr(nm, "disp") && !strstr(nm, "oled") &&
		    !strstr(nm, "vci") && !strstr(nm, "vddio"))
			continue;
		snprintf(path, sizeof(path), "/sys/class/regulator/%s/state", e->d_name);
		buf[0] = 0;
		fd = open(path, O_RDONLY);
		if (fd >= 0) {
			int k = (int)read(fd, buf, sizeof(buf) - 1);
			close(fd);
			if (k <= 0) {
				buf[0] = 0;
			} else {
				buf[k] = 0;
				while (k > 0 && (buf[k - 1] == '\n' || buf[k - 1] == '\r'))
					buf[--k] = 0;
			}
		}
		L("[reg] %-28s %s\n", nm, buf);
		cnt++;
	}
	closedir(d);
}


static void dyndbg_on(void)
{
	static const char *ds[] = {
		"file dsi_drm.c +p",
		"file sde_encoder.c +p",
		"file sde_connector.c +p",
		"file dsi_display.c +p",
	};
	int i, fd;

	for (i = 0; i < 4; i++) {
		fd = open("/sys/kernel/debug/dynamic_debug/control", O_WRONLY);
		if (fd < 0) {
			L("[dbg] dyndbg open fail: %s\n", strerror(errno));
			return;
		}
		{
			ssize_t w = write(fd, ds[i], strlen(ds[i]));
			L("[dbg] %s -> %d\n", ds[i], (int)w);
		}
		close(fd);
	}
}

static void kmsg_tail(const char *a, const char *b, int maxn)
{
	static char ring[24][256];
	int n = 0, i, fd, k = 0, cnt = 0;
	static char buf[4096];

	fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		L("[kmsg] open fail: %s\n", strerror(errno));
		return;
	}
	while (cnt < 6000) {
		ssize_t r = read(fd, buf, sizeof(buf) - 1);

		if (r <= 0)
			break;
		cnt++;
		buf[r] = 0;
		{
			char *line = buf;
			char *nl;

			while (line && *line) {
				nl = strchr(line, '\n');
				if (nl)
					*nl = 0;
				if ((strstr(line, a) || (b && strstr(line, b))) &&
				    strlen(line) < 250) {
					strncpy(ring[k % 24], line, 255);
					ring[k % 24][255] = 0;
					k++;
					if (k > 24)
						n = 24;
					else
						n = k;
				}
				if (!nl)
					break;
				line = nl + 1;
			}
		}
	}
	close(fd);
	L("[kmsg] matched=%d\n", k);
	for (i = 0; i < n; i++) {
		int idx = (k - n + i) % 24;

		if (idx < 0)
			idx += 24;
		L("[k] %s\n", ring[idx]);
	}
}


static void paint_bands(void *map, unsigned int w, unsigned int h, unsigned int pitch)
{
	static const unsigned int cols[6] = {
		0x00ff0000, 0x0000ff00, 0x000000ff,
		0x00ffffff, 0x0000ffff, 0x00ff00ff,
	};
	unsigned int y, x, band = h / 6 + 1;
	unsigned int *row;

	if (!map || !pitch)
		return;
	for (y = 0; y < h; y++) {
		unsigned int c = cols[(y / band) > 5 ? 5 : (y / band)];

		row = (unsigned int *)((char *)map + (size_t)y * pitch);
		for (x = 0; x < w; x++)
			row[x] = c;
	}
}

static void bl_max(void)
{
	int fd;
	char p[96];
	int i;

	for (i = 0; i < 4; i++) {
		snprintf(p, sizeof(p), "/sys/class/backlight/backlight%d/brightness", i);
		fd = open(p, O_WRONLY);
		if (fd < 0)
			continue;
		write(fd, "2047", 4);
		close(fd);
		L("[bl] wrote 2047 -> %s\n", p);
	}
}

static void dump_file(const char *path)
{
	char b[128];
	int fd, n;

	fd = open(path, O_RDONLY);
	if (fd < 0) {
		L("  %s: open fail %s\n", path, strerror(errno));
		return;
	}
	n = (int)read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n < 0)
		n = 0;
	b[n] = 0;
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r'))
		b[--n] = 0;
	L("  %s: %s\n", path, b);
}

int drm_paint(void)
{
	static struct modeinfo modes[8][4];
	struct get_conn conns[8];
	u32 res_fbs[8], res_crtcs[8], res_conns[8], res_encs[8];
	u32 ncrtc = 0, nconn = 0, target = 0xffff, i, k;
	struct card_res res;
	int ok = -1;

	wait_uptime(40.0);
	dyndbg_on();
	dump_reg("before setcrtc");
	uptime_tag("drm start");
	gi_fd = open("/dev/dri/card0", O_RDWR);
	if (gi_fd < 0) {
		L("[drm] open card0 fail: %s\n", strerror(errno));
		return -1;
	}

	memset(&res, 0, sizeof(res));
	res.fb_ptr = (u64)(uintptr_t)res_fbs;
	res.crtc_ptr = (u64)(uintptr_t)res_crtcs;
	res.conn_ptr = (u64)(uintptr_t)res_conns;
	res.enc_ptr = (u64)(uintptr_t)res_encs;
	res.count_fbs = 8;
	res.count_crtcs = 8;
	res.count_conns = 8;
	res.count_encs = 8;
	if (ioctl(gi_fd, DRM_GETRES, &res)) {
		L("[drm] GETRESOURCES fail: %s\n", strerror(errno));
		close(gi_fd);
		return -1;
	}
	L("[drm] res: fb=%u crtc=%u conn=%u enc=%u range %ux%u..%ux%u\n",
	  res.count_fbs, res.count_crtcs, res.count_conns, res.count_encs,
	  res.min_w, res.min_h, res.max_w, res.max_h);

	ncrtc = res.count_crtcs > 8 ? 8 : res.count_crtcs;
	for (i = 0; i < ncrtc; i++)
		L("[drm] crtc[%u] id=%u\n", i, res_crtcs[i]);
	for (i = 0; i < res.count_encs && i < 8; i++)
		L("[drm] enc[%u] id=%u\n", i, res_encs[i]);

	for (i = 0; i < res.count_conns && i < 8 && nconn < 8; i++) {
		struct get_conn c;

		memset(&c, 0, sizeof(c));
		c.connector_id = res_conns[i];
		if (ioctl(gi_fd, DRM_GETCONN, &c)) {
			L("[drm] conn id=%u GETCONN fail: %s\n", res_conns[i], strerror(errno));
			continue;
		}
		L("[drm] conn id=%u type=%u/%u conn=%u modes=%u encs=%u enc=%u %ux%u\n",
		  c.connector_id, c.connector_type, c.connector_type_id, c.connection,
		  c.count_modes, c.count_encs, c.encoder_id, c.mm_w, c.mm_h);

		if (c.count_modes) {
			u32 nm = c.count_modes > 4 ? 4 : c.count_modes;

			memset(&modes[nconn][0], 0, sizeof(modes[nconn]));
			c.modes_ptr = (u64)(uintptr_t)&modes[nconn][0];
			c.count_modes = nm;
			c.count_props = 0;
			c.props_ptr = 0;
			c.prop_vals_ptr = 0;
			c.connector_id = res_conns[i];
			c.count_encs = 0;
			c.enc_ptr = 0;
			if (ioctl(gi_fd, DRM_GETCONN, &c)) {
				L("[drm] conn id=%u get modes fail: %s\n", res_conns[i], strerror(errno));
				continue;
			}
			L("[drm]   mode0 %s %ux%u@%u clk=%u\n", modes[nconn][0].name,
			  modes[nconn][0].hdisplay, modes[nconn][0].vdisplay,
			  modes[nconn][0].vrefresh, modes[nconn][0].clock);
		}
		conns[nconn] = c;
		nconn++;
	}

	for (i = 0; i < nconn; i++) {
		if (conns[i].connection && conns[i].connector_type == 16 &&
		    conns[i].count_modes) {
			target = i;
			break;
		}
	}
	if (target == 0xffff) {
		for (i = 0; i < nconn; i++) {
			if (conns[i].connection && conns[i].connector_type != 18 &&
			    conns[i].count_modes) {
				target = i;
				break;
			}
		}
	}
	if (target == 0xffff) {
		L("[drm] no usable connector (nconn=%u)\n", nconn);
		close(gi_fd);
		return -1;
	}
	L("[drm] target conn id=%u\n", conns[target].connector_id);

	{
		struct modeinfo m = modes[target][0];
		struct create_dumb d;
		struct map_dumb mp;
		struct fb_cmd fb;
		void *map;

		if (m.hdisplay == 0 || m.vdisplay == 0) {
			L("[drm] mode empty, abort\n");
			close(gi_fd);
			return -1;
		}

		memset(&d, 0, sizeof(d));
		d.width = m.hdisplay;
		d.height = m.vdisplay;
		d.bpp = 32;
		if (ioctl(gi_fd, DRM_CREATE_DUMB, &d)) {
			L("[drm] CREATE_DUMB %ux%u fail: %s\n", d.width, d.height, strerror(errno));
			close(gi_fd);
			return -1;
		}
		L("[drm] dumb handle=%u pitch=%u size=%llu\n", d.handle, d.pitch,
		  (unsigned long long)d.size);

		memset(&mp, 0, sizeof(mp));
		mp.handle = d.handle;
		if (ioctl(gi_fd, DRM_MAP_DUMB, &mp)) {
			L("[drm] MAP_DUMB fail: %s\n", strerror(errno));
			close(gi_fd);
			return -1;
		}
		map = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, gi_fd, mp.offset);
		if (map == MAP_FAILED) {
			L("[drm] mmap fail: %s\n", strerror(errno));
			close(gi_fd);
			return -1;
		}
		memset(map, 0xff, (size_t)d.size);
		paint_bands(map, d.width, d.height, d.pitch);
		msync(map, (size_t)d.size, MS_SYNC);

		memset(&fb, 0, sizeof(fb));
		fb.width = d.width;
		fb.height = d.height;
		fb.pitch = d.pitch;
		fb.bpp = 32;
		fb.depth = 24;
		fb.handle = d.handle;
		if (ioctl(gi_fd, DRM_ADDFB, &fb)) {
			L("[drm] ADDFB fail: %s\n", strerror(errno));
			close(gi_fd);
			return -1;
		}
		L("[drm] fb_id=%u\n", fb.fb_id);

		for (k = 0; k < ncrtc; k++) {
			u32 one = conns[target].connector_id;
			struct crtc_set cs;

			memset(&cs, 0, sizeof(cs));
			cs.set_conns_ptr = (u64)(uintptr_t)&one;
			cs.count_conns = 1;
			cs.crtc_id = res_crtcs[k];
			cs.fb_id = fb.fb_id;
			cs.x = 0;
			cs.y = 0;
			cs.mode_valid = 1;
			memcpy(&cs.mode, &m, sizeof(m));
			if (ioctl(gi_fd, DRM_SETCRTC, &cs)) {
				L("[drm] SETCRTC crtc=%u fail: %s\n", res_crtcs[k], strerror(errno));
				continue;
			}
			L("[drm] SETCRTC crtc=%u ok (mode %ux%u)\n", res_crtcs[k], m.hdisplay, m.vdisplay);
			ok = 0;
			break;
		}
	}

	if (ok == 0) {
		uptime_tag("after setcrtc");
		{
			int fd2 = open("/sys/class/drm/card0-DSI-1/dpms", O_WRONLY);
			if (fd2 >= 0) {
				int w1;
				int w2;

				w1 = (int)write(fd2, "Off", 3);
				sleep(1);
				lseek(fd2, 0, SEEK_SET);
				w2 = (int)write(fd2, "On", 2);
				L("[drm] dpms cycle w=%d,%d\n", w1, w2);
				close(fd2);
			} else {
				L("[drm] dpms open fail: %s\n", strerror(errno));
			}
		}
		sleep(2);
		uptime_tag("after 2s");
		dump_reg("t0");
		bl_max();
		dump_file("/sys/kernel/debug/dri/0/state");
		sleep(3);
		dump_reg("t3");
		sleep(5);
		dump_reg("t8");
		kmsg_tail("regulator", "panel", 25);
		dump_file("/sys/class/drm/card0-DSI-1/enabled");
		dump_file("/sys/class/drm/card0-DSI-1/status");
		dump_file("/sys/class/drm/card0-DSI-1/dpms");
		dump_file("/sys/class/drm/card0-DSI-1/modes");
		L("[drm] --- regulator summary ---\n");
		grep_file("/sys/kernel/debug/regulator/regulator_summary", "panel", "disp_", 16);
		L("[drm] --- debugfs DSI-1 ---\n");
		grep_file("/sys/kernel/debug/dri/0/DSI-1", "enabled", "mode", 8);
	} else {
		L("[drm] all crtc attempts failed\n");
	}
	close(gi_fd);
	return ok;
}
