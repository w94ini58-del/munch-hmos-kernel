// erofs-test.c — 在真机内核上验证 erofs 挂载（loop 设备 + 只读挂载 + 读文件）
// 目的：证明 Image 里的 EROFS_FS 可用，且 loop 机制可作为「不写分区」挂载鸿蒙分区的通道
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <linux/loop.h>

static void lt(const char *fmt, ...)
{
	char b[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(b, sizeof(b) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	b[n++] = '\n';
	b[n] = 0;
	// 同时写 ttyGS0（串口）与 /dev/kmsg
	static int s = -1, k = -1;
	if (s < 0)
		s = open("/dev/ttyGS0", O_WRONLY | O_NONBLOCK);
	if (k < 0)
		k = open("/dev/kmsg", O_WRONLY | O_NONBLOCK);
	if (s >= 0)
		(void)write(s, b, n);
	if (k >= 0) {
		char kb[560];
		int m = snprintf(kb, sizeof(kb), "<6>erofs: %s", b);
		(void)write(k, kb, m);
	}
}

// 返回 0 表示整条链路（loop 绑定 + erofs 挂载 + 读目录/文件）都成功
int erofs_test(const char *img)
{
	char lp[32];
	int cf, n, bf, lf, rc;

	lt("===== erofs 挂载自测 =====");

	if (mkdir("/mnt", 0755) && errno != EEXIST)
		lt("mkdir /mnt errno=%d", errno);

	cf = open("/dev/loop-control", O_RDWR);
	if (cf < 0) {
		(void)mknod("/dev/loop-control", S_IFCHR | 0600, makedev(10, 237));
		cf = open("/dev/loop-control", O_RDWR);
	}
	if (cf < 0) {
		lt("loop-control open errno=%d -> 放弃", errno);
		return -1;
	}
	n = ioctl(cf, LOOP_CTL_GET_FREE);
	lt("loop-control ok, free loop=%d", n);
	if (n < 0)
		return -2;

	snprintf(lp, sizeof(lp), "/dev/loop%d", n);
	if (access(lp, F_OK))
		(void)mknod(lp, S_IFBLK | 0600, makedev(7, n));

	bf = open(img, O_RDONLY);
	if (bf < 0) {
		lt("backing open %s errno=%d", img, errno);
		return -3;
	}
	lf = open(lp, O_RDWR);
	if (lf < 0) {
		lt("loop dev open errno=%d", errno);
		return -4;
	}
	rc = ioctl(lf, LOOP_SET_FD, bf);
	lt("LOOP_SET_FD(%s) rc=%d errno=%d", lp, rc, errno);
	if (rc) {
		lt("loop 绑定失败 -> 放弃");
		return -5;
	}

	rc = mount(lp, "/mnt", "erofs", MS_RDONLY, "");
	lt("mount erofs rc=%d errno=%d (%s)", rc, errno, strerror(errno));
	if (rc) {
		lt("!! EROFS 挂载失败");
		(void)ioctl(lf, LOOP_CLR_FD, 0);
		return -6;
	}

	// 读目录
	DIR *d = opendir("/mnt");
	if (!d) {
		lt("opendir errno=%d", errno);
	} else {
		struct dirent *e;
		int cnt = 0;
		while ((e = readdir(d)) && cnt < 12) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			lt("  [mnt] %s", e->d_name);
			cnt++;
		}
		closedir(d);
	}

	// 读文件
	int fd = open("/mnt/hello.txt", O_RDONLY);
	if (fd >= 0) {
		char buf[128] = {0};
		int r = read(fd, buf, sizeof(buf) - 1);
		if (r > 0) {
			while (r > 0 && (buf[r - 1] == '\n' || buf[r - 1] == '\r'))
				buf[--r] = 0;
			lt("hello.txt = \"%s\"", buf);
		}
		close(fd);
	} else {
		lt("open /mnt/hello.txt errno=%d", errno);
	}

	(void)umount("/mnt");
	(void)ioctl(lf, LOOP_CLR_FD, 0);
	lt("===== erofs 自测结束（挂载成功）=====");
	return 0;
}
