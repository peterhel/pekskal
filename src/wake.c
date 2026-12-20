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

enum pk_open_result pk_wake_open(struct pk_wake *w, const char *url, uint64_t now_us, int *app)
{
	struct pk_app *a = w->app;
	*app = -1;
	for (int i = 0; i < PK_APP_MAX && *app < 0; i++)
		if (a->e[i].used && a->e[i].link && !a->e[i].unknown)
			*app = i;
	if (*app < 0)
		return PK_OPEN_NO_APP;
	if (w->power && !pk_power_screen_on(w->power) && !w->power->menu)
		pk_power_action(w->power, PK_POWER_SHORT, now_us);
	if (w->thaw)
		w->thaw(w->thaw_data, *app);
	int r = pk_app_open(a, *app, url);
	fprintf(stderr, "pekskal: länk till %s: %s\n", a->e[*app].name,
		r < 0 ? "gick inte att starta" : r ? "stängs och startas med den" : "startad med den");
	return r < 0 ? PK_OPEN_FAILED : r ? PK_OPEN_RESTART : PK_OPEN_STARTED;
}

bool pk_wake_activate(struct pk_wake *w, struct wl_client *c, bool trusted, bool launch, uint64_t now_us)
{
	struct pk_app *a = w->app;
	int i = -1;
	for (int k = 0; k < PK_APP_MAX && i < 0; k++)
		if (a->e[k].used && a->e[k].client == c)
			i = k;
	if (i < 0) {
		fprintf(stderr, "pekskal: aktivering från en klient utan app, visas inte\n");
		return false;
	}
	struct pk_app_entry *e = &a->e[i];
	if (a->cur == i)
		return true;
	/* Startnyckeln (GTK visar sitt första fönster med den): appen visas när den mappar om den
	 * fortfarande är vald; valdes den bort under starten (Hem, en annan app) eller startades den i
	 * bakgrunden visas den inte, utom med '|väck'. */
	if (launch && a->pending == i) {
		fprintf(stderr, "pekskal: %s aktiverar sig med sin startnyckel, visas när fönstret kommer\n", e->name);
		return true;
	}
	if (launch && !e->wake) {
		fprintf(stderr, "pekskal: %s aktiverar sig med sin startnyckel men är inte vald: visas inte\n", e->name);
		return false;
	}
	if (!trusted && !e->wake) {
		fprintf(stderr, "pekskal: %s vill visas utan giltig token och har inte |väck: visas inte\n", e->name);
		return false;
	}
	bool woke = false;
	if (w->power && !pk_power_screen_on(w->power) && !w->power->menu) {
		pk_power_action(w->power, PK_POWER_SHORT, now_us);
		woke = true;
	}
	if (w->thaw)
		w->thaw(w->thaw_data, i);
	pk_app_show(a, i);
	fprintf(stderr, "pekskal: %s visas (aktivering, %s)%s\n", e->name, trusted ? "token" : "|väck",
		woke ? ", skärmen tänd" : "");
	return a->cur == i;
}
