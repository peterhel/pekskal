#include "repaint.h"

void pk_repaint_init(struct pk_repaint *r, int window_ms, FILE *out)
{
	bool adaptive = window_ms == PK_REPAINT_AUTO;
	if (adaptive)
		window_ms = PK_REPAINT_DEFAULT_MS;
	*r = (struct pk_repaint){ .window_us = window_ms > 0 ? window_ms * 1000 : 0,
				  .adaptive = adaptive,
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

/* p90 av de senaste målningarna (närmaste rang), plus marginal, inom MIN..MAX. */
static int64_t adapted_window(const struct pk_repaint *r)
{
	uint32_t v[PK_REPAINT_HIST];
	int n = r->nhist;
	for (int i = 0; i < n; i++) { /* insättningssortering: högst 32 tal per målning */
		uint32_t x = r->hist[i];
		int j = i;
		for (; j > 0 && v[j - 1] > x; j--)
			v[j] = v[j - 1];
		v[j] = x;
	}
	int64_t w = (int64_t)v[(9 * n + 9) / 10 - 1] + PK_REPAINT_MARGIN_US;
	return w < PK_REPAINT_MIN_US ? PK_REPAINT_MIN_US : w > PK_REPAINT_MAX_US ? PK_REPAINT_MAX_US : w;
}

void pk_repaint_paint_time(struct pk_repaint *r, uint64_t us)
{
	r->paint_sum += us;
	if (us > r->paint_max)
		r->paint_max = us;
	r->paints++;
	if (!r->adaptive)
		return;
	r->hist[r->hist_at] = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
	r->hist_at = (r->hist_at + 1) % PK_REPAINT_HIST;
	if (r->nhist < PK_REPAINT_HIST)
		r->nhist++;
	r->window_us = adapted_window(r);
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
				fprintf(r->out, "repaint: %d av %d bildrutor missade sin vblank (period %.2f ms, fönster %.1f ms%s), "
						"%.1f bilder/s, målning snitt %.2f ms, längst %.2f ms\n",
					r->missed, r->frames, r->period_us / 1000.0, r->window_us / 1000.0,
					r->adaptive ? " anpassat" : "", fps,
					r->paints ? r->paint_sum / 1000.0 / r->paints : 0.0, r->paint_max / 1000.0);
			r->frames = r->missed = r->paints = 0;
			r->paint_sum = r->paint_max = 0;
		}
	}
	r->last_vblank = t_us;
	r->target = 0;
}
