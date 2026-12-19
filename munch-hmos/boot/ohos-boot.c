// ohos-boot.c — 把裁剪的 OHOS system 以 erofs 挂上来，然后起华为原生 init
// 设计：erofs 挂到 /hos，然后在 / 建 system/vendor/... 符号链接，最后 fork 到新 PID 命名空间 exec init
// 好处：我们的 PID1 继续活着当“看门狗 + 串口转接”，OHOS init 拿到干净的 PID 1
#define _GNU_SOURCE
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <dirent.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/reboot.h>
#include <sys/sysmacros.h>
#include <linux/loop.h>
#include <sched.h>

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
	static int s = -1, k = -1;
	if (s < 0)
		s = open("/dev/ttyGS0", O_WRONLY | O_NONBLOCK);
	if (k < 0)
		k = open("/dev/kmsg", O_WRONLY | O_NONBLOCK);
	if (s >= 0)
		if (write(s, b, n) < 0) { /* ignore */ }
	if (k >= 0) {
		char kb[560];
		int m = snprintf(kb, sizeof(kb), "<6>ohos: %s", b);
		if (write(k, kb, m) < 0) { /* ignore */ }
	}
}

// 把一个镜像文件挂成 erofs，返回 0 成功；mnt 为挂载点
static int mount_erofs(const char *img, const char *mnt)
{
	char lp[32];
	int cf, n, bf, lf, rc;

	mkdir(mnt, 0755);
	cf = open("/dev/loop-control", O_RDWR);
	if (cf < 0) {
		(void)mknod("/dev/loop-control", S_IFCHR | 0600, makedev(10, 237));
		cf = open("/dev/loop-control", O_RDWR);
	}
	if (cf < 0) {
		lt("loop-control errno=%d", errno);
		return -1;
	}
	n = ioctl(cf, LOOP_CTL_GET_FREE);
	if (n < 0) {
		lt("GET_FREE errno=%d", errno);
		return -2;
	}
	snprintf(lp, sizeof(lp), "/dev/loop%d", n);
	if (access(lp, F_OK))
		(void)mknod(lp, S_IFBLK | 0600, makedev(7, n));

	bf = open(img, O_RDONLY);
	if (bf < 0) {
		lt("在 %s 打不开（errno=%d）", img, errno);
		return -3;
	}
	lf = open(lp, O_RDWR);
	if (lf < 0)
		return -4;
	if (ioctl(lf, LOOP_SET_FD, bf)) {
		lt("LOOP_SET_FD errno=%d", errno);
		return -5;
	}
	rc = mount(lp, mnt, "erofs", MS_RDONLY, "");
	if (rc) {
		lt("mount erofs errno=%d (%s)", errno, strerror(errno));
		(void)ioctl(lf, LOOP_CLR_FD, 0);
		return -6;
	}
	return 0;
}

static void symlink_force(const char *target, const char *path)
{
	unlink(path);
	if (symlink(target, path) && errno != EEXIST)
		lt("symlink %s -> %s errno=%d", path, target, errno);
}

// ---- kmsg 泵：把内核/init 写进 /dev/kmsg 的东西转给串口 ----
static int kmfd = -1, ttyfd = -1;

static void pump_open(void)
{
	if (kmfd < 0) {
		kmfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
		if (kmfd >= 0)
			(void)lseek(kmfd, 0, SEEK_END);   // 丢掉旧积压，只看新的
	}
	if (ttyfd < 0)
		ttyfd = open("/dev/ttyGS0", O_WRONLY | O_NONBLOCK);
}

static void pump_once(void)
{
	char buf[2048];
	for (;;) {
		ssize_t r = read(kmfd, buf, sizeof(buf) - 1);
		if (r <= 0)
			return;
		buf[r] = 0;
		// kmsg 行格式：pri,seq,usec,flags;正文 —— 只留正文
		char *semi = memchr(buf, ';', r);
		char *msg = semi ? semi + 1 : buf;
		size_t len = strlen(msg);
		if (ttyfd >= 0)
			if (write(ttyfd, msg, len) < 0) { /* ignore */ }
		if (!len || msg[len - 1] != '\n')
			if (ttyfd >= 0)
				if (write(ttyfd, "\n", 1) < 0) { /* ignore */ }
	}
}

