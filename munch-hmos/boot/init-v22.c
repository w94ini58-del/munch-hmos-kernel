/*
 * munch-hmos 极简 init v22（PID 1）—— 当前工作版本
 * v22 = v21 + binder mmap 实测探针（12 行）
 * 完整版本谱系见 boot/README.md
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
#include <sys/wait.h>
#include <sys/sysmacros.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

static int c0 = -1, gs = -1;
static int lf = -1;	/* /data 上的日志文件，串口没枚举也能取证据 */
static char bl_path[128];	/* 主背光节点，省电用 */
static int  bl_max = 2047;
static int  data_tmpfs;	/* /data 退化成 tmpfs 时置 1，日志只能靠串口吐 */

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
/* v35：我们没跑 ueventd，/dev/block/by-name 这层符号链接不存在，必须自己找 userdata */
static int find_userdata(char *out, size_t n, const char **how)
{
	static const char *cand[] = {
		"/dev/block/by-name/userdata",
		"/dev/block/platform/soc/1d84000.ufshc/by-name/userdata",
		NULL
	};
	int i;

	for (i = 0; cand[i]; i++) {
		if (!access(cand[i], F_OK)) {
			snprintf(out, n, "%s", cand[i]);
			*how = "by-name 符号链接";
			return 1;
		}
	}
	{
		FILE *f = fopen("/proc/partitions", "r");
		char line[256], name[64];
		unsigned long long best = 0, sz;
		char bestname[64] = "";

		if (!f) {
			*how = "/proc/partitions 打不开";
			return 0;
		}
		while (fgets(line, sizeof(line), f)) {
			if (sscanf(line, " %*d %*d %llu %63s", &sz, name) != 2)
				continue;
			/* 整盘节点（sda、mmcblk0）不是分区，末尾一定是字母；partition 末尾是数字 */
			if (name[strlen(name) - 1] < '0' || name[strlen(name) - 1] > '9')
				continue;
			if (sz > best) {
				best = sz;
				snprintf(bestname, sizeof(bestname), "%s", name);
			}
		}
		fclose(f);
		if (!bestname[0]) {
			*how = "分区表里没找到";
			return 0;
		}
		/* devtmpfs 只给扁平节点 /dev/sdX；/dev/block/ 是 ueventd 建的，我们没跑它 */
		snprintf(out, n, "/dev/block/%s", bestname);
		if (!access(out, F_OK)) {
			*how = "分区表最大分区 /dev/block";
			return 1;
		}
		snprintf(out, n, "/dev/%s", bestname);
		if (!access(out, F_OK)) {
			*how = "分区表最大分区 /dev 扁平节点";
			return 1;
		}
		*how = "分区表有最大分区但设备节点不存在";
		return 0;
	}
}

