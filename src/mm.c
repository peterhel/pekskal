#include "mm.h"

static int scale(double mm, int px, int total_mm)
{
	double v = mm * px / total_mm;
	return (int)(v < 0 ? v - 0.5 : v + 0.5);
}

int pk_mm_to_px_x(const struct pk_metrics *m, double mm)
{
	return scale(mm, m->w_px, m->w_mm);
}

int pk_mm_to_px_y(const struct pk_metrics *m, double mm)
{
	return scale(mm, m->h_px, m->h_mm);
}
