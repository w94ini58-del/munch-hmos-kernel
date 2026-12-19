/*
 * munch-hmos 极简 init v5（PID 1）
 * v5 = v4d + 主动点亮屏幕：
 *   1) 列 backlight / leds 节点并把亮度顶到 max
 *   2) 对 /dev/fb0 做 unblank + FBIOPUT_VSCREENINFO（等价 drm_fb_helper_set_par，会真正 commit 一次 modeset）
 *   3) mmap fb0 刷成纯白，用肉眼区分「屏没亮」和「亮了但没内容」
 *   4) 打完再 dump 一次 connector enabled / backlight 亮度，形成闭环证据
 * 只读不写 flash，不动任何分区。
 */
/* 不要 _GNU_SOURCE：会拉进 linux/errno.h，交叉环境没 asm/ 头 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <poll.h>
#include <time.h>
#include <sys/syscall.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

static int c0 = -1, gs = -1;
static int lf = -1;	/* /data 上的日志文件，串口没枚举也能取证据 */
static char bl_path[128];	/* 主背光节点，省电用 */
static int  bl_max = 2047;

extern int drm_paint(void);
extern int touch_read(int seconds);
extern int binder_test(void);
extern int erofs_test(const char *img);
extern int ohos_boot(const char *img);
void init_log(const char *s);

static void put(const char *s)
{
	size_t n = strlen(s);
	if (c0 >= 0)
		write(c0, s, n);
	if (gs >= 0)
		write(gs, s, n);
	if (lf >= 0)
		(void)!write(lf, s, n);
}

