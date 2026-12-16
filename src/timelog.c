#include "timelog.h"

#include <time.h>

uint64_t pk_now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

void pk_timelog_init(struct pk_timelog *l, FILE *out)
{
	l->out = out;
	l->n = 0;
}

#define AWAIT_MAX_US 1000000

void pk_timelog_input(struct pk_timelog *l, uint64_t t_input_us, int x, int y)
{
	if (!l->out)
		return;
	int keep = 0;
	for (int i = 0; i < l->n; i++) {
		if (l->e[i].await && t_input_us - l->e[i].t_input > AWAIT_MAX_US) {
			fprintf(l->out, "touch x=%d y=%d: ingen commit från klienten\n", l->e[i].x, l->e[i].y);
			continue;
		}
		l->e[keep++] = l->e[i];
	}
	l->n = keep;
	if (l->n == PK_TIMELOG_MAX) {
		fprintf(l->out, "timelog: fullt, tappar tryck\n");
		return;
	}
	l->e[l->n].t_input = t_input_us;
	l->e[l->n].t_drawn = 0;
	l->e[l->n].t_commit = 0;
	l->e[l->n].await = false;
	l->e[l->n].x = x;
	l->e[l->n].y = y;
	l->n++;
}

void pk_timelog_await_commit(struct pk_timelog *l)
{
	if (l->n)
		l->e[l->n - 1].await = true;
}

void pk_timelog_commit(struct pk_timelog *l, uint64_t t_us)
{
	for (int i = 0; i < l->n; i++) {
		if (l->e[i].await) {
			l->e[i].await = false;
			l->e[i].t_commit = t_us;
		}
	}
}

void pk_timelog_drawn(struct pk_timelog *l, uint64_t t_us)
{
	for (int i = 0; i < l->n; i++)
		if (!l->e[i].t_drawn && !l->e[i].await)
			l->e[i].t_drawn = t_us;
}

static double ms(uint64_t us) { return us / 1000.0; }

void pk_timelog_flip(struct pk_timelog *l, uint64_t t_flip_us)
{
	int keep = 0;
	for (int i = 0; i < l->n; i++) {
		if (!l->e[i].t_drawn) {
			l->e[keep++] = l->e[i];
			continue;
		}
		uint64_t in = l->e[i].t_input, dr = l->e[i].t_drawn, cm = l->e[i].t_commit;
		fprintf(l->out,
			"touch x=%d y=%d input=%.3f drawn=%.3f flip=%.3f input->drawn=%.3f "
			"input->flip=%.3f ms",
			l->e[i].x, l->e[i].y, ms(in), ms(dr), ms(t_flip_us), ms(dr) - ms(in),
			ms(t_flip_us) - ms(in));
		if (cm)
			fprintf(l->out, " (klient: commit=%.3f input->commit=%.3f ms)", ms(cm), ms(cm) - ms(in));
		fputc('\n', l->out);
	}
	l->n = keep;
	fflush(l->out);
}
