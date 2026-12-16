#include "gesture.h"

void mu_gesture_init(struct mu_gesture *g, double px_per_mm)
{
	*g = (struct mu_gesture){ .slop_px = MU_DRAG_MM * px_per_mm };
}

void mu_gesture_down(struct mu_gesture *g, int id, double x, double y)
{
	if (g->down)
		return;
	g->down = true;
	g->drag = false;
	g->id = id;
	g->x0 = x;
	g->y0 = g->y = y;
}

enum mu_gesture_result mu_gesture_motion(struct mu_gesture *g, int id, double x, double y, double *dy)
{
	if (!g->down || id != g->id)
		return MU_G_NONE;
	if (!g->drag) {
		double ddx = x - g->x0, ddy = y - g->y0;
		if (ddx * ddx + ddy * ddy <= g->slop_px * g->slop_px)
			return MU_G_NONE;
		g->drag = true;
	}
	*dy = y - g->y;
	g->y = y;
	return MU_G_DRAG;
}

enum mu_gesture_result mu_gesture_up(struct mu_gesture *g, int id)
{
	if (!g->down || id != g->id)
		return MU_G_NONE;
	g->down = false;
	return g->drag ? MU_G_DRAG : MU_G_TAP;
}

void mu_gesture_cancel(struct mu_gesture *g)
{
	g->down = false;
}
