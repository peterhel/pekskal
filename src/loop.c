#include "loop.h"

#include <errno.h>
#include <poll.h>
#include <string.h>

#include "timelog.h"

void pk_loop_init(struct pk_loop *l)
{
	memset(l, 0, sizeof(*l));
	l->wake_ms = -1;
}

int pk_loop_add(struct pk_loop *l, int fd, pk_fd_cb cb, void *data)
{
	if (l->n == PK_LOOP_MAX_FDS)
		return -1;
	l->src[l->n].fd = fd;
	l->src[l->n].cb = cb;
	l->src[l->n].data = data;
	l->n++;
	return 0;
}

void pk_loop_remove(struct pk_loop *l, int fd)
{
	for (int i = 0; i < l->n; i++) {
		if (l->src[i].fd == fd) {
			l->src[i] = l->src[--l->n];
			return;
		}
	}
}

void pk_loop_set_prepare(struct pk_loop *l, pk_prepare_cb cb, void *data)
{
	l->prepare = cb;
	l->prepare_data = data;
}

bool pk_loop_pending(const struct pk_loop *l)
{
	struct pollfd p[PK_LOOP_MAX_FDS];
	for (int i = 0; i < l->n; i++)
		p[i] = (struct pollfd){ .fd = l->src[i].fd, .events = POLLIN };
	return poll(p, l->n, 0) > 0;
}

int pk_loop_once(struct pk_loop *l, int timeout_ms)
{
	l->wake_ms = -1;
	l->skip_us = 0;
	if (l->prepare)
		l->prepare(l->prepare_data);
	if (l->quit)
		return 0;
	if (l->woke_us) {
		uint64_t busy = pk_now_us() - l->woke_us - l->skip_us;
		if (busy > l->busy_max_us)
			l->busy_max_us = busy;
	}
	if (l->wake_ms >= 0 && (timeout_ms < 0 || l->wake_ms < timeout_ms))
		timeout_ms = l->wake_ms;
	struct pollfd p[PK_LOOP_MAX_FDS];
	int n = l->n;
	for (int i = 0; i < n; i++)
		p[i] = (struct pollfd){ .fd = l->src[i].fd, .events = POLLIN };
	int r = poll(p, n, timeout_ms);
	l->woke_us = pk_now_us();
	if (r < 0)
		return errno == EINTR ? 0 : -1;
	/* En callback kan ta bort källor; matcha på fd i stället för index. */
	for (int i = 0; i < n && !l->quit; i++) {
		if (!p[i].revents)
			continue;
		for (int j = 0; j < l->n; j++) {
			if (l->src[j].fd == p[i].fd) {
				l->src[j].cb(l->src[j].data, p[i].fd, p[i].revents);
				break;
			}
		}
	}
	return 0;
}

int pk_loop_run(struct pk_loop *l)
{
	while (!l->quit)
		if (pk_loop_once(l, -1))
			return -1;
	return 0;
}
