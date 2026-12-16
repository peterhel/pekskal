#include "display_priv.h"

#include <stdlib.h>
#include <time.h>

void pk_display_flip_done(struct pk_display *d, uint64_t t_us)
{
	d->front ^= 1;
	d->pending = false;
	if (d->flip_cb)
		d->flip_cb(d->flip_data, t_us);
}

void pk_display_close(struct pk_display *d)
{
	if (d)
		d->ops->close(d);
}

int pk_display_width(const struct pk_display *d) { return d->buf[0].w; }
int pk_display_height(const struct pk_display *d) { return d->buf[0].h; }

void pk_display_mm(const struct pk_display *d, int *w_mm, int *h_mm)
{
	*w_mm = d->w_mm;
	*h_mm = d->h_mm;
}

void pk_display_set_flip_cb(struct pk_display *d, pk_flip_cb cb, void *data)
{
	d->flip_cb = cb;
	d->flip_data = data;
}

struct pk_fb *pk_display_back(struct pk_display *d) { return &d->buf[d->front ^ 1]; }
struct pk_fb *pk_display_front(struct pk_display *d) { return &d->buf[d->front]; }
bool pk_display_flip_pending(const struct pk_display *d) { return d->pending; }
int pk_display_fd(const struct pk_display *d) { return d->fd; }

int pk_display_flip(struct pk_display *d)
{
	if (d->pending || d->off)
		return -1;
	return d->ops->flip(d);
}

int pk_display_set_power(struct pk_display *d, bool on)
{
	if (d->pending)
		return -1;
	if (d->off == !on)
		return 0;
	if (d->ops->set_power && d->ops->set_power(d, on))
		return -1;
	d->off = !on;
	return 0;
}

bool pk_display_on(const struct pk_display *d) { return !d->off; }

int pk_display_dispatch(struct pk_display *d)
{
	return d->ops->dispatch ? d->ops->dispatch(d) : 0;
}

/* ---- headless ---- */

static int headless_flip(struct pk_display *d)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	d->pending = true;
	pk_display_flip_done(d, (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
	return 0;
}

static void headless_close(struct pk_display *d)
{
	free(d->buf[0].px);
	free(d->buf[1].px);
	free(d);
}

static const struct pk_display_ops headless_ops = {
	.flip = headless_flip,
	.close = headless_close,
};

struct pk_display *pk_display_open_headless(int w, int h)
{
	struct pk_display *d = calloc(1, sizeof(*d));
	if (!d)
		return NULL;
	d->ops = &headless_ops;
	d->fd = -1;
	for (int i = 0; i < 2; i++) {
		d->buf[i] = (struct pk_fb){ calloc((size_t)w * h, sizeof(uint32_t)), w, h, w };
		if (!d->buf[i].px) {
			headless_close(d);
			return NULL;
		}
	}
	return d;
}