static void putf(const char *fmt, ...)
{
	char b[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	put(b);
}

void init_log(const char *s)
{
	put(s);
}

static void mnt(const char *dev, const char *tgt, const char *fst, unsigned long fl, const char *data)
{
	mkdir(tgt, 0755);
	if (mount(dev, tgt, fst, fl, data) && errno != EBUSY)
		putf("[init] mount %s -> %s 失败: %s\n", fst, tgt, strerror(errno));
}

/*
 * v33：userdata 直接挂到 /data（不再是 /udata）。
 * 这样做的好处是鸿蒙 userland 里 hilogd 写的 /data/log/hilog/* 落在真分区上，
 * 回 Android 后 adb pull 就能拿到，不用靠串口。
 * 挂不上就静默跳过，绝不影响启动。
 */
static void boot_file_log(void)
{
	const char *dev = "/dev/block/by-name/userdata";

	mnt(dev, "/data", "f2fs", 0, NULL);
	if (access("/data/media/0", F_OK))
		mnt(dev, "/data", "ext4", 0, NULL);
	if (access("/data/media/0", F_OK))
		return;
	lf = open("/data/media/0/munch-boot.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

static void reboot_bootloader(void)
{
	put("\n[init] reboot -> bootloader（回 fastboot 继续下一轮）\n");
	sync();
	syscall(SYS_reboot, 0xfee1dead, 672274793, 0xa1b2c3d4, "bootloader");
	syscall(SYS_reboot, 0xfee1dead, 672274793, 0x01234567, NULL);
}

static void start_watchdog(long secs)
{
	pid_t pid = fork();

	if (pid == 0) {
		sleep((unsigned)secs);
		put("\n[init] 硬超时到点，自动回 bootloader\n");
		sync();
		syscall(SYS_reboot, 0xfee1dead, 672274793, 0xa1b2c3d4, "bootloader");
		syscall(SYS_reboot, 0xfee1dead, 672274793, 0x01234567, NULL);
		_exit(0);
	}
}

static void wr(const char *p, const char *s)
{
	int f = open(p, O_WRONLY);

	if (f < 0)
		return;
	if (write(f, s, strlen(s)) < 0)
		;
	close(f);
}

static int udc_name(char *out, size_t n)
{
	DIR *d = opendir("/sys/class/udc");
	struct dirent *e;
	int ok = 0;

	if (!d)
		return 0;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		snprintf(out, n, "%s", e->d_name);
		ok = 1;
		break;
	}
	closedir(d);
	return ok;
}

static void gadget_setup(void)
{
	static const char *G = "/sys/kernel/config/usb_gadget/g1";
	char base[512], udc[128];

	mnt("none", "/sys/kernel/config", "configfs", 0, NULL);
	if (access("/sys/kernel/config/usb_gadget", F_OK)) {
		put("[init] 内核没有 configfs/usb_gadget（USB_CONFIGFS 未开）\n");
		return;
	}
	mkdir(G, 0755);
	snprintf(base, sizeof(base), "%s/idVendor", G);
	wr(base, "0x0483");
	snprintf(base, sizeof(base), "%s/idProduct", G);
	wr(base, "0x5740");
	snprintf(base, sizeof(base), "%s/bcdUSB", G);
	wr(base, "0x0200");
	snprintf(base, sizeof(base), "%s/bcdDevice", G);
	wr(base, "0x0100");

	mkdir("/sys/kernel/config/usb_gadget/g1/strings/0x409", 0755);
	wr("/sys/kernel/config/usb_gadget/g1/strings/0x409/serialnumber", "munchk001");
	wr("/sys/kernel/config/usb_gadget/g1/strings/0x409/manufacturer", "munch-hmos");
	wr("/sys/kernel/config/usb_gadget/g1/strings/0x409/product", "munch kernel console");

	mkdir("/sys/kernel/config/usb_gadget/g1/configs/c.1", 0755);
	mkdir("/sys/kernel/config/usb_gadget/g1/configs/c.1/strings/0x409", 0755);
	wr("/sys/kernel/config/usb_gadget/g1/configs/c.1/strings/0x409/configuration", "acm");
	wr("/sys/kernel/config/usb_gadget/g1/configs/c.1/MaxPower", "500");

	if (mkdir("/sys/kernel/config/usb_gadget/g1/functions/acm.GS0", 0755) && errno != EEXIST) {
		putf("[init] 建 functions/acm.GS0 失败: %s\n", strerror(errno));
		return;
	}
	if (symlink("/sys/kernel/config/usb_gadget/g1/functions/acm.GS0",
		    "/sys/kernel/config/usb_gadget/g1/configs/c.1/acm.GS0") && errno != EEXIST)
		putf("[init] 链接 acm.GS0 失败: %s\n", strerror(errno));

	if (!udc_name(udc, sizeof(udc))) {
		put("[init] /sys/class/udc 为空，没有 UDC\n");
		return;
	}
	putf("[init] 绑定 UDC = %s\n", udc);
	wr("/sys/kernel/config/usb_gadget/g1/UDC", udc);
}

static void dump_file(const char *p)
{
	char b[2048];
	int f = open(p, O_RDONLY), n;

	if (f < 0) {
		putf("  %s: <打不开 %s>\n", p, strerror(errno));
		return;
	}
	n = read(f, b, sizeof(b) - 1);
	close(f);
	if (n <= 0) {
		putf("  %s: <空>\n", p);
		return;
	}
	b[n] = 0;
	putf("  %s: %s\n", p, b);
}

static void dump_dir(const char *p)
{
	DIR *d = opendir(p);
	struct dirent *e;

	if (!d) {
		putf("  %s: <打不开>\n", p);
		return;
	}
	putf("  %s:", p);
	while ((e = readdir(d)))
		if (e->d_name[0] != '.')
			putf(" %s", e->d_name);
	put("\n");
	closedir(d);
}

/* ---------- 亮度：把能找到的 backlight / wled 全部顶到 max ---------- */
static void backlight_to_max(void)
{
	static const char *roots[2] = { "/sys/class/backlight", "/sys/class/leds" };
	int r;

	for (r = 0; r < 2; r++) {
		DIR *d = opendir(roots[r]);
		struct dirent *e;

		if (!d)
			continue;
		while ((e = readdir(d))) {
			char p[512], mx[64] = { 0 }, br[512];
			int f, n;

			if (e->d_name[0] == '.')
				continue;
			if (r == 1 && !strstr(e->d_name, "wled") && !strstr(e->d_name, "bl"))
				continue;
			snprintf(p, sizeof(p), "%s/%s/max_brightness", roots[r], e->d_name);
			f = open(p, O_RDONLY);
			if (f < 0)
				continue;
			n = read(f, mx, sizeof(mx) - 1);
			close(f);
			if (n <= 0)
				continue;
			mx[n] = 0;
			snprintf(br, sizeof(br), "%s/%s/brightness", roots[r], e->d_name);
			{
				char v[32];
				int val = atoi(mx);

				if (val <= 0)
					val = 2047;
				snprintf(v, sizeof(v), "%d", val);
				putf("[disp] 亮度 %s -> %s (max_brightness=%s)\n", br, v, mx);
				wr(br, v);
				/* v33：记住主背光节点，供省电降亮度用 */
				if (!bl_path[0] || strstr(e->d_name, "panel0")) {
					snprintf(bl_path, sizeof(bl_path), "%s", br);
					bl_max = val;
				}
			}
		}
		closedir(d);
	}
}

/* ---------- v33 省电：点亮 N 秒后把背光压到 pct% ---------- */
static void start_backlight_dim(int secs, int pct)
{
	pid_t pid;

	if (!bl_path[0])
		return;
	pid = fork();
	if (pid != 0)
		return;
	sleep((unsigned)secs);
	{
		char v[32];
		int val = bl_max * pct / 100;

		if (val < 1)
			val = 1;
		snprintf(v, sizeof(v), "%d", val);
		wr(bl_path, v);
	}
	_exit(0);
}

/* ---------- 主动触发一次 modeset，然后把 fb0 刷白 ---------- */
static int force_modeset_and_paint(void)
{
	struct fb_var_screeninfo vi;
	struct fb_fix_screeninfo fi;
	int f, rc;

	f = open("/dev/fb0", O_RDWR);
	if (f < 0) {
		putf("[disp] /dev/fb0 打不开: %s\n", strerror(errno));
		return -1;
	}

	rc = ioctl(f, FBIOBLANK, 0 /* FB_BLANK_UNBLANK */);
	putf("[disp] FBIOBLANK(UNBLANK) rc=%d errno=%d(%s)\n", rc, rc ? errno : 0, rc ? strerror(errno) : "ok");

	if (ioctl(f, FBIOGET_VSCREENINFO, &vi) == 0)
		putf("[disp] var: %ux%u virt %ux%u bpp=%u rot=%u\n",
		     vi.xres, vi.yres, vi.xres_virtual, vi.yres_virtual, vi.bits_per_pixel, vi.rotate);
	if (ioctl(f, FBIOGET_FSCREENINFO, &fi) == 0)
		putf("[disp] fix: id=%s line_length=%u smem_len=%u accel=%u\n",
		     fi.id, fi.line_length, fi.smem_len, fi.accel);

	/* 这一步等价 drm_fb_helper_set_par：会真的把 DSI 面板点起来 */
	vi.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	vi.xoffset = 0;
	vi.yoffset = 0;
	rc = ioctl(f, FBIOPUT_VSCREENINFO, &vi);
	putf("[disp] FBIOPUT_VSCREENINFO rc=%d errno=%d(%s)\n", rc, rc ? errno : 0, rc ? strerror(errno) : "ok");

	rc = ioctl(f, FBIOPAN_DISPLAY, &vi);
	putf("[disp] FBIOPAN_DISPLAY rc=%d errno=%d(%s)\n", rc, rc ? errno : 0, rc ? strerror(errno) : "ok");

	if (ioctl(f, FBIOGET_FSCREENINFO, &fi) == 0 && fi.smem_len > 0) {
		unsigned char *m = mmap(NULL, fi.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);

		if (m == MAP_FAILED) {
			putf("[disp] mmap 失败: %s\n", strerror(errno));
		} else {
			memset(m, 0xff, fi.smem_len);
			msync(m, fi.smem_len, MS_SYNC);
			munmap(m, fi.smem_len);
			putf("[disp] fb0 已刷成纯白，%u 字节\n", fi.smem_len);
		}
	}
	close(f);
	return 0;
}

static void disp_stage(void)
{
	put("\n================ 显示激活阶段 ================\n");
	dump_dir("/sys/class/backlight");
	dump_dir("/sys/class/leds");
	dump_file("/sys/class/drm/card0-DSI-1/enabled");
	backlight_to_max();
	put("[disp] 走 DRM setCRTC 直接点 DSI-1\n");
	drm_paint();
	/* touch 阶段在 main 里单独调用 */
	put("[disp] DRM 阶段结束，再试 fbdev 兜底\n");
	force_modeset_and_paint();
	backlight_to_max();
	put("--- 激活后状态 ---\n");
	dump_file("/sys/class/drm/card0-DSI-1/status");
	dump_file("/sys/class/drm/card0-DSI-1/enabled");
	put("================ 显示阶段结束 ================\n");
}

static void diag(void)
{
	put("\n================ munch-hmos 诊断开始 ================\n");
	dump_file("/proc/version");
	dump_file("/proc/cmdline");
	dump_file("/proc/fb");
	dump_file("/proc/uptime");
	dump_dir("/dev/dri");
	dump_dir("/sys/class/drm");
	dump_dir("/sys/class/graphics");
	dump_file("/sys/class/graphics/fb0/name");
	dump_file("/sys/class/graphics/fb0/virtual_size");
	dump_file("/sys/class/graphics/fb0/stride");
	dump_file("/sys/class/graphics/fb0/bits_per_pixel");
	dump_file("/sys/class/graphics/fb0/modes");
	dump_file("/sys/class/graphics/fb0/blank");
	dump_file("/sys/class/drm/card0-DSI-1/status");
	dump_file("/sys/class/drm/card0-DSI-1/enabled");
	dump_file("/sys/class/drm/card0-DSI-1/modes");
	dump_file("/sys/class/drm/card0-DSI-1/dpms");
	dump_dir("/sys/kernel/debug/dri/0");
	dump_dir("/sys/kernel/debug/dri/0/DSI-1");
	put("================ 诊断结束 ================\n");
}

int main(void)
{
	int km, tries;
	time_t start;

	mnt("devtmpfs", "/dev", "devtmpfs", 0, "mode=0755");
	mnt("proc", "/proc", "proc", 0, NULL);
	mnt("sysfs", "/sys", "sysfs", 0, NULL);
	mnt("none", "/sys/kernel/debug", "debugfs", 0, NULL);

	c0 = open("/dev/tty0", O_WRONLY | O_NONBLOCK);
	if (c0 < 0)
		c0 = open("/dev/console", O_WRONLY | O_NONBLOCK);

	/* v32：硬超时提到第一行就起，任何后续阶段挂死也有人兜底复位 */
	start_watchdog(900);
	boot_file_log();

	put("\n\n[init] munch-hmos minimal init v11 (PID1) 已运行\n");
	putf("[init] 文件日志 %s\n", lf >= 0 ? "已开启 -> /data/media/0/munch-boot.log" : "未开启（/data 没挂上）");
	if (c0 < 0)
		put("[init] 警告：/dev/tty0 打不开\n");

	gadget_setup();

	for (tries = 0; tries < 40 && gs < 0; tries++) {
		gs = open("/dev/ttyGS0", O_RDWR | O_NONBLOCK);
		if (gs < 0)
			usleep(200000);
	}
	if (gs >= 0) {
		put("[init] USB 串口已就绪，等 10 秒让主机认口\n");
		sleep(10);
	}
	put("[init] 开始点屏\n");

	disp_stage();
	/* v33 省电：留 90 秒给人拍照/看屏，之后降到 15% 背光，避免满亮几十分钟把电耗干 */
	start_backlight_dim(90, 15);
	erofs_test("/test.erofs");
	{
		int ob = ohos_boot("/ohos.erofs");

		// 无人值守自愈：只要 ohos_boot 返回（说明 init 退出/被看门狗收掉），
		// 给 60 秒把尾巴日志抓完，然后由镜像内代码自己重启回原系统。
		// 绝不留设备在自编内核里空转，避免又要人去长按电源。
		putf("\n[heal] ohos_boot 返回 %d，60 秒后自动重启回原系统\n", ob);
		sleep(60);
		put("[heal] 现在重启\n");
		sync();
		syscall(SYS_reboot, 0xfee1dead, 672274793, 0x01234567, NULL);
	}

	put("[tch] --- /proc/bus/input/devices ---\n");
	dump_file("/proc/bus/input/devices");
	touch_read(120);
	binder_test();

	km = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (km >= 0) {
		int total = 0, n;
		char b[8192];

		while ((n = read(km, b, sizeof(b) - 1)) > 0) {
			if (gs >= 0)
				write(gs, b, n);
			total += n;
			if (total > 900000)
				break;
		}
		putf("[init] 开机日志回放完成，共 %d 字节\n", total);
	}

	diag();
	{
		long secs = 900;

		start = time(NULL);
		/* v32：看门狗已在 main 开头起过，这里不再重复 fork */
		putf("[init] 硬超时 %ld 秒（已在启动初期就挂上）；串口发 b=回bootloader  p=关机  i=诊断  l=再点一次屏\n", secs);
	}
	(void)start;

	{
		struct pollfd pf[2];
		int nfd = 0, i;

		pf[nfd].fd = km;
		pf[nfd].events = POLLIN;
		nfd++;
		if (gs >= 0) {
			pf[nfd].fd = gs;
			pf[nfd].events = POLLIN;
			nfd++;
		}
		for (;;) {
			int r = poll(pf, nfd, 15000);

			for (i = 0; i < nfd; i++) {
				char b[4096];
				int n;

				if (!(pf[i].revents & POLLIN))
					continue;
				n = read(pf[i].fd, b, sizeof(b) - 1);
				if (n <= 0)
					continue;
				b[n] = 0;
				if (pf[i].fd == km) {
					if (gs >= 0)
						(void)!write(gs, b, n);
				} else if (strchr(b, 'b') || strchr(b, 'B')) {
					reboot_bootloader();
				} else if (strchr(b, 'p') || strchr(b, 'P')) {
					put("[init] 收到 p：关机\n");
					sync();
					syscall(SYS_reboot, 0xfee1dead, 672274793, 0xcdef0123, NULL);
				} else if (strchr(b, 'i') || strchr(b, 'I')) {
					diag();
				} else if (strchr(b, 'l') || strchr(b, 'L')) {
					disp_stage();
				}
			}
			if (r >= 0) {
				char u[64] = "?";
				int f = open("/proc/uptime", O_RDONLY);

				if (f >= 0) {
					int n = read(f, u, sizeof(u) - 1);

					close(f);
					if (n > 0)
						u[n] = 0;
				}
				putf("[hb] uptime=%s", u);
			}
		}
	}
	return 0;
}
