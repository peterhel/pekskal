#include "ui_bar.h"

#include <stdio.h>
#include <string.h>

#include "font.h"

#define BAR_BG pk_rgb(0xf4, 0xf4, 0xf0)
#define BAR_FG pk_rgb(0x10, 0x10, 0x10)
#define BTN_BG pk_rgb(0xd0, 0xd0, 0xc8)
#define TEXT_MM 5.0
#define MARGIN_MM 4.0
#define PAD_MM 1.5 /* knapparnas kant mot radens över- och underkant */
/* Zonerna längs raden i mm: Hem, Esc, Meny och Tgb från vänster, × längst till höger. */
#define HOME_W_MM 26.0
#define ESC_W_MM 18.0
#define MENU_W_MM 22.0
#define KBD_W_MM 18.0
#define GAP_MM 2.0
#define CLOSE_W_MM 12.0
/* Stående är raden bara skärmens bredd: smalare knappar, så att namnet ryms. */
#define PORT_HOME_W_MM 23.0
#define PORT_ESC_W_MM 13.0
#define PORT_MENU_W_MM 17.0
#define PORT_KBD_W_MM 13.0

static int baseline(struct pk_bar *b, struct pk_rect r)
{
	int asc, desc;
	pk_font_vmetrics(b->font, b->text_px, &asc, &desc);
	return r.y + (r.h - (asc + desc)) / 2 + asc;
}

static void draw_button(struct pk_bar *b, struct pk_fb *fb, struct pk_rect r, const char *label)
{
	int pad = pk_mm_to_px_y(&b->m, PAD_MM);
	pk_fb_fill(fb, (struct pk_rect){ r.x, r.y + pad, r.w, r.h - 2 * pad }, BTN_BG);
	pk_font_draw_centered(b->font, b->text_px, fb, r, label, BAR_FG);
}

static void draw(struct pk_bar *b)
{
	struct pk_fb *fb = pk_surface_fb(b->comp, PK_SURF_BAR);
	struct pk_rect all = { 0, 0, fb->w, fb->h };
	pk_fb_fill(fb, all, BAR_BG);
	int margin = pk_mm_to_px_x(&b->m, MARGIN_MM);
	pk_font_draw(b->font, b->text_px, fb, b->home, b->home.x + margin, baseline(b, b->home), "< Hem", BAR_FG);
	draw_button(b, fb, b->esc, "Esc");
	draw_button(b, fb, b->menu, "Meny");
	draw_button(b, fb, b->kbd, "Tgb");
	pk_font_draw_centered(b->font, b->text_px, fb, b->close, "×", BAR_FG);
	/* Namnet centrerat mellan Tgb och ×; ryms det inte syns början. */
	if (pk_font_width(b->font, b->text_px, b->app_name) <= b->name.w)
		pk_font_draw_centered(b->font, b->text_px, fb, b->name, b->app_name, BAR_FG);
	else
		pk_font_draw(b->font, b->text_px, fb, b->name, b->name.x, baseline(b, b->name), b->app_name, BAR_FG);
	pk_surface_damage(b->comp, PK_SURF_BAR, all);
}

static int add(struct pk_bar *b, enum pk_bar_action id, double x, double w, struct pk_rect *r)
{
	*r = pk_mm_rect(&b->m, x, 0, w, PK_BAR_H_MM);
	return pk_zones_add(&b->zones, &b->m, id, x, 0, w, PK_BAR_H_MM);
}

