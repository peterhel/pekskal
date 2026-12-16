#include "appwatch.h"

#include <errno.h>
#include <limits.h>
#include <string.h>
#include <sys/inotify.h>
#include <unistd.h>

#define MASK (IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE)

int pk_appwatch_init(struct pk_appwatch *w, FILE *log)
{
	memset(w, 0, sizeof(*w));
	w->log = log;
	w->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (w->fd < 0 && log)
		fprintf(log, "pekskal: inotify: %s, applistan läses bara vid start\n", strerror(errno));
	return w->fd;
}

int pk_appwatch_add(struct pk_appwatch *w, const char *path)
{
	const char *slash = strrchr(path, '/');
	if (w->fd < 0 || w->n == PK_APPWATCH_MAX || !slash || !slash[1] || strlen(slash + 1) >= PK_APPWATCH_NAME_MAX)
		return -1;
	char dir[PATH_MAX];
	size_t len = slash == path ? 1 : (size_t)(slash - path);
	if (len >= sizeof(dir))
		return -1;
	memcpy(dir, path, len);
	dir[len] = 0;
	/* Samma katalog två gånger ger samma wd; masken är densamma. */
	int wd = inotify_add_watch(w->fd, dir, MASK | IN_ONLYDIR);
	if (wd < 0) {
		if (w->log)
			fprintf(w->log, "pekskal: %s bevakas inte (%s: %s)\n", path, dir, strerror(errno));
		return -1;
	}
	w->w[w->n].wd = wd;
	snprintf(w->w[w->n].name, sizeof(w->w[w->n].name), "%s", slash + 1);
	w->n++;
	return 0;
}

int pk_appwatch_read(struct pk_appwatch *w, uint64_t now_us)
{
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	int changed = 0;
	for (;;) {
		ssize_t n = read(w->fd, buf, sizeof(buf));
		if (n < 0)
			return errno == EAGAIN ? changed : -1;
		if (n == 0)
			return -1;
		for (char *p = buf; p < buf + n;) {
			const struct inotify_event *ev = (const struct inotify_event *)p;
			p += sizeof(*ev) + ev->len;
			/* Kön flödade över: vad som helst kan ha ändrats. */
			bool hit = ev->mask & IN_Q_OVERFLOW;
			for (int i = 0; i < w->n && !hit && ev->len; i++)
				hit = ev->wd == w->w[i].wd && !strcmp(ev->name, w->w[i].name);
			if (hit) {
				w->due = now_us + PK_APPWATCH_DEBOUNCE_MS * 1000ULL;
				changed = 1;
			}
		}
	}
}

bool pk_appwatch_due(struct pk_appwatch *w, uint64_t now_us)
{
	if (!w->due || now_us < w->due)
		return false;
	w->due = 0;
	return true;
}

uint64_t pk_appwatch_deadline(const struct pk_appwatch *w)
{
	return w->due;
}

void pk_appwatch_finish(struct pk_appwatch *w)
{
	if (w->fd >= 0)
		close(w->fd);
	w->fd = -1;
	w->n = 0;
	w->due = 0;
}
