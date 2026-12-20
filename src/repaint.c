#include "repaint.h"

void pk_repaint_init(struct pk_repaint *r, int window_ms, FILE *out)
{
	*r = (struct pk_repaint){ .window_us = window_ms > 0 ? window_ms * 1000 : 0,
				  .period_us = PK_REPAINT_PERIOD_US,
				  .out = out };
}

/* Första vblank efter now. */
static uint64_t next_vblank(const struct pk_repaint *r, uint64_t now_us)
{
	if (now_us < r->last_vblank)
		return r->last_vblank;
	uint64_t k = (now_us - r->last_vblank) / r->period_us + 1;
	return r->last_vblank + k * r->period_us;
}

int64_t pk_repaint_delay(struct pk_repaint *r, uint64_t now_us)
{
	if (!r->window_us || !r->last_vblank)
		return 0;
	int64_t until = (int64_t)(next_vblank(r, now_us) - now_us);
	return until <= r->window_us ? 0 : until - r->window_us;
}

void pk_repaint_painted(struct pk_repaint *r, uint64_t now_us)
{
	r->target = r->last_vblank ? next_vblank(r, now_us) : 0;
}

void pk_repaint_paint_time(struct pk_repaint *r, uint64_t us)
{
	r->paint_sum += us;
	if (us > r->paint_max)
		r->paint_max = us;
	r->paints++;
}

void pk_repaint_flip(struct pk_repaint *r, uint64_t t_us)
{
	if (r->last_vblank && t_us > r->last_vblank) {
		/* En flip per bildruta i följd ger perioden; längre glapp (vila) bara fasen. */
		int64_t dt = (int64_t)(t_us - r->last_vblank);
		if (dt > r->period_us / 2 && dt < r->period_us * 3 / 2)
			r->period_us += (dt - r->period_us) / 8;
	}
	if (r->target) {
		if (!r->frames++)
			r->first_flip = t_us;
		if (t_us > r->target + r->period_us / 2)
			r->missed++;
		if (r->frames == PK_REPAINT_STATS) {
			double fps = t_us > r->first_flip ? (r->frames - 1) * 1e6 / (double)(t_us - r->first_flip) : 0;
			if (r->out)
				fprintf(r->out, "repaint: %d av %d bildrutor missade sin vblank (period %.2f ms, fönster %lld ms), "
						"%.1f bilder/s, målning snitt %.2f ms, längst %.2f ms\n",
					r->missed, r->frames, r->period_us / 1000.0, (long long)(r->window_us / 1000), fps,
					r->paints ? r->paint_sum / 1000.0 / r->paints : 0.0, r->paint_max / 1000.0);
			r->frames = r->missed = r->paints = 0;
			r->paint_sum = r->paint_max = 0;
		}
	}
	r->last_vblank = t_us;
	r->target = 0;
}
