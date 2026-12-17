#include "ui_shell.h"

#include <stdio.h>
#include <string.h>

#include "font.h"

int pk_ui_init(struct pk_ui *ui, struct pk_comp *comp, const struct pk_metrics *m,
	       const char *font_path)
{
	memset(ui, 0, sizeof(*ui));
	ui->comp = comp;
	ui->m0 = *m;
	ui->font = pk_font_open(font_path);
	if (!ui->font)
		return -1;
	if (pk_home_init(&ui->home, comp, ui->font, m) || pk_kbd_init(&ui->kbd, comp, ui->font, m))
		return -1;
	pk_kbd_set_on_key(&ui->kbd, pk_home_type, &ui->home);
	if (!ui->home.ntiles) {
		fprintf(stderr, "pekskal: panelen %dx%d mm är för låg för hem och tangentbord; ange "
				"rätt storlek med --mm BREDDxHÖJD\n", m->w_mm, m->h_mm);
		return -1;
	}
	return 0;
}

void pk_ui_finish(struct pk_ui *ui)
{
	pk_home_finish(&ui->home);
	pk_font_close(ui->font);
	ui->font = NULL;
}

int pk_ui_rotate(struct pk_ui *ui, int q)
{
	if ((q & 3) == ui->comp->rot)
		return 0;
	struct pk_metrics m = pk_mm_turn(&ui->m0, q);
	pk_comp_set_rot(ui->comp, q);
	return pk_home_set_metrics(&ui->home, &m) || pk_kbd_set_metrics(&ui->kbd, &m) ? -1 : 0;
}

static bool route(struct pk_ui *ui, const struct pk_touch_event *ev)
{
	if (pk_kbd_touch(&ui->kbd, ev))
		return true;
	const struct pk_surface *app = &ui->comp->surf[PK_SURF_APP];
	if (app->visible && pk_rect_contains(app->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 }))
		return false;
	return pk_home_touch(&ui->home, ev);
}

bool pk_ui_touch(struct pk_ui *ui, const struct pk_touch_event *ev)
{
	unsigned seq = ui->comp->seq;
	bool taken = route(ui, ev);
	if (ui->log && ev->type == PK_TOUCH_DOWN && ui->comp->seq != seq)
		pk_timelog_input(ui->log, ev->t_us, ev->x, ev->y);
	return taken;
}

struct pk_rect pk_ui_app_area(const struct pk_ui *ui)
{
	return (struct pk_rect){ 0, 0, ui->comp->w, ui->kbd.rect.y };
}