static void boot_file_log(void)
{
	char dev[160];
	const char *how = "?";
	int e;

	if (!find_userdata(dev, sizeof(dev), &how)) {
		DIR *d;

		putf("[init] 找不到 userdata 设备（%s）→ 放弃文件日志\n", how);
		put("[init] /dev 下 sd* 节点: ");
		d = opendir("/dev");
		if (d) {
			struct dirent *e;
			int k = 0;

			while ((e = readdir(d)) && k < 12) {
				if (!strncmp(e->d_name, "sd", 2) || !strncmp(e->d_name, "mmcblk", 6)) {
					putf("%s ", e->d_name);
					k++;
				}
			}
			closedir(d);
		}
		put("\n");
		return;
	}
	putf("[init] userdata 设备: %s（%s）\n", dev, how);
	mkdir("/data", 0755);
	if (mount(dev, "/data", "f2fs", 0, NULL)) {
		e = errno;
		putf("[init] mount f2fs 失败 errno=%d %s，改试 ext4\n", e, strerror(e));
		if (mount(dev, "/data", "ext4", 0, NULL)) {
			e = errno;
			putf("[init] mount ext4 也失败 errno=%d %s → 退化成 tmpfs\n", e, strerror(e));
			/* userdata 可能被 metadata 加密包着，裸分区就是挂不上；tmpfs 保证 hilogd 有地方写 */
			if (mount("tmpfs", "/data", "tmpfs", 0, "size=96m")) {
				e = errno;
				putf("[init] tmpfs 也挂不上 errno=%d %s → 放弃文件日志\n", e, strerror(e));
				return;
			}
			data_tmpfs = 1;
			mkdir("/data/log", 0755);
			mkdir("/data/log/hilog", 0775);
			mkdir("/data/media", 0755);
			mkdir("/data/media/0", 0755);
			put("[init] /data = tmpfs（内存盘），日志只能走串口 base64\n");
		}
	}
	put("[init] /data 挂载成功\n");
	if (access("/data/media/0", F_OK)) {
		put("[init] 警告：/data 没有 media/0\n");
		return;
	}
	lf = open("/data/media/0/munch-boot.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	putf("[init] 文件日志 %s -> /sdcard/munch-boot.log\n", lf >= 0 ? "已开启" : "打不开");
}

static void data_cleanup(void)
{
	/* v38：不 umount 就重启，f2fs 会回滚 checkpoint，落盘的文件会消失 */
	if (umount2("/data", MNT_DETACH))
		putf("[init] umount /data 失败 errno=%d\n", errno);
	else
		put("[init] /data 已干净卸载（f2fs checkpoint 已落盘）\n");
	sync();
}

static void reboot_bootloader(void)
{
	put("\n[init] reboot -> bootloader（回 fastboot 继续下一轮）\n");
	data_cleanup();
	syscall(SYS_reboot, 0xfee1dead, 672274793, 0xa1b2c3d4, "bootloader");
	syscall(SYS_reboot, 0xfee1dead, 672274793, 0x01234567, NULL);
}

static void start_watchdog(long secs)
{
	pid_t pid = fork();

	if (pid == 0) {
		sleep((unsigned)secs);
		put("\n[init] 硬超时到点，自动回 bootloader\n");
		data_cleanup();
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

/* ---------- v34：把 /data/log（hilogd 的产物）快照到 /sdcard，回 Android 可就地 adb pull ---------- */
static void cp_tree(const char *src, const char *dst, int depth)
{
	DIR *d;
	struct dirent *e;

	if (depth > 6)
		return;
	d = opendir(src);
	if (!d) {
		putf("[snap] 打不开 %s errno=%d\n", src, errno);
		return;
	}
	mkdir(dst, 0755);
	while ((e = readdir(d))) {
		char s[512], t[512];
		struct stat st;

		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		snprintf(s, sizeof(s), "%s/%s", src, e->d_name);
		snprintf(t, sizeof(t), "%s/%s", dst, e->d_name);
		if (lstat(s, &st))
			continue;
		if (S_ISDIR(st.st_mode)) {
			cp_tree(s, t, depth + 1);
		} else if (S_ISREG(st.st_mode)) {
			int in = open(s, O_RDONLY), out;
			char b[65536];
			ssize_t n;

			if (in < 0)
				continue;
			out = open(t, O_WRONLY | O_CREAT | O_TRUNC, 0644);
			if (out >= 0) {
				while ((n = read(in, b, sizeof(b))) > 0)
					if (write(out, b, (size_t)n) < 0)
						break;
				close(out);
				putf("[snap] %s (%lld B)\n", t, (long long)st.st_size);
			}
			close(in);
		}
	}
	closedir(d);
}

/* ---------- v37：tmpfs 模式下把文件内容以 base64 直接吐到串口 ---------- */
static void dump_file_b64(const char *path, int maxbytes)
{
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	unsigned char b[3072];
	int f, n, i, total = 0;
	char o[4200];
	int k = 0;

	f = open(path, O_RDONLY);
	if (f < 0) {
		putf("[dump] 打不开 %s errno=%d\n", path, errno);
		return;
	}
	putf("[dump-begin] %s\n", path);
	while ((n = read(f, b, sizeof(b))) > 0) {
		if (maxbytes && total + n > maxbytes)
			n = maxbytes - total;
		for (i = 0; i < n; i += 3) {
			unsigned v = (unsigned)b[i] << 16;
			int rem = n - i;

			if (rem > 1)
				v |= (unsigned)b[i + 1] << 8;
			if (rem > 2)
				v |= b[i + 2];
			o[k++] = T[(v >> 18) & 63];
			o[k++] = T[(v >> 12) & 63];
			o[k++] = rem > 1 ? T[(v >> 6) & 63] : '=';
			o[k++] = rem > 2 ? T[v & 63] : '=';
			if (k >= 76) {
				o[k++] = '\n';
				o[k] = 0;
				put(o);
				k = 0;
			}
		}
		total += n;
		if (maxbytes && total >= maxbytes)
			break;
	}
	if (k) {
		o[k++] = '\n';
		o[k] = 0;
		put(o);
	}
	close(f);
	putf("[dump-end] %s (%d 字节)\n", path, total);
}

static void dump_tree_b64(const char *dir, int depth)
{
	DIR *d;
	struct dirent *e;

	if (depth > 4)
		return;
	d = opendir(dir);
	if (!d)
		return;
	while ((e = readdir(d))) {
		char p[512];
		struct stat st;

		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		if (stat(p, &st))
			continue;
		if (S_ISDIR(st.st_mode)) {
			dump_tree_b64(p, depth + 1);
		} else if (S_ISREG(st.st_mode) && st.st_size > 0) {
			putf("[dump] %s 共 %lld 字节\n", p, (long long)st.st_size);
			dump_file_b64(p, 65536);
		}
	}
	closedir(d);
}

/* ---------- v39：真机上直接调鸿蒙的 hilog 客户端，验证日志读写通路 ---------- */
static pid_t spawn_to_serial(const char *path, char *const argv[])
{
	pid_t pid = fork();
	int fd;

	if (pid != 0)
		return pid;
	fd = (gs >= 0) ? gs : c0;
	if (fd >= 0) {
		dup2(fd, 1);
		dup2(fd, 2);
	}
	execv(path, argv);
	putf("[hilog] exec %s 失败 errno=%d %s\n", path, errno, strerror(errno));
	_exit(127);
}

static void start_hilog_probe(int secs)
{
	pid_t pid = fork();

	if (pid != 0)
		return;
	sleep((unsigned)secs);
	{
		char *a1[] = { "/hos/system/bin/hilog", "-h", NULL };
		pid_t p;

		put("\n[hilog] ==== hilog -h 开始 ====\n");
		p = spawn_to_serial("/hos/system/bin/hilog", a1);
		if (p > 0)
			waitpid(p, NULL, 0);
		put("[hilog] ==== hilog -h 结束 ====\n");
	}
	{
		DIR *d = opendir("/dev/unix/socket");

		put("[hilog] ==== /dev/unix/socket 内容 ====\n");
		if (d) {
			struct dirent *e;

			while ((e = readdir(d))) {
				struct stat st;
				char fp[256], mode[16];

				if (e->d_name[0] == '.')
					continue;
				snprintf(fp, sizeof(fp), "/dev/unix/socket/%s", e->d_name);
				if (!stat(fp, &st)) {
					snprintf(mode, sizeof(mode), "%04o", st.st_mode & 07777);
					putf("[hilog] %s mode=%s uid=%d gid=%d\n",
					     e->d_name, mode, st.st_uid, st.st_gid);
				} else {
					putf("[hilog] %s (stat 失败)\n", e->d_name);
				}
			}
			closedir(d);
		} else {
			putf("[hilog] 打不开 /dev/unix/socket errno=%d\n", errno);
		}
	}
	{
		char *a2[] = { "/hos/system/bin/hilog", "-x", NULL };
		pid_t p;

		put("[hilog] ==== hilog -x 开始（10 秒后掐掉）====\n");
		p = spawn_to_serial("/hos/system/bin/hilog", a2);
		if (p > 0) {
			sleep(10);
			kill(p, 9);
			waitpid(p, NULL, 0);
		}
		put("[hilog] ==== hilog -x 结束 ====\n");
	}
	_exit(0);
}

/* ---------- v40：以生产模式跑日志子系统（写入者 + 读回 + 落盘清单） ---------- */
static pid_t spawn_detached(const char *path, char *const argv[])
{
	pid_t pid = fork();
	int dn;

	if (pid != 0)
		return pid;
	dn = open("/dev/null", O_RDWR);
	if (dn >= 0) {
		dup2(dn, 0);
		dup2(dn, 1);
		dup2(dn, 2);
	}
	execv(path, argv);
	_exit(127);
}

static void list_dir_sizes(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;

	if (!d) {
		putf("[prod] 打不开 %s errno=%d\n", dir, errno);
		return;
	}
	while ((e = readdir(d))) {
		char p[512];
		struct stat st;

		if (e->d_name[0] == '.')
			continue;
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		if (stat(p, &st))
			continue;
		if (S_ISDIR(st.st_mode))
			putf("[prod]   %s/  (目录)\n", e->d_name);
		else
			putf("[prod]   %s  %lld 字节  mode=%04o\n", e->d_name,
			     (long long)st.st_size, st.st_mode & 07777);
	}
	closedir(d);
}

static void start_hilog_prod(int secs)
{
	pid_t self = fork();
	pid_t wpid;
	long t0;

	if (self != 0)
		return;
	sleep((unsigned)secs);

	put("\n[prod] ==== 启动日志写入者：hilog -w startByProduct ====\n");
	{
		char *w[] = { "/hos/system/bin/hilog", "-w", "startByProduct", NULL };

		wpid = spawn_detached("/hos/system/bin/hilog", w);
		putf("[prod] 写入者 pid=%d\n", (int)wpid);
	}

	/* 给它 20 秒做持久化（会周期性写 zip 分片） */
	t0 = 0;
	while (t0 < 20) {
		sleep(2);
		t0 += 2;
	}
	putf("[prod] 等待 %ld 秒完成，写入者存活=%d\n", t0, kill(wpid, 0) == 0);

	/* 读回 buffer：这一步由 hilog 客户端进程完成，等于第三方进程读写双向验证 */
	{
		char *a[] = { "/hos/system/bin/hilog", "-x", NULL };
		pid_t p = spawn_to_serial("/hos/system/bin/hilog", a);

		put("[prod] ==== hilog -x 读回开始（8 秒）====\n");
		if (p > 0) {
			sleep(8);
			kill(p, 9);
			waitpid(p, NULL, 0);
		}
		put("[prod] ==== hilog -x 读回结束 ====\n");
	}

	put("[prod] ==== /data/log 清单 ====\n");
	list_dir_sizes("/data/log");
	put("[prod] ==== /data/log/hilog 清单 ====\n");
	list_dir_sizes("/data/log/hilog");
	put("[prod] ==== /data/log/dict 清单 ====\n");
	list_dir_sizes("/data/log/dict");

	/* 只回传控制台日志头部 8KB，防止串口被淹 */
	dump_file_b64("/data/log/hilog/hilog_diag.log", 8192);

	if (kill(wpid, 0) == 0) {
		kill(wpid, 9);
		waitpid(wpid, NULL, 0);
		put("[prod] 写入者已停止\n");
	}
	put("[prod] ==== 生产模式日志验证结束 ====\n");
	_exit(0);
}

static void start_hilog_snapshot(int secs)
{
	pid_t pid = fork();

	if (pid != 0)
		return;
	sleep((unsigned)secs);
	if (access("/data/media/0", F_OK)) {
		_exit(0);
	}
	cp_tree("/data/log", "/data/media/0/ohos-log", 0);
	putf("[snap] /data/log -> /sdcard/ohos-log 完成（%d 秒快照）\n", secs);
	/* v38：f2fs 的 checkpoint_merge 会回滚未提交写入，落盘不等于留得住，
	 * 所以无条件把内容 base64 吐上串口，这条路一定拿得到 */
	put("[snap] 开始把 /data/log 内容 base64 回传串口\n");
	dump_tree_b64("/data/log", 0);
	put("[snap] 串口回传结束\n");
	_exit(0);
}

/* ---------- v44：ashmem 设备就绪 + ioctl 能力探测（samgr 依赖共享内存） ---------- */
#define ASHMEM_SET_NAME 0x41007701UL
#define ASHMEM_SET_SIZE 0x40087703UL
#define ASHMEM_GET_SIZE 0x7704UL

static int misc_minor(const char *name)
{
	FILE *f = fopen("/proc/misc", "r");
	char line[256];
	int minor = -1;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		int m;
		char nm[128];

		if (sscanf(line, "%d %127s", &m, nm) == 2 && !strcmp(nm, name)) {
			minor = m;
			break;
		}
	}
	fclose(f);
	return minor;
}

/* ---------- v52：binder 设备节点（samgr 的 IPC 完全依赖 /dev/binder） ---------- */
#define BINDER_VERSION _IOWR('b', 9, struct binder_version_local)
struct binder_version_local { int32_t protocol_version; };

static int misc_minor_of(const char *name);

static void binder_nodes_setup(void)
{
	const char *names[3] = { "binder", "hwbinder", "vndbinder" };
	int mounted = 0;

	mkdir("/dev/binderfs", 0755);
	if (mount("binder", "/dev/binderfs", "binder", 0, NULL) == 0) {
		put("[binder] binderfs 已挂载到 /dev/binderfs\n");
		mounted = 1;
	} else {
		putf("[binder] binderfs 挂载失败 errno=%d %s\n", errno, strerror(errno));
	}

	for (int i = 0; i < 3; i++) {
		char src[128], dst[128];
		snprintf(src, sizeof(src), "/dev/binderfs/%s", names[i]);
		snprintf(dst, sizeof(dst), "/dev/%s", names[i]);

		if (mounted && access(src, F_OK) == 0) {
			chmod(src, 0666);
			if (access(dst, F_OK) != 0) {
				if (symlink(src, dst) == 0)
					putf("[binder] 已建链接 %s -> %s\n", dst, src);
				else
					putf("[binder] symlink %s 失败 errno=%d %s\n", dst, errno, strerror(errno));
			} else {
				putf("[binder] %s 已存在\n", dst);
			}
		} else {
			/* 兜底：binderfs 不可用时按 /proc/misc 的 minor 直接建字符设备 */
			int minor = misc_minor_of(names[i]);
			if (minor < 0) {
				putf("[binder] %s: /proc/misc 里没有，跳过\n", names[i]);
				continue;
			}
			if (access(dst, F_OK) == 0) {
				chmod(dst, 0666);
			} else if (mknod(dst, S_IFCHR | 0666, makedev(10, minor)) == 0) {
				putf("[binder] 已 mknod %s (10,%d)\n", dst, minor);
			} else {
				putf("[binder] mknod %s 失败 errno=%d %s\n", dst, errno, strerror(errno));
			}
		}
		chmod(dst, 0666);
	}

	{
		int fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			putf("[binder] 打开 /dev/binder 失败 errno=%d %s\n", errno, strerror(errno));
		} else {
			struct binder_version_local ver = { -1 };
			int rc = ioctl(fd, BINDER_VERSION, &ver);
			putf("[binder] /dev/binder 可用，BINDER_VERSION rc=%d protocol=%d 模式 0666\n",
			     rc, ver.protocol_version);
			{
				long ps = sysconf(_SC_PAGESIZE);
				size_t msz = (size_t)(1024 * 1024) - (size_t)ps * 2;
				void *m = mmap(0, msz, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
				if (m == MAP_FAILED)
					putf("[binder] mmap %zu 失败 errno=%d %s（samgr 会挂这里）\n",
					     msz, errno, strerror(errno));
				else {
					putf("[binder] mmap %zu ok → samgr 三条件齐\n", msz);
					munmap(m, msz);
				}
			}
			close(fd);
		}
	}
}

static int misc_minor_of(const char *name)
{
	FILE *f = fopen("/proc/misc", "r");
	char line[256];
	int minor = -1;

	if (f == NULL)
		return -1;
	while (fgets(line, sizeof(line), f) != NULL) {
		char nm[128];
		int mi;
		if (sscanf(line, "%d %127s", &mi, nm) == 2 && strcmp(nm, name) == 0) {
			minor = mi;
			break;
		}
	}
	fclose(f);
	return minor;
}

static void ashmem_setup(void)
{
	int minor = misc_minor("ashmem");
	int havedev = access("/dev/ashmem", F_OK) == 0;
	int fd;
	char nm[256] = "munch-ashmem";
	unsigned long sz = 4096, got = 0;
	int r1, r2, r3;

	putf("[ashmem] /proc/misc 里 ashmem 的 minor=%d，/dev/ashmem 存在=%d\n", minor, havedev);
	if (!havedev && minor >= 0) {
		if (mknod("/dev/ashmem", S_IFCHR | 0666, makedev(10, minor)))
			putf("[ashmem] mknod 失败 errno=%d\n", errno);
		else
			put("[ashmem] 已 mknod /dev/ashmem\n");
	}
	chmod("/dev/ashmem", 0666);

	fd = open("/dev/ashmem", O_RDWR);
	if (fd < 0) {
		putf("[ashmem] 打不开 errno=%d %s —— samgr 需要它做 binder 共享内存\n", errno, strerror(errno));
		return;
	}
	r1 = ioctl(fd, ASHMEM_SET_NAME, nm);
	r2 = ioctl(fd, ASHMEM_SET_SIZE, sz);
	r3 = ioctl(fd, ASHMEM_GET_SIZE, &got);
	putf("[ashmem] SET_NAME rc=%d SET_SIZE rc=%d(GET_SIZE rc=%d 得到 %lu) errno=%d\n",
	     r1, r2, r3, got, errno);
	close(fd);
}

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

	put("\n\n[init] munch-hmos minimal init v22 (PID1) 已运行\n");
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
	/* v35：串口好了再挂 /data，成功/失败都能在串口看到，不再盲挂 */
	boot_file_log();
	put("[init] 开始点屏\n");

	disp_stage();
	/* v33 省电：留 90 秒给人拍照/看屏，之后降到 15% 背光，避免满亮几十分钟把电耗干 */
	start_backlight_dim(90, 15);
	/* v34：把 hilogd 落盘的 /data/log 定期拷到 /sdcard，Android 侧 shell 才有权读 */
	start_hilog_snapshot(150);
	start_hilog_snapshot(330);
	/* v39：200 秒时用真鸿蒙 hilog 客户端探一下读写通路 */
	start_hilog_probe(200);
	/* v40：260 秒起跑生产模式日志（写入者 + 读回 + 落盘清单） */
	start_hilog_prod(260);
	erofs_test("/test.erofs");
	{
		/* v52：先让 /dev/binder 就绪（samgr 的 IPC 全靠它），再探 ashmem */
		binder_nodes_setup();
		/* v45：串口已就绪，再探测 ashmem（samgr 的共享内存靠它） */
		ashmem_setup();
		int ob = ohos_boot("/ohos.erofs");

		// 无人值守自愈：只要 ohos_boot 返回（说明 init 退出/被看门狗收掉），
		// 给 60 秒把尾巴日志抓完，然后由镜像内代码自己重启回原系统。
		// 绝不留设备在自编内核里空转，避免又要人去长按电源。
		putf("\n[heal] ohos_boot 返回 %d，60 秒后自动重启回原系统\n", ob);
		sleep(60);
		put("[heal] 现在重启（先干净卸载 /data）\n");
		data_cleanup();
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
