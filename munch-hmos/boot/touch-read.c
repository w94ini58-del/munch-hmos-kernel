#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <sys/sysmacros.h>
#include <stdarg.h>

static void tl(const char *fmt, ...)
{
	char b[512];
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
		if (write(fd, b, n) < 0)
			;
		close(fd);
	}
}

struct input_event64 {
	long long sec;
	long long usec;
	unsigned short type;
	unsigned short code;
	int value;
};

static int find_touch_event(char *out, size_t n, char *name, size_t nn)
{
	FILE *f = fopen("/proc/bus/input/devices", "r");
	char line[512];
	char cur[128] = "";
	char cand[64] = "", candname[128] = "";
	int best = 0, score;

	if (!f) {
		tl("[tch] /proc/bus/input/devices open fail\n");
		return -1;
	}
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "N: Name=", 8)) {
			char *q = strchr(line + 8, '"');

			snprintf(cur, sizeof(cur), "%s", q ? q + 1 : line + 8);
			while (strlen(cur) && (cur[strlen(cur) - 1] == '"' ||
					       cur[strlen(cur) - 1] == '\n'))
				cur[strlen(cur) - 1] = 0;
		}
		if (!strncmp(line, "H: Handlers=", 12)) {
			char *e = strstr(line, "event");
			int num;

			if (!e)
				continue;
			num = atoi(e + 5);
			score = 0;
			if (!strcmp(cur, "fts_ts"))
				score = 3;
			else if (strstr(cur, "fts") || strstr(cur, "focal"))
				score = 2;
			if (score > best) {
				best = score;
				snprintf(cand, sizeof(cand), "/dev/input/event%d", num);
				snprintf(candname, sizeof(candname), "%s", cur);
			}
		}
	}
	fclose(f);
	if (best < 2)
		return -1;
	snprintf(out, n, "%s", cand);
	snprintf(name, nn, "%s", candname);
	return atoi(cand + 16);
}

int touch_read(int seconds)
{
	char path[64], name[128] = "?";
	int num, fd, i;
	fd_set rfds;
	struct timeval tv;
	struct input_event64 ev;
	int last_x = -1, last_y = -1;
	time_t t0 = time(NULL);

	num = find_touch_event(path, sizeof(path), name, sizeof(name));
	if (num < 0) {
		tl("[tch] no touch event node found\n");
		return -1;
	}
	tl("[tch] %s -> %s\n", name, path);
	mknod(path, S_IFCHR | 0600, makedev(13, 64 + num));
	fd = open(path, O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		tl("[tch] open %s fail: %s\n", path, strerror(errno));
		return -1;
	}
	tl("[tch] listening %ds, touch the screen...\n", seconds);
	while ((time(NULL) - t0) < seconds) {
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		tv.tv_sec = 1;
		tv.tv_usec = 0;
		i = select(fd + 1, &rfds, NULL, NULL, &tv);
		if (i <= 0)
			continue;
		while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
			if (ev.type == 3 && (ev.code == 0x35 || ev.code == 0x36)) {
				if (ev.code == 0x35)
					last_x = ev.value;
				else
					last_y = ev.value;
				if (last_x >= 0 && last_y >= 0)
					tl("[tch] X=%d Y=%d\n", last_x, last_y);
			} else if (ev.type == 1 && ev.code == 0x14a) {
				tl("[tch] BTN_TOUCH %s\n", ev.value ? "DOWN" : "UP");
			}
		}
	}
	close(fd);
	tl("[tch] listen done\n");
	return 0;
}
