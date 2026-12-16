#include "touch.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int pk_abs_to_px(int v, int min, int max, int px)
{
	if (max <= min)
		return 0;
	long r = (long)(v - min) * px / ((long)max - min + 1);
	if (r < 0)
		return 0;
	if (r > px - 1)
		return px - 1;
	return (int)r;
}

void pk_touch_init(struct pk_touch *t, struct pk_touch_axis ax, struct pk_touch_axis ay,
		   pk_touch_cb cb, void *data)
{
	memset(t, 0, sizeof(*t));
	t->fd = -1;
	t->ax = ax;
	t->ay = ay;
	t->cb = cb;
	t->data = data;
	for (int i = 0; i < PK_TOUCH_DEV_SLOTS; i++)
		t->s[i].id = -1;
}

/* Skala, och vänd sedan enligt flaggorna, i skärmens koordinater. */
static void to_screen(const struct pk_touch *t, int raw_x, int raw_y, int *x, int *y)
{
	int sx = pk_abs_to_px(raw_x, t->ax.min, t->ax.max, t->ax.px);
	int sy = pk_abs_to_px(raw_y, t->ay.min, t->ay.max, t->ay.px);
	int w = t->ax.px, h = t->ay.px;
	if (t->flags & PK_TOUCH_SWAP_XY) {
		int tmp = sx;
		sx = sy;
		sy = tmp;
		w = t->ay.px;
		h = t->ax.px;
	}
	if (t->flags & PK_TOUCH_INVERT_X)
		sx = w - 1 - sx;
	if (t->flags & PK_TOUCH_INVERT_Y)
		sy = h - 1 - sy;
	*x = sx;
	*y = sy;
}

static void emit(struct pk_touch *t, uint64_t t_us)
{
	for (int i = 0; i < PK_TOUCH_DEV_SLOTS; i++) {
		if (!t->s[i].dirty)
			continue;
		t->s[i].dirty = false;
		struct pk_touch_event ev = { .slot = i, .t_us = t_us };
		to_screen(t, t->s[i].raw_x, t->s[i].raw_y, &ev.x, &ev.y);
		if (t->s[i].id >= 0) {
			ev.type = t->s[i].down ? PK_TOUCH_MOTION : PK_TOUCH_DOWN;
			t->s[i].down = true;
		} else if (t->s[i].down) {
			ev.type = PK_TOUCH_UP;
			t->s[i].down = false;
		} else {
			continue; /* ned och upp inom samma rapport: inget att säga */
		}
		if (t->cb)
			t->cb(t->data, &ev);
	}
}

static int ioctl_get_slots(struct pk_touch *t, unsigned code, int32_t *vals, int n)
{
	struct {
		uint32_t code;
		int32_t vals[PK_TOUCH_DEV_SLOTS];
	} req = { .code = code };
	if (ioctl(t->fd, EVIOCGMTSLOTS(sizeof(req)), &req))
		return -1;
	memcpy(vals, req.vals, sizeof(int32_t) * n);
	return 0;
}

/*
 * Läs om alla slots efter SYN_DROPPED och markera det som skiljer sig. Ett finger som bytt
 * tracking id lyfts först, så att nästa tryck blir DOWN. Går det inte att läsa: lyft alla.
 */
