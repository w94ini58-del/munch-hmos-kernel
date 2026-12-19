// hello-svc.c —— 极简鸿蒙用户态服务，用来验证 init 真的把服务拉起来了
// 行为：每 3 秒往 /dev/kmsg 和 /dev/ttyGS0 各打一行心跳，并回读 /proc/cmdline 证明能看到宿主内核信息
// v28 起支持同一份二进制多实例：用 argv[0] 的文件名（或 argv[1]）当标签，hello / hello2 ...
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <dirent.h>
#include <sys/stat.h>

static char tag[32] = "hello-svc";

static void say(const char *s)
{
	int fd = open("/dev/kmsg", O_WRONLY | O_APPEND);
	if (fd >= 0) {
		dprintf(fd, "<6>%s: %s\n", tag, s);
		close(fd);
	}
	fd = open("/dev/ttyGS0", O_WRONLY | O_NONBLOCK);
	if (fd >= 0) {
		dprintf(fd, "[%s] %s\n", tag, s);
		close(fd);
	}
}

/* v54：由服务进程（不是 init）验证 /dev/binder 在子 init 起来之后依然可用 */
struct bver_local { int protocol_version; };
#define BINDER_VERSION_LOCAL _IOWR('b', 9, struct bver_local)

static void probe_binder(void)
{
	char b[256];
	int havef = (access("/dev/binderfs/binder", F_OK) == 0);
	int fd;

	if (access("/dev/binder", F_OK) != 0) {
		snprintf(b, sizeof(b), "binder 探针：/dev/binder 不存在（binderfs 节点存在=%d）", havef);
		say(b);
		return;
	}
	fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		snprintf(b, sizeof(b), "binder 探针：/dev/binder 打不开 errno=%d %s", errno, strerror(errno));
		say(b);
		return;
	}
	struct bver_local v = { -1 };
	int rc = ioctl(fd, BINDER_VERSION_LOCAL, &v);
	snprintf(b, sizeof(b), "binder 探针：open ok，BINDER_VERSION rc=%d protocol=%d", rc, v.protocol_version);
	say(b);

	/* samgr 的第三个硬条件：binder_connector::MapMemory 用
	   mmap(0, 1MB-2*page, PROT_READ, MAP_PRIVATE|MAP_NORESERVE, fd, 0) */
	{
		long ps = sysconf(_SC_PAGESIZE);
		size_t msz = (size_t)(1024 * 1024) - (size_t)ps * 2;
		void *m = mmap(0, msz, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
		if (m == MAP_FAILED) {
			snprintf(b, sizeof(b), "binder 探针：mmap %zu 失败 errno=%d %s", msz, errno, strerror(errno));
			say(b);
		} else {
			snprintf(b, sizeof(b), "binder 探针：mmap %zu ok（addr=%p）→ samgr 三条件齐", msz, m);
			say(b);
			munmap(m, msz);
		}
	}
	close(fd);
}


/* 反查 samgr 是否真在干活：进程没退出 ≠ 在工作。
   读 /proc/<pid>/{comm,status}，给出 State/Threads/VmRSS 三个硬指标。 */
static void probe_samgr(void)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	char line[512];
	int found = 0;

	if (d == NULL) {
		say("samgr 探针：/proc 打不开");
		return;
	}
	while ((e = readdir(d)) != NULL) {
		char path[300], comm[64] = {0};
		FILE *f;

		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
		f = fopen(path, "r");
		if (f == NULL)
			continue;
		if (fgets(comm, sizeof(comm), f) == NULL)
			comm[0] = 0;
		fclose(f);
		comm[strcspn(comm, "\n")] = 0;
		if (strcmp(comm, "samgr") != 0)
			continue;

		found++;
		{
			char st[32] = "?", thr[16] = "?", rss[24] = "?";
			snprintf(path, sizeof(path), "/proc/%s/status", e->d_name);
			f = fopen(path, "r");
			if (f != NULL) {
				while (fgets(line, sizeof(line), f) != NULL) {
					if (!strncmp(line, "State:", 6))
						sscanf(line + 6, " %31s", st);
					else if (!strncmp(line, "Threads:", 8))
						sscanf(line + 8, " %15s", thr);
					else if (!strncmp(line, "VmRSS:", 6))
						sscanf(line + 6, " %23s", rss);
				}
				fclose(f);
			}
			snprintf(line, sizeof(line),
				"samgr 探针：pid=%s State=%s Threads=%s VmRSS=%s kB",
				e->d_name, st, thr, rss);
			say(line);
		}
	}
	closedir(d);
	if (found == 0)
		say("samgr 探针：/proc 里没有 samgr（进程已不在）");
}

int main(int argc, char **argv)
{
	char cmd[256] = "";
	const char *b;

	if (argc > 0 && argv[0]) {
		b = strrchr(argv[0], '/');
		snprintf(tag, sizeof(tag), "%s", b ? b + 1 : argv[0]);
	}
	if (argc > 1 && argv[1] && argv[1][0])
		snprintf(tag, sizeof(tag), "%s", argv[1]);

	FILE *f = fopen("/proc/cmdline", "r");
	if (f) {
		if (!fgets(cmd, sizeof(cmd), f))
			cmd[0] = 0;
		fclose(f);
		char *nl = strchr(cmd, '\n');
		if (nl)
			*nl = 0;
	}
	char line[512];
	snprintf(line, sizeof(line), "启动：pid=%d 已进入用户态，cmdline 前 120 字=%.120s", getpid(), cmd);
	say(line);

	/* 只在 hello2 上跑一次，避免重复日志 */
	if (strcmp(tag, "hello2") == 0)
		probe_binder();

	/* 启动即报一次，之后每 10 个心跳（30s）复检 samgr 存活 */
	if (strcmp(tag, "hello2") == 0)
		probe_samgr();

	for (int i = 1; i <= 1000; i++) {
		snprintf(line, sizeof(line), "心跳 #%d（init 拉起的服务存活 %d 秒）", i, i * 3);
		say(line);
		if (strcmp(tag, "hello2") == 0 && (i % 10) == 0)
			probe_samgr();
		sleep(3);
	}
	return 0;
}
