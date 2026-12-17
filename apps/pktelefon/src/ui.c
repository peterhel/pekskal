#include "ui.h"

#include <stdio.h>
#include <string.h>

#define C_BG 0x161616
#define C_HEAD 0x262626
#define C_KEY 0x2a2a2a
#define C_TEXT 0xf0f0f0
#define C_SUB 0x9a9a9a
#define C_ACCENT 0x4fc3f7
#define C_GREEN 0x2e7d32
#define C_RED 0xc62828
#define C_ON 0x37474f /* en knapp som är på (mikrofonen av, knappsatsen öppen) */

#define DEL_W_MM 18.0
#define BTN_MM 20.0 /* samtalsknapparna, högst */
#define ANSWER_MM 30.0

static const char keys[] = "123456789*0#";

double pt_ui_px_per_mm(const struct pt_ui *ui)
{
	return (double)ui->m.w_px / ui->m.w_mm;
}

void pt_ui_damage(struct pt_ui *ui, struct pk_rect r)
{
	ui->damage = pk_rect_union(ui->damage, pk_rect_intersect(r, (struct pk_rect){ 0, 0, ui->w, ui->h }));
}

static double clamp(double v, double lo, double hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* 3x4 tangenter från y_mm, key_mm höga. */
static int add_keys(struct pt_ui *ui, double y_mm, double key_mm)
{
	int r = 0;
	double col = ui->w_mm / 3;
	for (int i = 0; i < 12; i++)
		r |= pk_zones_add(&ui->zones, &ui->m, PT_HIT_KEY + 256 * keys[i], col * (i % 3),
				  y_mm + key_mm * (i / 3), i % 3 == 2 ? ui->w_mm - 2 * col : col, key_mm);
	return r;
}

/* Zonerna och raderna för vyn. Vyns mått är valda så att PT_MIN_H_MM räcker för alla. */
static int build(struct pt_ui *ui)
{
	struct pk_zones *z = &ui->zones;
	const struct pk_metrics *m = &ui->m;
	double W = ui->w_mm, H = ui->h_mm, S = PT_STATUS_MM, half = W / 2;
	int r = 0;
	pk_zones_clear(z);
	ui->status = pk_mm_rect(m, 0, 0, W, S);
	ui->number = ui->time = (struct pk_rect){ 0 };
	switch (ui->view) {
	case PT_V_KEYPAD:
		ui->number = pk_mm_rect(m, 0, S, W, PT_NUMBER_MM);
		ui->key_mm = clamp((H - S - PT_NUMBER_MM - PT_BIG_MM) / 4, PT_KEY_MIN_MM, PT_KEY_MAX_MM);
		r |= pk_zones_add(z, m, PT_HIT_DEL, W - DEL_W_MM, S, DEL_W_MM, PT_NUMBER_MM);
		r |= add_keys(ui, S + PT_NUMBER_MM, ui->key_mm);
		r |= pk_zones_add(z, m, PT_HIT_CALL, 0, H - PT_BIG_MM, W, PT_BIG_MM);
		break;
	case PT_V_CALL: {
		ui->number = pk_mm_rect(m, 0, S, W, PT_PEER_MM * 0.6);
		ui->time = pk_mm_rect(m, 0, S + PT_PEER_MM * 0.6, W, PT_PEER_MM * 0.4);
		double top = S + PT_PEER_MM, bh = clamp((H - top - PT_BIG_MM) / 2, PT_KEY_MIN_MM, BTN_MM);
		r |= pk_zones_add(z, m, PT_HIT_MUTE, 0, top, half, bh);
		r |= pk_zones_add(z, m, PT_HIT_PAD, half, top, W - half, bh);
		r |= pk_zones_add(z, m, PT_HIT_VOL_DOWN, 0, top + bh, half, bh);
		r |= pk_zones_add(z, m, PT_HIT_VOL_UP, half, top + bh, W - half, bh);
		r |= pk_zones_add(z, m, PT_HIT_HANGUP, 0, H - PT_BIG_MM, W, PT_BIG_MM);
		break;
	}
	case PT_V_DTMF: {
		/* Nummer och tid på en rad, de skickade tecknen under, sedan tangenterna. */
		ui->number = pk_mm_rect(m, 0, S, W * 0.65, PT_NUMBER_MM);
		ui->time = pk_mm_rect(m, W * 0.65, S, W * 0.35, PT_NUMBER_MM);
		double top = S + PT_NUMBER_MM + PT_DTMF_ROW_MM;
		ui->key_mm = clamp((H - top - PT_BIG_MM) / 4, PT_KEY_MIN_MM, PT_KEY_MAX_MM);
		r |= add_keys(ui, top, ui->key_mm);
		r |= pk_zones_add(z, m, PT_HIT_PAD, 0, H - PT_BIG_MM, W / 3, PT_BIG_MM);
		r |= pk_zones_add(z, m, PT_HIT_HANGUP, W / 3, H - PT_BIG_MM, W - W / 3, PT_BIG_MM);
		break;
	}
	case PT_V_INCOMING: {
		double bh = clamp(H / 3, PT_BIG_MM, ANSWER_MM);
		ui->number = pk_mm_rect(m, 0, S, W, H - S - bh);
		r |= pk_zones_add(z, m, PT_HIT_REJECT, 0, H - bh, half, bh);
		r |= pk_zones_add(z, m, PT_HIT_ANSWER, half, H - bh, W - half, bh);
		break;
	}
	}
	ui->damage = (struct pk_rect){ 0, 0, ui->w, ui->h };
	return r;
}

int pt_ui_layout(struct pt_ui *ui, const struct pk_metrics *m, struct pk_font *font, int w, int h)
{
	ui->m = *m;
	ui->font = font;
	ui->w = w;
	ui->h = h;
	ui->w_mm = w * (double)m->w_mm / m->w_px;
	ui->h_mm = h * (double)m->h_mm / m->h_px;
	if (ui->w_mm < PT_MIN_W_MM || ui->h_mm < PT_MIN_H_MM)
		return -1;
	ui->small_px = pk_mm_to_px_y(m, 2.8);
	ui->text_px = pk_mm_to_px_y(m, 3.6);
	ui->big_px = pk_mm_to_px_y(m, 4.6);
	ui->key_px = pk_mm_to_px_y(m, 6.0);
	ui->num_px = pk_mm_to_px_y(m, 7.0);
	return build(ui);
}

static enum pt_view view_of(const struct pt_phone *p)
{
	switch (p->call) {
	case PT_C_INCOMING: return PT_V_INCOMING;
	case PT_C_OUTGOING:
	case PT_C_ACTIVE: return p->dtmf_open ? PT_V_DTMF : PT_V_CALL;
	default: return PT_V_KEYPAD;
	}
}

void pt_ui_update(struct pt_ui *ui, const struct pt_phone *p)
{
	enum pt_view v = view_of(p);
	if (v != ui->view) {
		ui->view = v;
		build(ui); /* gick vyn att lägga ut förut går den nu: PT_MIN_H_MM gäller alla */
	}
	ui->damage = (struct pk_rect){ 0, 0, ui->w, ui->h };
}

static int call_s(const struct pt_phone *p, long now)
{
	return p->call == PT_C_ACTIVE && now > p->t0 ? (int)((now - p->t0) / 1000) : 0;
}

void pt_ui_tick(struct pt_ui *ui, const struct pt_phone *p, long now)
{
	ui->now = now;
	int s = call_s(p, now);
	if (s != ui->shown_s)
		pt_ui_damage(ui, ui->time);
}

void pt_ui_set_vol(struct pt_ui *ui, int pct)
{
	if (pct != ui->vol) {
		ui->vol = pct;
		pt_ui_damage(ui, ui->status);
	}
}

/* ---- ritning ---- */

static int baseline(struct pt_ui *ui, int size, int top, int h)
{
	int asc, desc;
	pk_font_vmetrics(ui->font, size, &asc, &desc);
	return top + (h - (asc + desc)) / 2 + asc;
}

/* Centrerad; för bred text ritas mindre (size, sedan text_px). */
static void centered(struct pt_ui *ui, struct pk_fb *fb, struct pk_rect r, int size, const char *s, uint32_t c)
{
	int pad = pk_mm_to_px_x(&ui->m, PT_PAD_MM);
	if (pk_font_width(ui->font, size, s) > r.w - 2 * pad && size > ui->text_px)
		size = ui->text_px;
	pk_font_draw_centered(ui->font, size, fb, r, s, c);
}

static const struct pk_zone *zone(const struct pt_ui *ui, int id)
{
	for (int i = 0; i < ui->zones.n; i++)
		if (ui->zones.z[i].id == id)
			return &ui->zones.z[i];
	return NULL;
}

/* En knapp: zonen minus en springa runt om, i färgen bg, med texten centrerad. */
static void button(struct pt_ui *ui, struct pk_fb *fb, int id, uint32_t bg, int size, const char *label,
		   uint32_t fg)
{
	const struct pk_zone *z = zone(ui, id);
	if (!z)
		return;
	int g = pk_mm_to_px_x(&ui->m, 0.8);
	struct pk_rect r = { z->px.x + g, z->px.y + g, z->px.w - 2 * g, z->px.h - 2 * g };
	pk_fb_fill(fb, r, bg);
	centered(ui, fb, r, size, label, fg);
}

static void draw_keys(struct pt_ui *ui, struct pk_fb *fb)
{
	for (int i = 0; i < 12; i++) {
		char s[2] = { keys[i], 0 };
		button(ui, fb, PT_HIT_KEY + 256 * keys[i], C_KEY, ui->key_px, s, C_TEXT);
	}
}

static void draw_status(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	struct pk_rect r = ui->status;
	pk_fb_fill(fb, r, C_HEAD);
	int pad = pk_mm_to_px_x(&ui->m, PT_PAD_MM), y = baseline(ui, ui->text_px, r.y, r.h);
	const char *left = ui->view == PT_V_KEYPAD ? "Telefon" : ui->view == PT_V_INCOMING ? "Inkommande samtal" : "Samtal";
	pk_font_draw(ui->font, ui->text_px, fb, r, r.x + pad, y, left, C_TEXT);
	char right[96];
	uint32_t c = C_SUB;
	if (ui->view == PT_V_KEYPAD || ui->view == PT_V_INCOMING) {
		const char *s = p->link == PT_L_CONNECTING ? "Ansluter till baresip…"
				: p->link == PT_L_DOWN     ? "baresip svarar inte"
				: p->reg == PT_R_OK        ? "Registrerad"
				: p->reg == PT_R_FAIL      ? "Inte registrerad"
							   : "Ansluten";
		snprintf(right, sizeof(right), "%s", s);
		if (p->link != PT_L_UP || p->reg == PT_R_FAIL)
			c = C_ACCENT;
	} else {
		char vol[32] = "";
		if (ui->vol >= 0)
			snprintf(vol, sizeof(vol), "Högtalare %d %%", ui->vol);
		snprintf(right, sizeof(right), "%s%s%s", p->muted ? "Mikrofon av" : "", p->muted && vol[0] ? " · " : "",
			 vol);
		if (p->muted)
			c = C_ACCENT;
	}
	int w = pk_font_width(ui->font, ui->text_px, right);
	pk_font_draw(ui->font, ui->text_px, fb, r, r.x + r.w - pad - w, y, right, c);
}

static void draw_time(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	struct pk_rect r = ui->time;
	if (pk_rect_empty(r))
		return;
	pk_fb_fill(fb, r, C_BG);
	char s[32];
	int t = call_s(p, ui->now);
	ui->shown_s = t;
	if (p->call == PT_C_ACTIVE)
		snprintf(s, sizeof(s), "%d:%02d", t / 60, t % 60);
	else
		snprintf(s, sizeof(s), "%s", p->remote_ringing ? "Det ringer…" : "Ringer upp…");
	centered(ui, fb, r, ui->big_px, s, p->call == PT_C_ACTIVE ? C_TEXT : C_SUB);
}

static void draw_keypad(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	struct pk_rect n = ui->number, d = zone(ui, PT_HIT_DEL)->px;
	struct pk_rect field = { n.x, n.y, d.x - n.x, n.h };
	if (p->dial[0] && p->note[0]) {
		/* Numret står kvar efter samtalet; raden om hur det slutade under. */
		int h = field.h * 2 / 3;
		centered(ui, fb, (struct pk_rect){ field.x, field.y, field.w, h }, ui->num_px, p->dial, C_TEXT);
		centered(ui, fb, (struct pk_rect){ field.x, field.y + h, field.w, field.h - h }, ui->small_px, p->note,
			 C_SUB);
	} else if (p->dial[0]) {
		centered(ui, fb, field, ui->num_px, p->dial, C_TEXT);
	} else if (p->note[0]) {
		centered(ui, fb, field, ui->text_px, p->note, C_SUB);
	}
	if (p->dial[0])
		pk_font_draw_centered(ui->font, ui->text_px, fb, d, "Radera", C_SUB);
	draw_keys(ui, fb);
	button(ui, fb, PT_HIT_CALL, C_GREEN, ui->big_px, "Ring", C_TEXT);
}

/* Namn (litet, om det finns) och nummer i r. */
static void draw_peer(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb, struct pk_rect r, int size)
{
	const char *num = p->number[0] ? p->number : "Okänt nummer";
	if (!p->name[0] || !strcmp(p->name, p->number)) {
		centered(ui, fb, r, size, num, C_TEXT);
		return;
	}
	int h = r.h / 2;
	centered(ui, fb, (struct pk_rect){ r.x, r.y, r.w, h }, size, p->name, C_TEXT);
	centered(ui, fb, (struct pk_rect){ r.x, r.y + h, r.w, r.h - h }, ui->big_px, num, C_SUB);
}

static void draw_call(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	draw_peer(ui, p, fb, ui->number, ui->num_px);
	button(ui, fb, PT_HIT_MUTE, p->muted ? C_ON : C_KEY, ui->big_px, p->muted ? "Mikrofon på" : "Mikrofon av",
	       p->muted ? C_ACCENT : C_TEXT);
	button(ui, fb, PT_HIT_PAD, C_KEY, ui->big_px, "Knappsats", C_TEXT);
	button(ui, fb, PT_HIT_VOL_DOWN, C_KEY, ui->big_px, "Volym −", ui->vol >= 0 ? C_TEXT : C_SUB);
	button(ui, fb, PT_HIT_VOL_UP, C_KEY, ui->big_px, "Volym +", ui->vol >= 0 ? C_TEXT : C_SUB);
	button(ui, fb, PT_HIT_HANGUP, C_RED, ui->big_px, "Lägg på", C_TEXT);
}

static void draw_dtmf(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	centered(ui, fb, ui->number, ui->big_px, p->number[0] ? p->number : "Okänt nummer", C_TEXT);
	double row_y = PT_STATUS_MM + PT_NUMBER_MM;
	struct pk_rect row = pk_mm_rect(&ui->m, 0, row_y, ui->w_mm, PT_DTMF_ROW_MM);
	centered(ui, fb, row, ui->num_px, p->dtmf, C_ACCENT);
	draw_keys(ui, fb);
	button(ui, fb, PT_HIT_PAD, C_ON, ui->big_px, "Dölj", C_TEXT);
	button(ui, fb, PT_HIT_HANGUP, C_RED, ui->big_px, "Lägg på", C_TEXT);
}

static void draw_incoming(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	struct pk_rect r = ui->number;
	draw_peer(ui, p, fb, (struct pk_rect){ r.x, r.y + r.h / 4, r.w, r.h / 2 }, ui->num_px);
	button(ui, fb, PT_HIT_REJECT, C_RED, ui->num_px, "Avvisa", C_TEXT);
	button(ui, fb, PT_HIT_ANSWER, C_GREEN, ui->num_px, "Svara", C_TEXT);
}

void pt_ui_render(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb)
{
	struct pk_rect d = ui->damage;
	if (pk_rect_empty(d))
		return;
	if (!pk_rect_empty(ui->time) && pk_rect_contains(ui->time, d)) {
		draw_time(ui, p, fb);
		return;
	}
	if (pk_rect_contains(ui->status, d)) {
		draw_status(ui, p, fb);
		return;
	}
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, ui->w, ui->h }, C_BG);
	draw_status(ui, p, fb);
	switch (ui->view) {
	case PT_V_KEYPAD: draw_keypad(ui, p, fb); break;
	case PT_V_CALL: draw_call(ui, p, fb); break;
	case PT_V_DTMF: draw_dtmf(ui, p, fb); break;
	case PT_V_INCOMING: draw_incoming(ui, p, fb); break;
	}
	draw_time(ui, p, fb);
	ui->damage = (struct pk_rect){ 0, 0, ui->w, ui->h };
}

enum pt_hit pt_ui_hit(const struct pt_ui *ui, int x, int y, char *key)
{
	const struct pk_zone *z = pk_zones_hit(&ui->zones, x, y);
	if (!z)
		return PT_HIT_NONE;
	if (z->id >= 256) {
		*key = (char)(z->id / 256);
		return PT_HIT_KEY;
	}
	return z->id;
}
