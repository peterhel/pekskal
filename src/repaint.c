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
	if (until <= r->window_us)
		return 0;
	r->due = now_us + (uint64_t)(until - r->window_us);
	return until - r->window_us;
}

void pk_repaint_painted(struct pk_repaint *r, uint64_t now_us)
{
	r->target = r->last_vblank ? next_vblank(r, now_us) : 0;
	if (r->due && now_us >= r->due) {
		uint64_t late = now_us - r->due;
		r->late_sum += late;
		if (late > r->late_max)
			r->late_max = late;
		r->lates++;
	}
	r->due = 0;
	if (r->npend) {
		r->overwritten += r->npend - 1;
		r->shown_t = r->commit_t;
	}
	r->npend = 0;
	r->commit_t = 0;
}

void pk_repaint_commit(struct pk_repaint *r, uint64_t t_us, uint64_t cost_us)
{
	if (cost_us > r->commit_cost)
		r->commit_cost = cost_us;
	r->commits++;
	r->npend++;
	r->commit_t = t_us;
	if (r->target)
		r->during_flip++;
	if (r->last_vblank) {
		uint64_t until = next_vblank(r, t_us) - t_us;
		r->phase[until < 4000 ? 0 : until < 8000 ? 1 : until < 12000 ? 2 : 3]++;
	}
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
	us += r->commit_cost;
	r->commit_cost = 0;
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
	if (r->shown_t && t_us >= r->shown_t) {
		uint64_t lat = t_us - r->shown_t;
		r->lat_sum += lat;
		if (lat > r->lat_max)
			r->lat_max = lat;
		r->lats++;
	}
	r->shown_t = 0;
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
			if (r->out && r->commits)
				fprintf(r->out, "repaint: %d commits, %d överskrivna, %d under flip, före vblank 0–4/4–8/8–12/12– ms: "
						"%d/%d/%d/%d; commit→flip snitt %.2f ms, längst %.2f ms; "
						"start efter fönstret snitt %.2f ms, längst %.2f ms\n",
					r->commits, r->overwritten, r->during_flip, r->phase[0], r->phase[1], r->phase[2], r->phase[3],
					r->lats ? r->lat_sum / 1000.0 / r->lats : 0.0, r->lat_max / 1000.0,
					r->lates ? r->late_sum / 1000.0 / r->lates : 0.0, r->late_max / 1000.0);
			r->frames = r->missed = r->paints = 0;
			r->paint_sum = r->paint_max = 0;
			r->commits = r->overwritten = r->during_flip = r->lats = r->lates = 0;
			r->phase[0] = r->phase[1] = r->phase[2] = r->phase[3] = 0;
			r->lat_sum = r->lat_max = r->late_sum = r->late_max = 0;
		}
	}
	r->last_vblank = t_us;
	r->target = 0;
}
