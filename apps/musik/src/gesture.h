/*
 * Tryck eller drag med ett finger. Ett finger i taget: andra fingrar ignoreras tills det första
 * släpper. Rör sig fingret mer än MU_DRAG_MM från där det sattes ned blir det ett drag (rullning)
 * resten av vägen, annars är det ett tryck när det släpps.
 */
#ifndef MU_GESTURE_H
#define MU_GESTURE_H

#include <stdbool.h>

#define MU_DRAG_MM 3.0

enum mu_gesture_result { MU_G_NONE, MU_G_TAP, MU_G_DRAG };

struct mu_gesture {
	double slop_px; /* MU_DRAG_MM i px */
	bool down, drag;
	int id;
	double x0, y0, y; /* där fingret sattes ned, senaste y */
};

void mu_gesture_init(struct mu_gesture *g, double px_per_mm);
void mu_gesture_down(struct mu_gesture *g, int id, double x, double y);
/* MU_G_DRAG med *dy = rörelse sedan förra anropet (eller sedan nedsättningen, vid starten). */
enum mu_gesture_result mu_gesture_motion(struct mu_gesture *g, int id, double x, double y, double *dy);
/* MU_G_TAP om fingret aldrig blev ett drag; tryckpunkten är (x0, y0). */
enum mu_gesture_result mu_gesture_up(struct mu_gesture *g, int id);
void mu_gesture_cancel(struct mu_gesture *g);

#endif
