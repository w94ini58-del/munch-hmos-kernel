/*
 * munch-hmos 极简 init（PID 1）
 * 目标：不依赖任何 Android 用户态，证明「内核起来了 + 屏能亮 + USB 能出日志」。
 * 输出通道：
 *   1) /dev/tty0  —— console=tty0 已由内核 cmdline 指定，fbcon 起来就自动刷内核日志
 *   2) /dev/ttyGS0 —— USB CDC-ACM 串口，主机端看到「USB 串行设备」COM 口
 * 只读不写 flash，不做任何分区操作。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <poll.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>

static int c0 = -1, gs = -1;

static void put(const char *s)
{
	size_t n = strlen(s);
	if (c0 >= 0)
		write(c0, s, n);
	if (gs >= 0)
		write(gs, s, n);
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

static void mnt(const char *dev, const char *tgt, const char *fst, unsigned long fl, const char *data)
{
	mkdir(tgt, 0755);
	if (mount(dev, tgt, fst, fl, data) && errno != EBUSY)
		putf("[init] mount %s -> %s 失败: %s\n", fst, tgt, strerror(errno));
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

/* 用 configfs 起一个 CDC-ACM 串口 gadget，主机端就会出现“USB 串行设备” */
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
	wr(base, "0x18d1");
	snprintf(base, sizeof(base), "%s/idProduct", G);
	wr(base, "0x4ee7");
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
		putf("[init] 建 functions/acm.GS0 失败: %s（可能没开 USB_CONFIGFS_ACM）\n", strerror(errno));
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

static void diag(void)
{
	put("\n================ munch-hmos 诊断开始 ================\n");
	dump_file("/proc/version");
	dump_file("/proc/cmdline");
	dump_file("/proc/fb");
	dump_file("/proc/uptime");
	dump_dir("/dev");
	dump_dir("/dev/dri");
	dump_dir("/dev/graphics");
	dump_dir("/sys/class/drm");
	dump_file("/sys/class/drm/card0/status");
	put("================ 诊断结束 ================\n");
}

int main(void)
{
	int km, tries;
	struct pollfd pfd;

	mnt("devtmpfs", "/dev", "devtmpfs", 0, "mode=0755");
	mnt("proc", "/proc", "proc", 0, NULL);
	mnt("sysfs", "/sys", "sysfs", 0, NULL);

	c0 = open("/dev/tty0", O_WRONLY | O_NONBLOCK);
	if (c0 < 0)
		c0 = open("/dev/console", O_WRONLY | O_NONBLOCK);

	put("\n\n[init] munch-hmos minimal init (PID1) 已运行\n");
	if (c0 < 0)
		put("[init] 警告：/dev/tty0 打不开，fbcon 没就位（屏不会有内核日志）\n");

	gadget_setup();

	for (tries = 0; tries < 40 && gs < 0; tries++) {
		gs = open("/dev/ttyGS0", O_RDWR | O_NONBLOCK);
		if (gs < 0)
			usleep(200000);
	}
	if (gs >= 0)
		put("[init] USB 串口 /dev/ttyGS0 已就绪，可直接在电脑上看日志\n");
	else
		put("[init] USB 串口没起来（/dev/ttyGS0 打开失败）\n");

	diag();

	km = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (km < 0) {
		put("[init] /dev/kmsg 打不开，只做心跳\n");
		km = -1;
	}
	pfd.fd = km;
	pfd.events = POLLIN;

	for (;;) {
		int r = (km >= 0) ? poll(&pfd, 1, 15000) : (usleep(15000000), 0);

		if (r > 0 && (pfd.revents & POLLIN)) {
			char b[4096];
			int n = read(km, b, sizeof(b) - 1);

			if (n > 0 && gs >= 0) {
				b[n] = 0;
				write(gs, b, n);
			}
			continue;
		}
		if (r > 0 && (pfd.revents & POLLHUP))
			km = -1;
		/* 心跳：证明内核还活着 */
		{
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
	return 0;
}