// 探针：看看 OHOS init 到底在干什么
static void probe(pid_t pid, int t)
{
	char p[64], buf[512];
	int fd, n;

	snprintf(p, sizeof(p), "/proc/%d/stat", pid);
	fd = open(p, O_RDONLY);
	if (fd >= 0) {
		n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0) {
			buf[n] = 0;
			char *rp = strrchr(buf, ')');
			lt("[probe %ds] stat: %s", t, rp ? rp + 1 : buf);
		}
	} else {
		lt("[probe %ds] /proc/%d/stat 打不开（进程没了？errno=%d）", t, pid, errno);
	}

	snprintf(p, sizeof(p), "/proc/%d/wchan", pid);
	fd = open(p, O_RDONLY);
	if (fd >= 0) {
		n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0) {
			buf[n] = 0;
			lt("[probe %ds] wchan: %s", t, buf);
		}
	}

	// /dev 下 hilog / beget / faultlog 之类节点出现没有
	DIR *d = opendir("/dev");
	if (d) {
		struct dirent *e;
		char hits[400] = "";
		while ((e = readdir(d))) {
			if (strstr(e->d_name, "hilog") || strstr(e->d_name, "beget") ||
			    strstr(e->d_name, "faultlog") || strstr(e->d_name, "hdf") ||
			    strstr(e->d_name, "binder")) {
				if (strlen(hits) + strlen(e->d_name) + 2 < sizeof(hits)) {
					strcat(hits, e->d_name);
					strcat(hits, " ");
				}
			}
		}
		closedir(d);
		lt("[probe %ds] /dev 关键节点: %s", t, hits[0] ? hits : "(无)");
	}

	// mount 数量变化
	fd = open("/proc/mounts", O_RDONLY);
	if (fd >= 0) {
		int lines = 0;
		char c;
		while (read(fd, &c, 1) == 1)
			if (c == '\n')
				lines++;
		close(fd);
		lt("[probe %ds] /proc/mounts 行数=%d", t, lines);
	}

	// 按名字扫进程：init 会 re-exec，用固定 pid 盯不住，改成扫 comm
	{
		DIR *pd = opendir("/proc");
		char found[512] = "";
		int cnt = 0;

		if (pd) {
			struct dirent *e;
			while ((e = readdir(pd))) {
				char cp[64], comm[64];
				int cf, cn;

				if (e->d_name[0] < '0' || e->d_name[0] > '9')
					continue;
				snprintf(cp, sizeof(cp), "/proc/%s/comm", e->d_name);
				cf = open(cp, O_RDONLY);
				if (cf < 0)
					continue;
				cn = read(cf, comm, sizeof(comm) - 1);
				close(cf);
				if (cn <= 0)
					continue;
				comm[cn] = 0;
				char *nl2 = strchr(comm, '\n');
				if (nl2)
					*nl2 = 0;
				if (strstr(comm, "init") || strstr(comm, "ueventd") ||
				    strstr(comm, "hello") || strstr(comm, "watchdog")) {
					if (strlen(found) + strlen(e->d_name) + strlen(comm) + 4 < sizeof(found))
						sprintf(found + strlen(found), "%s:%s ", e->d_name, comm);
					cnt++;
				}
			}
			closedir(pd);
		}
		lt("[probe %ds] 用户态进程 %d 个: %s", t, cnt, found[0] ? found : "(无)");
	}
}