/* Zonerna och ytan för raden överst på skärmen, med bredare knappar när skärmen ligger. */
static int layout(struct pk_bar *b)
{
	bool landscape = b->m.w_mm > b->m.h_mm;
	b->text_px = pk_mm_to_px_y(&b->m, TEXT_MM);
	pk_zones_clear(&b->zones);
	double home_w = landscape ? HOME_W_MM : PORT_HOME_W_MM, esc_w = landscape ? ESC_W_MM : PORT_ESC_W_MM,
	       menu_w = landscape ? MENU_W_MM : PORT_MENU_W_MM, kbd_w = landscape ? KBD_W_MM : PORT_KBD_W_MM;
	double w = b->m.w_mm, esc = home_w + GAP_MM, menu = esc + esc_w + GAP_MM, kbd = menu + menu_w + GAP_MM;
	if (add(b, PK_BAR_HOME, 0, home_w, &b->home) || add(b, PK_BAR_ESC, esc, esc_w, &b->esc) ||
	    add(b, PK_BAR_MENU, menu, menu_w, &b->menu) || add(b, PK_BAR_KBD, kbd, kbd_w, &b->kbd) ||
	    add(b, PK_BAR_CLOSE, w - CLOSE_W_MM, CLOSE_W_MM, &b->close))
		return -1;
	double name = kbd + kbd_w + GAP_MM;
	b->name = pk_mm_rect(&b->m, name, 0, w - CLOSE_W_MM - GAP_MM - name, PK_BAR_H_MM);
	return pk_surface_alloc(b->comp, PK_SURF_BAR, 0, 0, b->m.w_px, b->home.h);
}

int pk_bar_init(struct pk_bar *b, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m)
{
	memset(b, 0, sizeof(*b));
	b->comp = comp;
	b->font = font;
	b->m = *m;
	return layout(b);
}

int pk_bar_set_metrics(struct pk_bar *b, const struct pk_metrics *m)
{
	b->m = *m;
	if (layout(b))
		return -1;
	if (pk_bar_visible(b)) {
		draw(b);
		pk_surface_set_visible(b->comp, PK_SURF_BAR, true);
	}
	return 0;
}

int pk_bar_show(struct pk_bar *b, const char *name, uint64_t now_us)
{
	if (!b->comp->surf[PK_SURF_BAR].fb.px)
		return -1;
	snprintf(b->app_name, sizeof(b->app_name), "%s", name ? name : "");
	b->hide_at = now_us + PK_BAR_SHOW_US;
	draw(b);
	pk_surface_set_visible(b->comp, PK_SURF_BAR, true);
	return 0;
}

void pk_bar_hide(struct pk_bar *b)
{
	b->hide_at = 0; /* ett finger som gick ned på raden är radens tills det lyfts */
	if (b->comp && b->comp->surf[PK_SURF_BAR].visible)
		pk_surface_set_visible(b->comp, PK_SURF_BAR, false);
}

bool pk_bar_visible(const struct pk_bar *b)
{
	return b->hide_at != 0;
}

void pk_bar_tick(struct pk_bar *b, uint64_t now_us)
{
	if (b->hide_at && now_us >= b->hide_at)
		pk_bar_hide(b);
}

uint64_t pk_bar_deadline(const struct pk_bar *b)
{
	return b->hide_at;
}

bool pk_bar_touch(struct pk_bar *b, const struct pk_touch_event *ev, enum pk_bar_action *act)
{
	*act = PK_BAR_NONE;
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return false;
	if (ev->type != PK_TOUCH_DOWN) {
		bool owned = b->owned[ev->slot];
		if (ev->type == PK_TOUCH_UP)
			b->owned[ev->slot] = false;
		return owned;
	}
	const struct pk_surface *s = &b->comp->surf[PK_SURF_BAR];
	if (!b->hide_at || !s->visible || !pk_rect_contains(s->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 }))
		return false;
	b->owned[ev->slot] = true;
	int x, y;
	pk_surface_from_screen(s, ev->x, ev->y, &x, &y);
	const struct pk_zone *z = pk_zones_hit(&b->zones, x, y);
	*act = z ? (enum pk_bar_action)z->id : PK_BAR_NONE;
	if (*act == PK_BAR_ESC || *act == PK_BAR_MENU || *act == PK_BAR_KBD)
		b->hide_at = ev->t_us + PK_BAR_SHOW_US;
	return true;
}