static void resync(struct pk_touch *t, uint64_t t_us)
{
	int32_t id[PK_TOUCH_DEV_SLOTS], x[PK_TOUCH_DEV_SLOTS], y[PK_TOUCH_DEV_SLOTS];
	bool ok = t->get_slots && t->get_slots(t, ABS_MT_TRACKING_ID, id, PK_TOUCH_DEV_SLOTS) == 0 &&
		  t->get_slots(t, ABS_MT_POSITION_X, x, PK_TOUCH_DEV_SLOTS) == 0 &&
		  t->get_slots(t, ABS_MT_POSITION_Y, y, PK_TOUCH_DEV_SLOTS) == 0;
	if (!ok)
		fprintf(stderr, "pekskal: SYN_DROPPED utan EVIOCGMTSLOTS, lyfter alla fingrar\n");
	for (int i = 0; i < PK_TOUCH_DEV_SLOTS; i++) {
		int nid = ok ? id[i] : -1;
		if (t->s[i].down && nid >= 0 && nid != t->s[i].id) {
			struct pk_touch_event up = { PK_TOUCH_UP, i, 0, 0, t_us };
			to_screen(t, t->s[i].raw_x, t->s[i].raw_y, &up.x, &up.y);
			t->s[i].down = false;
			if (t->cb)
				t->cb(t->data, &up);
		}
		if (nid != t->s[i].id || (ok && (x[i] != t->s[i].raw_x || y[i] != t->s[i].raw_y)) ||
		    (nid >= 0) != t->s[i].down)
			t->s[i].dirty = true;
		t->s[i].id = nid;
		if (ok) {
			t->s[i].raw_x = x[i];
			t->s[i].raw_y = y[i];
		}
	}
	if (t->fd >= 0) {
		struct input_absinfo slot;
		if (ioctl(t->fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0)
			t->slot = slot.value;
	}
}

void pk_touch_feed(struct pk_touch *t, const struct input_event *ev)
{
	if (ev->type == EV_SYN) {
		uint64_t t_us = (uint64_t)ev->input_event_sec * 1000000 + ev->input_event_usec;
		if (ev->code == SYN_DROPPED) {
			/* Det trasiga paketet gäller inte; resync vid nästa SYN_REPORT. */
			t->dropped = true;
			for (int i = 0; i < PK_TOUCH_DEV_SLOTS; i++)
				t->s[i].dirty = false;
		} else if (ev->code == SYN_REPORT) {
			if (t->dropped) {
				t->dropped = false;
				resync(t, t_us);
			}
			emit(t, t_us);
		}
		return;
	}
	if (!t->dropped && ev->type == EV_KEY && ev->code == KEY_LEFTMETA && ev->value != 2 && t->key_cb) {
		t->key_cb(t->key_data, ev->code, ev->value,
			  (uint64_t)ev->input_event_sec * 1000000 + ev->input_event_usec);
		return;
	}
	if (t->dropped || ev->type != EV_ABS)
		return;
	if (ev->code == ABS_MT_SLOT) {
		t->slot = ev->value;
		return;
	}
	if (t->slot < 0 || t->slot >= PK_TOUCH_DEV_SLOTS)
		return;
	switch (ev->code) {
	case ABS_MT_TRACKING_ID:
		t->s[t->slot].id = ev->value;
		break;
	case ABS_MT_POSITION_X:
		t->s[t->slot].raw_x = ev->value;
		break;
	case ABS_MT_POSITION_Y:
		t->s[t->slot].raw_y = ev->value;
		break;
	default:
		return;
	}
	t->s[t->slot].dirty = true;
}

int pk_touch_open(struct pk_touch *t, const char *path, int w_px, int h_px, unsigned flags,
		  pk_touch_cb cb, void *data)
{
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "pekskal: %s: %s\n", path, strerror(errno));
		return -1;
	}
	struct input_absinfo x, y, slot;
	if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &x) || ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &y)) {
		fprintf(stderr, "pekskal: %s saknar ABS_MT_POSITION: %s\n", path, strerror(errno));
		close(fd);
		return -1;
	}
	int clk = CLOCK_MONOTONIC;
	if (ioctl(fd, EVIOCSCLOCKID, &clk))
		fprintf(stderr, "pekskal: EVIOCSCLOCKID: %s (tiderna blir realtid)\n", strerror(errno));
	/* Med swap hamnar enhetens X längs skärmens höjd. */
	bool swap = flags & PK_TOUCH_SWAP_XY;
	pk_touch_init(t, (struct pk_touch_axis){ x.minimum, x.maximum, swap ? h_px : w_px },
		      (struct pk_touch_axis){ y.minimum, y.maximum, swap ? w_px : h_px }, cb, data);
	t->flags = flags;
	t->fd = fd;
	t->get_slots = ioctl_get_slots;
	if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0)
		t->slot = slot.value;
	fprintf(stderr, "pekskal: %s x %d..%d y %d..%d -> %dx%d px\n", path, x.minimum, x.maximum,
		y.minimum, y.maximum, w_px, h_px);
	return 0;
}

int pk_touch_read(struct pk_touch *t)
{
	struct input_event ev[64];
	for (;;) {
		ssize_t n = read(t->fd, ev, sizeof(ev));
		if (n < 0)
			return errno == EAGAIN ? 0 : -1;
		if (n == 0)
			return -1;
		for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++)
			pk_touch_feed(t, &ev[i]);
	}
}

void pk_touch_close(struct pk_touch *t)
{
	if (t->fd >= 0)
		close(t->fd);
	t->fd = -1;
}
