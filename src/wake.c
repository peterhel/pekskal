#include "wake.h"

#include <stdio.h>
#include <string.h>

#include "power.h"
#include "wl_app.h"

enum pk_wake_result pk_wake(struct pk_wake *w, const char *push, bool high, uint64_t now_us, int *app)
{
	struct pk_app *a = w->app;
	*app = -1;
	for (int i = 0; i < PK_APP_MAX && *app < 0; i++)
		if (a->e[i].used && a->e[i].push[0] && !strcmp(a->e[i].push, push))
			*app = i;
	if (*app < 0)
		return PK_WAKE_NO_APP;
	struct pk_app_entry *e = &a->e[*app];
	if (high && w->power && !pk_power_screen_on(w->power) && !w->power->menu)
		pk_power_action(w->power, PK_POWER_SHORT, now_us);
	enum pk_wake_result r = e->client || e->pid || e->launching || e->closing ? PK_WAKE_RUNNING :
				pk_app_start(a, *app, false) ? PK_WAKE_FAILED : PK_WAKE_STARTED;
	/* Också en nystartad: fryser viloläget nya appar medan skärmen är av ska den här ändå köra. */
	if (r != PK_WAKE_FAILED && w->thaw)
		w->thaw(w->thaw_data, *app);
	return r;
}
