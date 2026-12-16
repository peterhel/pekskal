#include "wl_app.h"

void pk_app_show(struct pk_app *a, bool show)
{
	a->shown = show;
	pk_surface_set_visible(a->ui->comp, PK_SURF_APP, show);
	pk_home_set_app_shown(&a->ui->home, show);
}

static void on_key(void *data, const char *utf8, uint32_t keysym)
{
	struct pk_app *a = data;
	if (a->shown && pk_wl_mapped(a->wl)) {
		/* Tangentbordets keysyms är xkb:s, samma som i klientens karta. */
		if (!pk_wl_send_keysym(a->wl, keysym))
			a->key_sent = true;
		return;
	}
	pk_home_type(&a->ui->home, utf8, keysym);
}

static void on_app(void *data, int app)
{
	struct pk_app *a = data;
	if (app == PK_HOME_HOME)
		pk_app_show(a, false);
	else if (pk_wl_mapped(a->wl))
		pk_app_show(a, true);
}

static void on_map(void *data, bool mapped)
{
	pk_app_show(data, mapped);
}

static void on_commit(void *data, uint64_t t_us)
{
	struct pk_app *a = data;
	if (a->log)
		pk_timelog_commit(a->log, t_us);
}

int pk_app_init(struct pk_app *a, struct pk_ui *ui, struct pk_wl *wl, struct pk_timelog *log)
{
	*a = (struct pk_app){ .ui = ui, .wl = wl, .log = log };
	struct pk_rect r = pk_ui_app_area(ui);
	if (pk_surface_alloc(ui->comp, PK_SURF_APP, r.x, r.y, r.w, r.h))
		return -1;
	pk_wl_configure(wl);
	pk_kbd_set_on_key(&ui->kbd, on_key, a);
	pk_home_set_on_app(&ui->home, on_app, a);
	pk_wl_set_map_cb(wl, on_map, a);
	pk_wl_set_commit_cb(wl, on_commit, a);
	return 0;
}

void pk_app_touch(struct pk_app *a, const struct pk_touch_event *ev)
{
	if (pk_wl_touch(a->wl, ev)) {
		if (a->log && ev->type == PK_TOUCH_DOWN) {
			pk_timelog_input(a->log, ev->t_us, ev->x, ev->y);
			pk_timelog_await_commit(a->log);
		}
		return;
	}
	a->key_sent = false;
	pk_ui_touch(a->ui, ev); /* loggar trycket om det ritade något (tangenten) */
	/* Gick tangenten till klienten är det klientens bild som räknas, inte tangentens. */
	struct pk_timelog *l = a->log;
	if (a->key_sent && l && l->n && l->e[l->n - 1].t_input == ev->t_us)
		pk_timelog_await_commit(a->log);
	a->key_sent = false;
}
