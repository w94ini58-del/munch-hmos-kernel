#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static void bt(const char *fmt, ...);

#include <stdarg.h>
static void bt(const char *fmt, ...)
{
	char b[400];
	int n, i, fd;
	static const char *devs[2] = { "/dev/ttyGS0", "/dev/tty0" };
	va_list ap;

	va_start(ap, fmt);
	n = vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	for (i = 0; i < 2; i++) {
		fd = open(devs[i], O_WRONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		if (write(fd, b, n) < 0) { /* ignore */ }
		close(fd);
	}
}

#define BINDER_VERSION		_IOWR('b', 9, int32_t)
#define BINDER_SET_CONTEXT_MGR	_IOW('b', 7, int32_t)
#define ASHMEM_SET_SIZE		_IOW('a', 3, size_t)

struct binder_version {
	int32_t protocol_version;
};

int binder_test(void)
{
	int fd = -1, vfd = -1, afd = -1, rc;
	struct binder_version ver = { -1 };
	int zero = 0;
	size_t asz = 4096;

	bt("\n[tbt] ===== IPC 自测 =====\n");
	mkdir("/dev/binderfs", 0755);
	if (mount("binder", "/dev/binderfs", "binder", 0, NULL) == 0)
		bt("[tbt] binderfs mounted\n");
	else
		bt("[tbt] binderfs mount: %s\n", strerror(errno));

	fd = open("/dev/binderfs/binder", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
	bt("[tbt] binder open=%d %s\n", fd, fd < 0 ? strerror(errno) : "ok");
	if (fd >= 0) {
		rc = ioctl(fd, BINDER_VERSION, &ver);
		bt("[tbt] BINDER_VERSION rc=%d protocol=%d %s\n", rc, ver.protocol_version,
		   rc < 0 ? strerror(errno) : "ok");
		rc = ioctl(fd, BINDER_SET_CONTEXT_MGR, &zero);
		bt("[tbt] SET_CONTEXT_MGR rc=%d %s\n", rc, rc < 0 ? strerror(errno) : "ok");
	}

	afd = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
	bt("[tbt] ashmem open=%d %s\n", afd, afd < 0 ? strerror(errno) : "ok");
	if (afd >= 0) {
		rc = ioctl(afd, ASHMEM_SET_SIZE, asz);
		bt("[tbt] ASHMEM_SET_SIZE rc=%d %s\n", rc, rc < 0 ? strerror(errno) : "ok");
	}

	vfd = open("/dev/binderfs/hwbinder", O_RDWR | O_CLOEXEC);
	bt("[tbt] hwbinder open=%d %s\n", vfd, vfd < 0 ? strerror(errno) : "ok");
	bt("[tbt] ===== IPC 自测结束 =====\n");
	if (vfd >= 0)
		close(vfd);
	if (afd >= 0)
		close(afd);
	if (fd >= 0)
		close(fd);
	return 0;
}