// 起华为原生 init；永不返回（父进程在 waitpid 里打日志）
int ohos_boot(const char *img)
{
	int rc;

	lt("===== OHOS 用户态启动尝试 =====");
	rc = mount_erofs(img, "/hos");
	if (rc) {
		lt("!! erofs 挂载失败 rc=%d，放弃", rc);
		return rc;
	}
	lt("erofs 已挂到 /hos");

	// 顶层符号链接：OHOS init 里到处是 /system/... /vendor/... 绝对路径
	symlink_force("/hos/system", "/system");
	symlink_force("/hos/vendor", "/vendor");
	symlink_force("/hos/sys_prod", "/sys_prod");
	symlink_force("/hos/chip_prod", "/chip_prod");
	symlink_force("/hos/system/bin", "/bin");
	symlink_force("/hos/system/lib", "/lib");
	symlink_force("/hos/system/lib64", "/lib64");
	symlink_force("/hos/system/etc", "/etc");
	symlink_force("/hos/system/sbin", "/sbin");
	symlink_force("/hos/system/usr", "/usr");

	// 关键目录
	mkdir("/data", 0771);
	mkdir("/dev", 0755);
	mkdir("/proc", 0755);
	mkdir("/sys", 0755);
	mkdir("/storage", 0755);

	if (access("/system/bin/init", X_OK)) {
		lt("没有 /system/bin/init，退回去（errno=%d）", errno);
		return -10;
	}
	lt("/system/bin/init 存在，准备 exec");

	// 华为 init 硬性要求自己是 PID 1：v25 实测同命名空间起(pid=568)它会立刻 exit(0)，
	// 一条日志都不打。所以这里必须 unshare(CLONE_NEWPID)。
	// 代价是它内部的 reboot() 会被内核 EPERM 拒（跨 pidns），所以：
	//   1) 用最小 init.cfg 消掉"服务失败→判 panic"的源头；
	//   2) 父进程 420s 兜底看门狗负责把设备放回原系统，永不锁死。
	if (unshare(CLONE_NEWPID))
		lt("!! unshare(NEWPID) 失败 errno=%d", errno);

	pid_t pid;

	pid = fork();
	if (pid < 0) {
		lt("fork errno=%d", errno);
		return -11;
	}
	if (pid == 0) {
		setsid();
		// 与 v24 保持一致：子进程把 proc/sysfs 挂好（init 自己的挂载会报 busy，但容错）
		mount("proc", "/proc", "proc", 0, "");
		mount("sysfs", "/sys", "sysfs", 0, "");
		char *argv[] = { "/system/bin/init", NULL };
		char *envp[] = {
			"PATH=/system/bin:/system/sbin:/vendor/bin:/bin",
			"HOME=/",
			"TMPDIR=/data/local/tmp",
			NULL
		};
		execve("/system/bin/init", argv, envp);
		lt("execve 失败 errno=%d (%s)", errno, strerror(errno));
		_exit(127);
	}

	lt("init 已 fork，pid=%d，开始等它（kmsg 泵已开）", pid);
	pump_open();
	if (kmfd < 0)
		lt("!! /dev/kmsg 打不开 errno=%d，拿不到 init 日志", errno);

	int st = 0, runs = 0;
	// 不提供任何"从主机发指令复位/关机"的通道：本机可靠性靠设备侧看门狗，
	// 复位请求只由设备自己（init 判失败 / 420s 兜底）发起。
	for (;;) {
		pump_once();
		pid_t w = waitpid(pid, &st, WNOHANG);
		if (w == pid) {
			if (WIFEXITED(st))
				lt("!! init 退出 code=%d，用户态到此为止", WEXITSTATUS(st));
			else if (WIFSIGNALED(st))
				lt("!! init 被信号 %d 杀死", WTERMSIG(st));
			return -12;
		}
		runs++;
		if (runs == 10 || runs == 30 || runs == 60 || runs == 120)
			probe(pid, runs);
		if (runs % 60 == 0)
			lt("init 存活 %ds", runs);
		if (runs == 420) {
			lt("!! 420s 无进展，自动复位回原系统（防呆）");
			sync(); reboot(RB_AUTOBOOT);
		}
		sleep(1);
	}
}
