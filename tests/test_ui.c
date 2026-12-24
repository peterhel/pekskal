/* Värdtester för zoner, font, tangentbord och hem. Allt headless; skärmen dumpas som PPM i build/. */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "applist.h"
#include "appwatch.h"
#include "display.h"
#include "font.h"
#include "icon.h"
#include "kbd.h"
#include "pngw.h"
#include "recent.h"
#include "surface.h"
#include "timelog.h"
#include "ui_bar.h"
#include "ui_home.h"
#include "ui_load.h"
#include "ui_note.h"
#include "ui_toast.h"
#include "ui_vol.h"
#include "ui_shell.h"
#include "wl_server.h"
#include "zones.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

#define CHECK_EQ(a, b)                                                                     \
	do {                                                                               \
		long long _a = (a), _b = (b);                                              \
		checks++;                                                                  \
		if (_a != _b) {                                                            \
			failed++;                                                          \
			fprintf(stderr, "%s:%d: FEL: %s = %lld, väntade %lld\n", __FILE__, \
				__LINE__, #a, _a, _b);                                     \
		}                                                                          \
	} while (0)

static bool overlaps(struct pk_rect a, struct pk_rect b)
{
	return !pk_rect_empty(pk_rect_intersect(a, b));
}

static void test_zones(void)
{
	struct pk_metrics m = { 800, 1280, 107, 172 };
	struct pk_zones zs = { 0 };
	CHECK_EQ(pk_zones_add(&zs, &m, 1, 0, 0, 7.9, 20), -1); /* för smal */
	CHECK_EQ(pk_zones_add(&zs, &m, 1, 0, 0, 20, 7.9), -1); /* för låg */
	CHECK_EQ(zs.n, 0);
	/* Överst först: 2 ligger över 3 där de möts. */
	CHECK_EQ(pk_zones_add(&zs, &m, 2, 10, 10, 10, 10), 0);
	CHECK_EQ(pk_zones_add(&zs, &m, 3, 0, 0, 30, 30), 0);
	CHECK_EQ(pk_zones_add(&zs, &m, 4, 30, 0, 10, 30), 0);
	int x15 = pk_mm_to_px_x(&m, 15), y15 = pk_mm_to_px_y(&m, 15);
	CHECK_EQ(pk_zones_hit(&zs, x15, y15)->id, 2);
	CHECK_EQ(pk_zones_hit(&zs, 1, 1)->id, 3);
	CHECK(pk_zones_hit(&zs, pk_mm_to_px_x(&m, 50), 1) == NULL);
	/* 3 och 4 möts vid 30 mm utan glapp och utan överlapp. */
	int edge = pk_mm_to_px_x(&m, 30);
	CHECK_EQ(pk_zones_hit(&zs, edge - 1, 5)->id, 3);
	CHECK_EQ(pk_zones_hit(&zs, edge, 5)->id, 4);
	CHECK_EQ(zs.z[1].px.x + zs.z[1].px.w, zs.z[2].px.x);
	/* 10 mm på plattan = 74.8 px. */
	CHECK_EQ(zs.z[0].px.w, 75);
	pk_zones_clear(&zs);
	CHECK(pk_zones_hit(&zs, x15, y15) == NULL);
}

static void test_font(void)
{
	struct pk_font *f = pk_font_open(FONT);
	CHECK(f != NULL);
	if (!f)
		return;
	CHECK(pk_font_open("/finns/inte.ttf") == NULL);

	const char *s = "aå€\xff";
	CHECK_EQ(pk_utf8_next(&s), 'a');
	CHECK_EQ(pk_utf8_next(&s), 0xe5);
	CHECK_EQ(pk_utf8_next(&s), 0x20ac);
	CHECK_EQ(pk_utf8_next(&s), 0xfffd);
	CHECK_EQ(pk_utf8_next(&s), 0);

	enum { W = 64, H = 64, SIZE = 40 };
	const uint32_t white = pk_rgb(255, 255, 255), black = 0;
	uint32_t px[W * H];
	struct pk_fb fb = { px, W, H, W };
	pk_fb_fill(&fb, (struct pk_rect){ 0, 0, W, H }, white);
	/* "L" med baslinjen vid y=50 och pennan vid x=10. */
	int end = pk_font_draw(f, SIZE, &fb, (struct pk_rect){ 0, 0, W, H }, 10, 50, "L", black);
	CHECK(end > 10 && end < W);
	int asc, desc;
	pk_font_vmetrics(f, SIZE, &asc, &desc);
	CHECK(asc > SIZE / 2 && asc <= SIZE + 2);
	/* Stammen: mörkt strax till höger om pennan halvvägs upp; foten: mörkt längs baslinjen. */
	int dark = 0, outside = 0, gray = 0;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			uint32_t c = px[y * W + x];
			if (c == white)
				continue;
			dark++;
			if (c != black)
				gray++;
			if (x < 10 || x > end || y > 50 || y < 50 - asc) /* foten får nudda end */
				outside++;
		}
	CHECK(dark > 100);
	CHECK(gray > 0); /* kantutjämning blandad mot den vita bakgrunden */
	CHECK_EQ(outside, 0);
	CHECK_EQ(px[30 * W + 14], black);
	CHECK_EQ(px[48 * W + 25], black);
	CHECK_EQ(px[30 * W + 30], white); /* inne i L:et, ovanför foten */
	/* Klippning: inget utanför clip. */
	pk_fb_fill(&fb, (struct pk_rect){ 0, 0, W, H }, white);
	pk_font_draw(f, SIZE, &fb, (struct pk_rect){ 0, 0, W, 40 }, 10, 50, "L", black);
	for (int x = 0; x < W; x++)
		CHECK_EQ(px[45 * W + x], white);
	/* Cachen: en glyf per (tecken, storlek), ingen ny vid omritning. */
	int n0, n1;
	long b;
	pk_font_cache_stats(f, &n0, &b);
	pk_font_width(f, SIZE, "LLLL");
	pk_font_cache_stats(f, &n1, &b);
	CHECK_EQ(n1, n0);
	pk_font_width(f, SIZE / 2, "L");
	pk_font_cache_stats(f, &n1, &b);
	CHECK_EQ(n1, n0 + 1);
	pk_font_close(f);
}

static void check_layout(int w_mm, int h_mm)
{
	struct pk_metrics m = { 800, 1280, w_mm, h_mm };
	struct pk_comp c;
	pk_comp_init(&c, m.w_px, m.h_px);
	struct pk_ui ui;
	CHECK_EQ(pk_ui_init(&ui, &c, &m, FONT), 0);
	struct pk_rect screen = { 0, 0, m.w_px, m.h_px };
	struct pk_kbd *k = &ui.kbd;
	CHECK_EQ(k->nkeys, 11 + 11 + 9 + 5);
	CHECK_EQ(k->rect.y + k->rect.h, m.h_px); /* längst ned */
	CHECK_EQ(k->rect.w, m.w_px);
	CHECK(pk_rect_contains(screen, k->rect));
	int row_w[PK_KBD_ROWS] = { 0 };
	for (int i = 0; i < k->zones.n; i++) {
		const struct pk_zone *z = &k->zones.z[i];
		CHECK(z->w_mm >= PK_ZONE_MIN_MM && z->h_mm >= PK_ZONE_MIN_MM);
		CHECK(z->w_mm <= 2 * 10.0 || k->keys[i].txt[0][0] == ' ');
		CHECK(pk_rect_contains(k->rect, z->px));
		int r = (int)((z->y_mm - (h_mm - PK_KBD_H_MM)) / PK_KBD_KEY_H_MM + 0.5);
		row_w[r] += z->px.w;
		for (int j = 0; j < i; j++)
			CHECK(!overlaps(z->px, k->zones.z[j].px));
		/* Tangentens yt-rektangel är zonen flyttad in i ytan. */
		CHECK_EQ(k->keys[i].px.y + k->rect.y, z->px.y);
	}
	for (int r = 0; r < PK_KBD_ROWS; r++)
		CHECK_EQ(row_w[r], m.w_px); /* raderna täcker hela bredden utan glapp */
	double unit = (double)w_mm / PK_KBD_COLS;
	CHECK(unit >= 8.0 && unit <= 10.0);
	/* Hemmet: textraden överst, vyn mellan den och tangentbordet. Med alla rutor använda (två
	 * kategorier, två som kör, tre senast använda): rutor minst 12 mm, namnet direkt under, minst
	 * 2 mm mellan grannar, inget utanför skärmens bredd eller över något annat; resten rullar. */
	struct pk_rect area = pk_ui_app_area(&ui);
	struct pk_home *h = &ui.home;
	CHECK_EQ(h->line.y, 0);
	CHECK(!overlaps(h->line, k->rect));
	CHECK(area.h > 0);
	CHECK_EQ(h->ntiles, PK_HOME_TILES_MAX);
	CHECK_EQ(h->view.y, h->line.y + h->line.h);
	CHECK_EQ(h->view.y + h->view.h, k->rect.y);
	CHECK(h->close.w >= pk_mm_to_px_x(&m, 8) && pk_rect_contains(h->line, h->close));
	CHECK_EQ(h->close.x + h->close.w, m.w_px);
	for (int i = 0; i < h->ntiles; i++) {
		char name[16];
		snprintf(name, sizeof(name), "App%d", i);
		pk_home_set_tile(h, i, name, 0x808080);
		pk_home_set_tile_cat(h, i, i % 3 ? "verktyg" : "spel");
	}
	pk_home_set_tile_state(h, 1, true, false);
	pk_home_set_tile_state(h, 2, true, false);
	const int recent[] = { 5, 6, 2, 0 };
	pk_home_set_recent(h, recent, 4);
	CHECK_EQ(h->nheads, 4);
	CHECK_EQ(h->nitems, 2 + 3 + PK_HOME_TILES_MAX);
	int min_px = pk_mm_to_px_x(&m, 12), gap_px = pk_mm_to_px_x(&m, 2);
	for (int i = 0; i < h->nitems; i++) {
		struct pk_rect t = h->item[i].r, l = h->item[i].label;
		CHECK(t.w >= min_px && t.h >= pk_mm_to_px_y(&m, 12));
		CHECK(t.x >= 0 && l.x >= 0 && l.x + l.w <= m.w_px);
		CHECK_EQ(l.y, t.y + t.h); /* namnet direkt under */
		CHECK(l.x <= t.x && l.x + l.w >= t.x + t.w);
		for (int j = 0; j < i; j++) {
			struct pk_rect u = h->item[j].r, ul = h->item[j].label;
			CHECK(!overlaps(pk_rect_union(t, l), pk_rect_union(u, ul)));
			/* Mellanrum: grannar i samma rad, eller raden ovanför med sitt namn. */
			if (u.y == t.y)
				CHECK(t.x - (u.x + u.w) >= gap_px);
			else
				CHECK(t.y - (ul.y + ul.h) >= pk_mm_to_px_y(&m, 2));
		}
	}
	for (int i = 0; i < h->nheads; i++)
		for (int j = 0; j < h->nitems; j++)
			CHECK(!overlaps(h->head[i].r, pk_rect_union(h->item[j].r, h->item[j].label)));
	CHECK(pk_home_scroll_max(h) > 0);
	CHECK_EQ(pk_home_scroll_max(h), h->content_h - h->view.h);
	printf("hem %dx%d mm: vyn %d px, innehållet %d px med %d rutor\n", w_mm, h_mm, h->view.h, h->content_h,
	       h->nitems);
	pk_ui_finish(&ui);
	pk_comp_finish(&c);
}

static void check_too_small(int w_mm, int h_mm)
{
	struct pk_metrics m = { 800, 1280, w_mm, h_mm };
	struct pk_comp c;
	pk_comp_init(&c, m.w_px, m.h_px);
	struct pk_ui ui;
	CHECK_EQ(pk_ui_init(&ui, &c, &m, FONT), -1); /* och ett meddelande om --mm på stderr */
	pk_ui_finish(&ui);
	pk_comp_finish(&c);
}

static void test_layout(void)
{
	check_layout(107, 172); /* plattan */
	check_layout(94, 151);  /* standard */
	check_layout(88, 78);   /* precis tillräckligt */
	check_too_small(87, 151);
	check_too_small(94, 39);
	check_too_small(94, 70);
}

/* Mottagare som ersätter hemmet (så som steg 3 gör). */
static char got[64];
static uint32_t got_sym;
static void on_key(void *data, const char *utf8, uint32_t keysym)
{
	(void)data;
	snprintf(got, sizeof(got), "%s", utf8);
	got_sym = keysym;
}

static int app_hits;
static void on_app(void *data, int app)
{
	(void)data;
	app_hits += app + 1;
}

struct rig {
	struct pk_display *d;
	struct pk_comp c;
	struct pk_metrics m;
	struct pk_ui ui;
};

static int touch(struct rig *r, int key, enum pk_touch_type type, int slot)
{
	struct pk_rect z = r->ui.kbd.zones.z[key].px;
	struct pk_touch_event ev = { type, slot, z.x + z.w / 2, z.y + z.h / 2, 0 };
	return pk_ui_touch(&r->ui, &ev);
}

static void tap(struct rig *r, const char *utf8)
{
	int k = pk_kbd_find(&r->ui.kbd, utf8);
	CHECK(k >= 0);
	if (k < 0)
		return;
	touch(r, k, PK_TOUCH_DOWN, 0);
	touch(r, k, PK_TOUCH_UP, 0);
}

static int special(struct rig *r, enum pk_kbd_kind kind)
{
	for (int i = 0; i < r->ui.kbd.nkeys; i++)
		if (r->ui.kbd.keys[i].kind == kind)
			return i;
	return -1;
}

static void tap_special(struct rig *r, enum pk_kbd_kind kind)
{
	int k = special(r, kind);
	touch(r, k, PK_TOUCH_DOWN, 0);
	touch(r, k, PK_TOUCH_UP, 0);
}

static void frame(struct rig *r)
{
	pk_comp_paint(&r->c, pk_display_back(r->d));
	CHECK_EQ(pk_display_flip(r->d), 0);
}

static long rss_kb(void)
{
	FILE *f = fopen("/proc/self/status", "r");
	char line[128];
	long kb = -1;
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "VmRSS: %ld", &kb) == 1)
			break;
	if (f)
		fclose(f);
	return kb;
}

static int rig_open(struct rig *r, int w_mm, int h_mm)
{
	memset(r, 0, sizeof(*r));
	r->m = (struct pk_metrics){ 800, 1280, w_mm, h_mm };
	r->d = pk_display_open_headless(r->m.w_px, r->m.h_px);
	pk_comp_init(&r->c, r->m.w_px, r->m.h_px);
	int ret = pk_ui_init(&r->ui, &r->c, &r->m, FONT);
	CHECK_EQ(ret, 0);
	if (ret)
		return -1;
	frame(r);
	frame(r); /* båda buffertarna fulla, inget kvar från starten */
	return 0;
}

static void rig_close(struct rig *r)
{
	pk_ui_finish(&r->ui);
	pk_comp_finish(&r->c);
	pk_display_close(r->d);
}

static void test_typing(void)
{
	struct rig r;
	long rss0 = rss_kb();
	if (rig_open(&r, 107, 172))
		return;
	long rss1 = rss_kb();
	CHECK(!pk_comp_has_damage(&r.c));

	/* Ett tryck på 'a': bokstaven i textraden, skadat är bara tangenten och textraden. */
	int a = pk_kbd_find(&r.ui.kbd, "a");
	CHECK(touch(&r, a, PK_TOUCH_DOWN, 0));
	CHECK(strcmp(r.ui.home.text, "a") == 0);
	struct pk_rect key = r.ui.kbd.zones.z[a].px, line = r.ui.home.line;
	bool saw_key = false, saw_line = false;
	for (int i = 0; i < r.c.cur.n; i++) {
		struct pk_rect d = r.c.cur.r[i];
		CHECK(pk_rect_contains(key, d) || pk_rect_contains(line, d));
		saw_key |= overlaps(d, key);
		saw_line |= overlaps(d, line);
	}
	CHECK(saw_key && saw_line);
	/* Tangenten är markerad i nästa bild. */
	frame(&r);
	uint32_t mid = *pk_fb_at(pk_display_front(r.d), key.x + 3 * key.w / 4, key.y + key.h / 2);
	CHECK_EQ(mid, pk_rgb(0x70, 0x90, 0xc0));
	/* UP skadar bara tangenten och skriver inget. */
	CHECK(touch(&r, a, PK_TOUCH_UP, 0));
	CHECK_EQ(r.c.cur.n, 1);
	CHECK(pk_rect_contains(key, r.c.cur.r[0]));
	CHECK(strcmp(r.ui.home.text, "a") == 0);
	frame(&r);

	/* Shift gäller ett tecken; åäö blir versaler; radera tar ett helt tecken. */
	tap_special(&r, PK_KEY_SHIFT);
	CHECK(r.ui.kbd.shift);
	tap(&r, "å");
	CHECK(!r.ui.kbd.shift);
	tap(&r, "ä");
	CHECK(strcmp(r.ui.home.text, "aÅä") == 0);
	tap_special(&r, PK_KEY_BKSP);
	CHECK(strcmp(r.ui.home.text, "aÅ") == 0);
	tap_special(&r, PK_KEY_ENTER);
	CHECK(strcmp(r.ui.home.text, "") == 0);
	tap_special(&r, PK_KEY_BKSP); /* tom rad tål radera */
	CHECK_EQ(r.ui.home.len, 0);

	/* 123-läget. */
	tap_special(&r, PK_KEY_MODE);
	CHECK_EQ(r.ui.kbd.layer, 1);
	tap(&r, "1");
	/* Shift finns inte i 123-läget: tar trycket, ritar inget, ändrar inget. */
	frame(&r);
	CHECK(touch(&r, special(&r, PK_KEY_SHIFT), PK_TOUCH_DOWN, 0));
	CHECK(!r.ui.kbd.shift);
	CHECK(!pk_comp_has_damage(&r.c));
	touch(&r, special(&r, PK_KEY_SHIFT), PK_TOUCH_UP, 0);
	{
		struct pk_rect z = r.ui.kbd.zones.z[special(&r, PK_KEY_SHIFT)].px;
		frame(&r);
		CHECK_EQ(*pk_fb_at(pk_display_front(r.d), z.x + z.w / 2, z.y + z.h / 2),
			 pk_rgb(0x18, 0x1c, 0x24)); /* bara tangentbordets bakgrund */
	}
	tap(&r, "€");
	tap_special(&r, PK_KEY_MODE);
	tap(&r, " ");
	CHECK(strcmp(r.ui.home.text, "1€ ") == 0);

	/* Styr om tangenttrycken som steg 3 gör. */
	pk_kbd_set_on_key(&r.ui.kbd, on_key, NULL);
	tap(&r, "ö");
	CHECK(strcmp(got, "ö") == 0);
	CHECK_EQ(got_sym, 0xf6);
	tap_special(&r, PK_KEY_SHIFT);
	tap(&r, "q");
	CHECK(strcmp(got, "Q") == 0);
	CHECK_EQ(got_sym, 'Q');
	tap_special(&r, PK_KEY_BKSP);
	CHECK(strcmp(got, "\b") == 0);
	CHECK_EQ(got_sym, PK_KEY_BACKSPACE);
	tap_special(&r, PK_KEY_ENTER);
	CHECK_EQ(got_sym, PK_KEY_RETURN);
	tap_special(&r, PK_KEY_MODE);
	tap(&r, "€");
	CHECK_EQ(got_sym, 0x20ac);
	tap_special(&r, PK_KEY_MODE);
	CHECK(strcmp(r.ui.home.text, "1€ ") == 0); /* hemmet fick inget */
	/* Utan pek (kontrollsocketen): samma mottagare och keysyms, även tecken som saknas på tangentbordet. */
	pk_kbd_send(&r.ui.kbd, "Ö");
	CHECK(strcmp(got, "Ö") == 0);
	CHECK_EQ(got_sym, 0xd6);
	pk_kbd_send(&r.ui.kbd, "ł");
	CHECK_EQ(got_sym, 0x01000142);
	pk_kbd_send(&r.ui.kbd, "\n");
	CHECK_EQ(got_sym, PK_KEY_RETURN);
	pk_kbd_send(&r.ui.kbd, "\b");
	CHECK_EQ(got_sym, PK_KEY_BACKSPACE);
	CHECK(!r.ui.kbd.shift);
	pk_kbd_set_on_key(&r.ui.kbd, pk_home_type, &r.ui.home);

	/* Två fingrar: båda markerade, varje UP släpper sin egen. */
	int s = pk_kbd_find(&r.ui.kbd, "s"), d = pk_kbd_find(&r.ui.kbd, "d");
	touch(&r, s, PK_TOUCH_DOWN, 0);
	touch(&r, d, PK_TOUCH_DOWN, 1);
	CHECK_EQ(r.ui.kbd.pressed[0], s);
	CHECK_EQ(r.ui.kbd.pressed[1], d);
	touch(&r, d, PK_TOUCH_UP, 1);
	CHECK_EQ(r.ui.kbd.pressed[1], -1);
	CHECK_EQ(r.ui.kbd.pressed[0], s);
	touch(&r, s, PK_TOUCH_UP, 0);
	CHECK(strcmp(r.ui.home.text, "1€ sd") == 0);

	/* Appens ruta. */
	pk_home_set_on_app(&r.ui.home, on_app, NULL);
	struct pk_rect v = r.ui.home.view;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 2, v.x + v.w / 2, v.y + v.h / 2, 0 };
	CHECK(!pk_ui_touch(&r.ui, &ev)); /* inga rutor: ingen app */
	CHECK_EQ(app_hits, 0);
	pk_home_set_tile(&r.ui.home, 0, "Terminal", PK_HOME_TILE_COLOR);
	pk_home_set_tile(&r.ui.home, 1, "Ett mycket långt appnamn", 0x3366cc);
	CHECK_EQ(pk_home_scroll_max(&r.ui.home), 0); /* två rutor ryms: trycket verkar på DOWN */
	struct pk_rect t = r.ui.home.tile[0].r;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 2, t.x + 2, t.y + 2, 0 };
	CHECK(pk_ui_touch(&r.ui, &ev));
	CHECK_EQ(app_hits, 1);
	/* Namnet under rutan träffar också; ruta 1 ger index 1. */
	struct pk_rect l1 = r.ui.home.tile[1].label;
	ev.y = l1.y + l1.h / 2;
	ev.x = r.ui.home.tile[1].r.x + 2;
	CHECK(pk_ui_touch(&r.ui, &ev));
	CHECK_EQ(app_hits, 3);
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 2, t.x + 2, t.y + 2, 0 };
	app_hits = 1;
	/* Kör-markeringen ritar i rutans hörn. */
	frame(&r);
	struct pk_rect t1 = r.ui.home.tile[1].r;
	int mx = t1.x + t1.w - pk_mm_to_px_x(&r.m, 2.5), my = t1.y + pk_mm_to_px_y(&r.m, 2.5);
	uint32_t before = *pk_fb_at(pk_display_front(r.d), mx, my);
	CHECK_EQ(before, 0x3366cc);
	pk_home_set_tile_state(&r.ui.home, 1, true, false);
	frame(&r);
	CHECK(*pk_fb_at(pk_display_front(r.d), mx, my) != before);
	pk_home_set_tile_state(&r.ui.home, 1, false, false);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), mx, my), before);
	/* Stänger: rutan grå. */
	pk_home_set_tile_state(&r.ui.home, 1, true, true);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t1.x + 1, t1.y + 1), 0x909090);
	pk_home_set_tile_state(&r.ui.home, 1, false, false);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t1.x + 1, t1.y + 1), 0x3366cc);
	/* Olästa: rött med ljus kant i övre vänstra hörnet; 0 tar bort det, och en ny app på rutan också. */
	int ue = pk_mm_to_px_x(&r.m, 0.4) + 2;
	pk_home_set_tile_unread(&r.ui.home, 1, 3);
	CHECK_EQ(r.ui.home.tile[1].unread, 3);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t1.x + ue, t1.y + ue), 0xd01010);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t1.x, t1.y), 0xf4f4f0);
	pk_home_set_tile_unread(&r.ui.home, 1, 0);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t1.x + ue, t1.y + ue), 0x3366cc);
	pk_home_set_tile_unread(&r.ui.home, 1, 12);
	pk_home_set_tile(&r.ui.home, 1, r.ui.home.tile[1].name, 0x3366cc);
	CHECK_EQ(r.ui.home.tile[1].unread, 0);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t1.x + ue, t1.y + ue), 0x3366cc);
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_ui_touch(&r.ui, &ev));
	/* Mellan rutan och tangentbordet: ingen tar trycket. */
	struct pk_rect area = pk_ui_app_area(&r.ui);
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 2, area.x + area.w - 2, area.y + area.h - 2, 0 };
	CHECK(!pk_ui_touch(&r.ui, &ev));
	/* Synlig app-yta täcker rutan: trycket lämnas till appen. */
	CHECK_EQ(pk_surface_alloc(&r.c, PK_SURF_APP, area.x, area.y, area.w, area.h), 0);
	pk_surface_set_visible(&r.c, PK_SURF_APP, true);
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 2, t.x + 2, t.y + 2, 0 };
	CHECK(!pk_ui_touch(&r.ui, &ev));
	CHECK_EQ(app_hits, 1);
	pk_surface_set_visible(&r.c, PK_SURF_APP, false);

	/* Lång text: slutet syns, inget ritas utanför raden. */
	for (int i = 0; i < 60; i++)
		tap(&r, "m");
	frame(&r);

	/* Skriv allt på tangentbordet i båda lägena och med shift: cachen växer till sitt tak. */
	tap_special(&r, PK_KEY_ENTER);
	for (int layer = 0; layer < 2; layer++) {
		for (int sh = 0; sh < 2; sh++)
			for (int i = 0; i < r.ui.kbd.nkeys; i++) {
				if (r.ui.kbd.keys[i].kind != PK_KEY_CHAR)
					continue;
				if (sh)
					tap_special(&r, PK_KEY_SHIFT);
				touch(&r, i, PK_TOUCH_DOWN, 0);
				touch(&r, i, PK_TOUCH_UP, 0);
			}
		tap_special(&r, PK_KEY_MODE);
	}
	tap_special(&r, PK_KEY_ENTER);
	/* Versaler med shift, ! från 123-läget. */
	const char *demo = "Hej på dig, Åsa!";
	tap_special(&r, PK_KEY_SHIFT);
	tap(&r, "h");
	const char *keys[] = { "e", "j", " ", "p", "å", " ", "d", "i", "g", ",", " " };
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		tap(&r, keys[i]);
	tap_special(&r, PK_KEY_SHIFT);
	tap(&r, "å");
	tap(&r, "s");
	tap(&r, "a");
	tap_special(&r, PK_KEY_MODE);
	tap(&r, "!");
	tap_special(&r, PK_KEY_MODE);
	CHECK(strcmp(r.ui.home.text, demo) == 0);
	frame(&r);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "screen-107x172.ppm"), 0);

	int glyphs;
	long bytes;
	pk_font_cache_stats(r.ui.font, &glyphs, &bytes);
	long rss2 = rss_kb();
	printf("rss: före %ld kB, efter hem+tangentbord %ld kB (+%ld), efter alla tangenter %ld kB "
	       "(+%ld); glyfcache %d glyfer, %ld kB\n",
	       rss0, rss1, rss1 - rss0, rss2, rss2 - rss1, glyphs, bytes / 1024);
	CHECK(glyphs < 300);
	CHECK(bytes < 512 * 1024);
	rig_close(&r);

	/* Standardpanelen, för ögonkoll. */
	if (rig_open(&r, 94, 151))
		return;
	tap(&r, "a");
	frame(&r);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "screen-94x151.ppm"), 0);
	rig_close(&r);
}

static void log_flip(void *data, uint64_t t_us)
{
	pk_timelog_flip(data, t_us);
}

/* Som main:s prepare: måla och flippa bara när något är skadat. */
static void prepare(struct rig *r, struct pk_timelog *log)
{
	if (!pk_comp_has_damage(&r->c))
		return;
	pk_comp_paint(&r->c, pk_display_back(r->d));
	pk_timelog_drawn(log, pk_now_us());
	CHECK_EQ(pk_display_flip(r->d), 0);
}

static void press_at(struct rig *r, struct pk_timelog *log, int x, int y, uint64_t t)
{
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, x, y, t };
	pk_ui_touch(&r->ui, &ev);
	prepare(r, log);
	ev.type = PK_TOUCH_UP;
	pk_ui_touch(&r->ui, &ev);
	prepare(r, log);
}

/* Bokstavens pixlar i textraden på skärmen (allt som inte är radens bakgrund). */
static int line_ink(struct rig *r)
{
	struct pk_rect l = r->ui.home.line;
	int n = 0;
	for (int y = l.y; y < l.y + l.h; y++)
		for (int x = l.x; x < l.x + l.w; x++)
			n += *pk_fb_at(pk_display_front(r->d), x, y) != pk_rgb(0xf4, 0xf4, 0xf0);
	return n;
}

static void test_timelog(void)
{
	struct rig r;
	if (rig_open(&r, 107, 172))
		return;
	char *buf = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	struct pk_timelog log;
	pk_timelog_init(&log, f);
	r.ui.log = &log;
	pk_display_set_flip_cb(r.d, log_flip, &log);
	CHECK_EQ(line_ink(&r), 0);

	/* Tryck som inte ritar något, "länge sedan": tom yta och textraden. */
	uint64_t now = pk_now_us(), old = now - 100 * 1000000ull;
	struct pk_rect area = pk_ui_app_area(&r.ui), line = r.ui.home.line;
	press_at(&r, &log, area.x + area.w - 5, area.y + area.h / 2, old);
	press_at(&r, &log, line.x + line.w / 2, line.y + line.h / 2, old);
	CHECK_EQ(log.n, 0);

	struct pk_rect a = r.ui.kbd.zones.z[pk_kbd_find(&r.ui.kbd, "a")].px;
	int ax = a.x + a.w / 2, ay = a.y + a.h / 2;
	press_at(&r, &log, ax, ay, pk_now_us());
	fclose(f);
	int lines = 0, x = -1, y = -1;
	double to_flip = -1;
	for (char *p = buf; (p = strstr(p, "touch ")); p++) {
		lines++;
		sscanf(p, "touch x=%d y=%d", &x, &y);
		char *q = strstr(p, "input->flip=");
		if (q)
			sscanf(q, "input->flip=%lf", &to_flip);
	}
	CHECK_EQ(lines, 1);
	CHECK_EQ(x, ax);
	CHECK_EQ(y, ay);
	CHECK(to_flip >= 0 && to_flip < 1000);
	free(buf);

	/* Själva bokstaven syns i textraden efter flippen, vid radens vänstra marginal. */
	int ink = line_ink(&r);
	CHECK(ink > 50);
	int margin = pk_mm_to_px_x(&r.m, 4.0);
	int right = 0;
	for (int yy = line.y; yy < line.y + line.h; yy++)
		for (int xx = margin + 3 * r.ui.home.text_px / 2; xx < line.w; xx++)
			right += *pk_fb_at(pk_display_front(r.d), xx, yy) != pk_rgb(0xf4, 0xf4, 0xf0);
	CHECK_EQ(right, 0);
	CHECK(strcmp(r.ui.home.text, "a") == 0);
	rig_close(&r);
}

/* Applistan: giltiga rader, kommentarer, felrader (en rad på stderr var), samma namn ersätts. */
static const char *tmpdir(void)
{
	return getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
}

static void put32(FILE *f, uint32_t v)
{
	unsigned char b[4] = { v >> 24, v >> 16, v >> 8, v };
	fwrite(b, 1, 4, f);
}

static void chunk(FILE *f, const char *type, const unsigned char *data, uint32_t n)
{
	put32(f, n);
	fwrite(type, 1, 4, f);
	fwrite(data, 1, n, f);
	put32(f, pk_crc32(pk_crc32(0, type, 4), data, n));
}

/* En RGBA-PNG (8 bitar, okomprimerad deflate) från rgba (w * h * 4 byte). 0 vid lyckat. */
static int write_rgba_png(const char *path, int w, int h, const unsigned char *rgba)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
	unsigned char ihdr[13] = { w >> 24, w >> 16, w >> 8, w, h >> 24, h >> 16, h >> 8, h, 8, 6, 0, 0, 0 };
	chunk(f, "IHDR", ihdr, 13);
	size_t raw_n = (size_t)h * (1 + w * 4);
	unsigned char *raw = malloc(raw_n);
	for (int y = 0; y < h; y++) {
		raw[y * (1 + w * 4)] = 0;
		memcpy(raw + y * (1 + w * 4) + 1, rgba + (size_t)y * w * 4, w * 4);
	}
	size_t nblocks = raw_n / 65535 + 1, z_n = 2 + raw_n + nblocks * 5 + 4, o = 0;
	unsigned char *z = malloc(z_n);
	z[o++] = 0x78;
	z[o++] = 0x01;
	for (size_t i = 0; i < raw_n || i == 0; i += 65535) {
		size_t n = raw_n - i < 65535 ? raw_n - i : 65535;
		z[o++] = i + n == raw_n;
		z[o++] = n & 0xff;
		z[o++] = n >> 8;
		z[o++] = ~n & 0xff;
		z[o++] = (~n >> 8) & 0xff;
		memcpy(z + o, raw + i, n);
		o += n;
		if (i + n == raw_n)
			break;
	}
	uint32_t ad = pk_adler32(1, raw, raw_n);
	unsigned char adb[4] = { ad >> 24, ad >> 16, ad >> 8, ad };
	memcpy(z + o, adb, 4);
	o += 4;
	chunk(f, "IDAT", z, o);
	chunk(f, "IEND", NULL, 0);
	free(raw);
	free(z);
	return fclose(f);
}

/* En kanal ur 0xrrggbb. */
static int ch(uint32_t c, int shift)
{
	return (c >> shift) & 0xff;
}

static bool near(uint32_t got, uint32_t want, int tol)
{
	for (int s = 0; s < 24; s += 8)
		if (abs(ch(got, s) - ch(want, s)) > tol)
			return false;
	return true;
}

static int count_lines(const char *s)
{
	int n = 0;
	for (; s && *s; s++)
		n += *s == '\n';
	return n;
}

static void mkdirs(const char *path)
{
	char p[512];
	snprintf(p, sizeof(p), "%s", path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(p, 0755);
			*s = '/';
		}
	mkdir(p, 0755);
}

static void touch_file(const char *path)
{
	FILE *f = fopen(path, "w");
	if (f)
		fclose(f);
}

static void test_icon_find(void)
{
	char root[256], dir[512], path[600], out[600];
	snprintf(root, sizeof(root), "%s/pk-icons-%d", tmpdir(), (int)getpid());
	snprintf(dir, sizeof(dir), "%s/icons/hicolor/48x48/apps", root);
	mkdirs(dir);
	snprintf(path, sizeof(path), "%s/foo.png", dir);
	touch_file(path);
	snprintf(dir, sizeof(dir), "%s/icons/hicolor/128x128/apps", root);
	mkdirs(dir);
	snprintf(path, sizeof(path), "%s/foo.png", dir);
	touch_file(path);
	/* En katalog med ikonens namn räknas inte. */
	snprintf(dir, sizeof(dir), "%s/icons/hicolor/256x256/apps/foo.png", root);
	mkdirs(dir);
	snprintf(dir, sizeof(dir), "%s/pixmaps", root);
	mkdirs(dir);
	snprintf(path, sizeof(path), "%s/bar.png", dir);
	touch_file(path);

	char *errbuf = NULL;
	size_t errlen = 0;
	FILE *err = open_memstream(&errbuf, &errlen);
	/* Största hicolor-storleken som finns, sedan pixmaps. */
	CHECK_EQ(pk_icon_find("foo", root, out, sizeof(out), err), 0);
	snprintf(path, sizeof(path), "%s/icons/hicolor/128x128/apps/foo.png", root);
	CHECK(!strcmp(out, path));
	CHECK_EQ(pk_icon_find("bar", root, out, sizeof(out), err), 0);
	snprintf(path, sizeof(path), "%s/pixmaps/bar.png", root);
	CHECK(!strcmp(out, path));
	CHECK_EQ(pk_icon_find("/abs/ikon.png", root, out, sizeof(out), err), 0);
	CHECK(!strcmp(out, "/abs/ikon.png"));
	fflush(err);
	CHECK_EQ(errlen, 0);
	/* Fel: en rad var. */
	CHECK_EQ(pk_icon_find("saknas", root, out, sizeof(out), err), -1);
	CHECK_EQ(pk_icon_find("a/b", root, out, sizeof(out), err), -1);
	CHECK_EQ(pk_icon_find("..", root, out, sizeof(out), err), -1);
	CHECK_EQ(pk_icon_find("/abs/ikon.svg", root, out, sizeof(out), err), -1);
	CHECK_EQ(pk_icon_find("foo", root, out, 20, err), -1);
	fclose(err);
	CHECK_EQ(count_lines(errbuf), 5);
	CHECK(strstr(errbuf, "pekskal: ikon saknas: finns inte i hicolor eller pixmaps, rutan får en bokstav"));
	CHECK(strstr(errbuf, "ikon a/b: varken"));
	CHECK(strstr(errbuf, "SVG stöds inte"));
	free(errbuf);
	char cmd[600];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
	CHECK_EQ(system(cmd), 0);
}

/* Ladda path till w x h utan rundning; err får felraden. */
static int load(const char *path, int w, int h, uint32_t bg, uint32_t *out, FILE *err)
{
	return pk_icon_load(path, w, h, bg, 0, 0, out, err);
}

static void test_icon_load(void)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/pk-ikon-%d.png", tmpdir(), (int)getpid());
	uint32_t out[16 * 16];

	/* 2x2 opak till 2x2: samma pixlar. */
	const unsigned char px4[] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
	CHECK_EQ(write_rgba_png(path, 2, 2, px4), 0);
	CHECK_EQ(load(path, 2, 2, 0, out, stderr), 0);
	CHECK_EQ(out[0], 0xff0000);
	CHECK_EQ(out[1], 0x00ff00);
	CHECK_EQ(out[2], 0x0000ff);
	CHECK_EQ(out[3], 0xffffff);

	/* 4x4, vänster halva svart och höger vit: till 2x2 är det samma halvor, till 1x1 grått. */
	unsigned char half[4 * 4 * 4];
	for (int i = 0; i < 16; i++) {
		unsigned char v = i % 4 < 2 ? 0 : 255;
		half[i * 4] = half[i * 4 + 1] = half[i * 4 + 2] = v;
		half[i * 4 + 3] = 255;
	}
	CHECK_EQ(write_rgba_png(path, 4, 4, half), 0);
	CHECK_EQ(load(path, 2, 2, 0x123456, out, stderr), 0);
	CHECK(out[0] == 0 && out[2] == 0 && out[1] == 0xffffff && out[3] == 0xffffff);
	CHECK_EQ(load(path, 1, 1, 0x123456, out, stderr), 0);
	CHECK(near(out[0], 0x808080, 1));
	/* 3 -> 2: areafiltret ger mittpixeln halva vikten var. Rad: svart, vit, svart. */
	unsigned char three[3 * 4];
	for (int i = 0; i < 3; i++) {
		three[i * 4] = three[i * 4 + 1] = three[i * 4 + 2] = i == 1 ? 255 : 0;
		three[i * 4 + 3] = 255;
	}
	CHECK_EQ(write_rgba_png(path, 3, 1, three), 0);
	CHECK_EQ(load(path, 2, 2, 0x0000ff, out, stderr), 0);
	/* 3x1 ryms som 2x1 (avrundat 0,67 -> 1 rad) mitt i rutan; resten bakgrund. */
	CHECK(near(out[0], 0x555555, 1) && near(out[1], 0x555555, 1));
	CHECK(out[2] == 0x0000ff && out[3] == 0x0000ff);

	/* Alfa mot bakgrunden: halvgenomskinligt rött på blått, och helt genomskinligt med skräpfärg. */
	const unsigned char alpha[] = { 255, 0, 0, 128, 0, 255, 0, 0 };
	CHECK_EQ(write_rgba_png(path, 2, 1, alpha), 0);
	CHECK_EQ(load(path, 2, 1, 0x0000ff, out, stderr), 0);
	CHECK(near(out[0], 0x80007f, 1));
	CHECK_EQ(out[1], 0x0000ff);

	/* Sidförhållandet: 4x2 i 4x4 blir rader 1-2, bakgrund över och under. Liten bild växer linjärt. */
	unsigned char wide[4 * 2 * 4];
	for (int i = 0; i < 8; i++) {
		wide[i * 4] = 200, wide[i * 4 + 1] = 100, wide[i * 4 + 2] = 50, wide[i * 4 + 3] = 255;
	}
	CHECK_EQ(write_rgba_png(path, 4, 2, wide), 0);
	CHECK_EQ(load(path, 4, 4, 0x000000, out, stderr), 0);
	CHECK_EQ(out[0], 0);
	CHECK_EQ(out[15], 0);
	CHECK_EQ(out[4], 0xc86432);
	CHECK_EQ(out[11], 0xc86432);
	CHECK_EQ(load(path, 16, 16, 0x000000, out, stderr), 0);
	CHECK_EQ(out[0], 0);
	CHECK_EQ(out[8 * 16 + 8], 0xc86432);

	/* Rundade hörn: hörnpixeln blir outside, mitten och kanternas mitt är bilden. */
	CHECK_EQ(write_rgba_png(path, 4, 4, half), 0);
	CHECK_EQ(pk_icon_load(path, 16, 16, 0, 5, 0x00ff00, out, stderr), 0);
	CHECK_EQ(out[0], 0x00ff00);
	CHECK_EQ(out[15], 0x00ff00);
	CHECK_EQ(out[15 * 16], 0x00ff00);
	CHECK_EQ(out[16 * 16 - 1], 0x00ff00);
	CHECK_EQ(out[8 * 16], 0);
	CHECK_EQ(out[8 * 16 + 15], 0xffffff);
	CHECK_EQ(out[5], 0); /* precis utanför hörnet */

	/* Fel: en rad var, out orörd. */
	char *errbuf = NULL;
	size_t errlen = 0;
	FILE *err = open_memstream(&errbuf, &errlen);
	out[0] = 0xabcdef;
	CHECK_EQ(load("/finns/inte.png", 4, 4, 0, out, err), -1);
	FILE *f = fopen(path, "w");
	fputs("ingen png alls", f);
	fclose(f);
	CHECK_EQ(load(path, 4, 4, 0, out, err), -1);
	/* Rätt huvud men trasiga data. */
	CHECK_EQ(write_rgba_png(path, 4, 4, half), 0);
	f = fopen(path, "r+");
	fseek(f, 45, SEEK_SET);
	fputs("XXXXXXXXXXXXXXXX", f);
	fclose(f);
	CHECK_EQ(load(path, 4, 4, 0, out, err), -1);
	/* Större än 4096 px: bara huvudet behövs för att avvisa den. */
	unsigned char *row = calloc(4097 * 4, 1);
	CHECK_EQ(write_rgba_png(path, 4097, 1, row), 0);
	free(row);
	CHECK_EQ(load(path, 4, 4, 0, out, err), -1);
	/* Större än 4 MB. */
	CHECK_EQ(truncate(path, PK_ICON_FILE_MAX + 1), 0);
	CHECK_EQ(load(path, 4, 4, 0, out, err), -1);
	fclose(err);
	CHECK_EQ(out[0], 0xabcdef);
	CHECK_EQ(count_lines(errbuf), 5);
	CHECK(strstr(errbuf, "pekskal: ikon /finns/inte.png: No such file or directory, rutan får en bokstav"));
	CHECK(strstr(errbuf, "inte en läsbar PNG"));
	CHECK(strstr(errbuf, "trasig PNG"));
	CHECK(strstr(errbuf, "större än 4096 px"));
	CHECK(strstr(errbuf, "större än 4 MB"));
	free(errbuf);
	unlink(path);
}

/* size x size RGBA: en skiva i färgen c med mjuk kant på genomskinlig bakgrund, en ljus fläck uppe till vänster. */
static int write_disk_png(const char *path, int size, uint32_t c)
{
	unsigned char *px = malloc((size_t)size * size * 4);
	float r = size * 0.45f, mid = size / 2.0f;
	for (int y = 0; y < size; y++)
		for (int x = 0; x < size; x++) {
			unsigned char *p = px + ((size_t)y * size + x) * 4;
			float dx = x + 0.5f - mid, dy = y + 0.5f - mid, d = sqrtf(dx * dx + dy * dy);
			float a = r - d + 0.5f, hl = 1 - hypotf(dx + r / 3, dy + r / 3) / r;
			a = a < 0 ? 0 : a > 1 ? 1 : a;
			hl = hl < 0 ? 0 : hl * hl;
			for (int k = 0; k < 3; k++)
				p[k] = (unsigned char)(ch(c, 16 - 8 * k) + (255 - ch(c, 16 - 8 * k)) * hl);
			p[3] = (unsigned char)(a * 255 + 0.5f);
		}
	int ret = write_rgba_png(path, size, size, px);
	free(px);
	return ret;
}

static uint32_t bg_px(struct rig *r, int x, int y)
{
	return *pk_fb_at(pk_surface_fb(&r->c, PK_SURF_BG), x, y);
}

static void test_home_icons(void)
{
	struct rig r;
	if (rig_open(&r, 94, 151))
		return;
	struct pk_home *h = &r.ui.home;
	CHECK(h->ntiles >= 14);
	char path[4][256];
	const uint32_t colors[4] = { 0xd04030, 0x3080d0, 0x40a050, 0x202020 };
	for (int i = 0; i < 4; i++) {
		snprintf(path[i], sizeof(path[i]), "%s/pk-hem-%d-%d.png", tmpdir(), (int)getpid(), i);
		CHECK_EQ(write_disk_png(path[i], i == 2 ? 48 : 256, colors[i]), 0);
	}
	const char *names[] = { "Musik", "Webb", "Karta", "Terminal", "Saknas", "Text" };
	for (int i = 0; i < 6; i++)
		pk_home_set_tile(h, i, names[i], i == 5 ? PK_HOME_TILE_COLOR : 0xe0e0e0);
	char *errbuf = NULL;
	size_t errlen = 0;
	FILE *err = open_memstream(&errbuf, &errlen);
	for (int i = 0; i < 4; i++)
		CHECK_EQ(pk_home_set_tile_icon(h, i, path[i], err), 0);
	/* Saknad ikon: en rad, bokstaven kvar. Tom ruta tar ingen ikon. */
	CHECK_EQ(pk_home_set_tile_icon(h, 4, "/finns/inte/ikon.png", err), -1);
	CHECK_EQ(pk_home_set_tile_icon(h, h->ntiles - 1, path[0], err), -1);
	fclose(err);
	CHECK_EQ(count_lines(errbuf), 1);
	CHECK(strstr(errbuf, "ikon /finns/inte/ikon.png:"));
	free(errbuf);
	CHECK(h->tile[0].icon && !h->tile[4].icon && !h->tile[h->ntiles - 1].icon);

	/* Mitten av skivan är ikonens färg (opak, utanför fläcken), hörnet rundat mot hemmets bakgrund,
	 * rutans kant utanför skivan är rutans färg. Rutan utan ikon har kvar sin färg. */
	struct pk_rect t0 = h->tile[0].r, t4 = h->tile[4].r;
	CHECK(near(bg_px(&r, t0.x + t0.w * 3 / 4, t0.y + t0.h * 3 / 4), colors[0], 2));
	CHECK_EQ(bg_px(&r, t0.x, t0.y), 0x203048);
	CHECK_EQ(bg_px(&r, t0.x + t0.w / 2, t0.y), 0xe0e0e0);
	CHECK_EQ(bg_px(&r, t4.x + 2, t4.y + t4.h / 2), 0xe0e0e0);
	/* Den lilla ikonen (48 px) växer till rutan. */
	struct pk_rect t2 = h->tile[2].r;
	CHECK(near(bg_px(&r, t2.x + t2.w * 3 / 4, t2.y + t2.h * 3 / 4), colors[2], 4));

	/* Kör-markeringen syns över ikonen: mörk ruta med ljus kant. Stängs: grå med ×. */
	pk_home_set_tile_state(h, 3, true, false);
	int mw = pk_mm_to_px_x(&r.m, 3.0), pad = mw / 2;
	struct pk_rect t3 = h->tile[3].r;
	CHECK_EQ(bg_px(&r, t3.x + t3.w - pad - mw / 2, t3.y + pad + mw / 2), 0x202020);
	CHECK_EQ(bg_px(&r, t3.x + t3.w - pad - mw / 2, t3.y + pad - 1), 0xf4f4f0);
	pk_home_set_tile_state(h, 1, false, true);
	CHECK_EQ(bg_px(&r, h->tile[1].r.x + 2, h->tile[1].r.y + h->tile[1].r.h / 2), 0x909090);
	pk_home_set_tile_state(h, 1, false, false);
	frame(&r);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-icons.ppm"), 0);

	/* Minnet: bara den skalade bilden blir kvar, inte originalet (256 x 256 x 4 = 256 kB). */
	long before = rss_kb();
	int n = 0;
	for (int i = 6; i < h->ntiles && n < 8; i++, n++) {
		pk_home_set_tile(h, i, "X", 0x808080);
		CHECK_EQ(pk_home_set_tile_icon(h, i, path[0], stderr), 0);
	}
	long per = (rss_kb() - before) / (n ? n : 1);
	long tile_kb = ((long)h->tile_w * h->tile_h + (long)h->big_w * h->big_h) * 4 / 1024;
	printf("ikoner: %d px och %d px (kör), %ld kB per ikon, RSS +%ld kB per ikon\n", h->tile_w, h->big_w, tile_kb,
	       per);
	CHECK(per <= tile_kb + 16);

	/* En ny app på rutan tar bort ikonen. */
	pk_home_set_tile(h, 0, "Ny", 0x123456);
	CHECK(!h->tile[0].icon && !h->tile[0].icon_big);
	t0 = h->tile[0].r;
	CHECK_EQ(bg_px(&r, t0.x, t0.y), 0x123456);
	for (int i = 0; i < 4; i++)
		unlink(path[i]);
	rig_close(&r);
}

static int last_app = -1;
static void on_app_last(void *data, int app)
{
	(void)data;
	last_app = app;
}

static int head_index(const struct pk_home *h, const char *text)
{
	for (int i = 0; i < h->nheads; i++)
		if (!strcmp(h->head[i].text, text))
			return i;
	return -1;
}

/* Rutorna i sektionen under rubriken text, i ordning (rubrikens y till nästa rubrik). */
static int section_tiles(const struct pk_home *h, const char *text, int *out)
{
	int i = head_index(h, text), n = 0;
	if (i < 0)
		return 0;
	int top = h->head[i].r.y, bottom = i + 1 < h->nheads ? h->head[i + 1].r.y : h->content_h;
	for (int k = 0; k < h->nitems; k++)
		if (h->item[k].r.y > top && h->item[k].r.y < bottom)
			out[n++] = h->item[k].tile;
	return n;
}

static void finger(struct rig *r, enum pk_touch_type type, int x, int y)
{
	struct pk_touch_event ev = { type, 3, x, y, pk_now_us() };
	pk_ui_touch(&r->ui, &ev);
}

/* Vyns pixlar i ytan. */
static uint32_t *copy_view(struct rig *r)
{
	struct pk_home *h = &r->ui.home;
	struct pk_fb *fb = pk_surface_fb(&r->c, PK_SURF_BG);
	size_t n = (size_t)h->view.h * fb->stride;
	uint32_t *px = malloc(n * sizeof(*px));
	if (px)
		memcpy(px, pk_fb_at(fb, 0, h->view.y), n * sizeof(*px));
	return px;
}

static bool same_view(struct rig *r, const uint32_t *px)
{
	struct pk_home *h = &r->ui.home;
	struct pk_fb *fb = pk_surface_fb(&r->c, PK_SURF_BG);
	return px && !memcmp(px, pk_fb_at(fb, 0, h->view.y), (size_t)h->view.h * fb->stride * sizeof(*px));
}

static void test_dashboard(void)
{
	struct rig r;
	if (rig_open(&r, 94, 151))
		return;
	struct pk_home *h = &r.ui.home;
	pk_home_set_on_app(h, on_app_last, NULL);
	/* Hemmet utan tangentbord: vyn ned till skärmens kant. */
	pk_surface_set_visible(&r.c, PK_SURF_KBD, false);
	pk_home_set_bottom(h, r.m.h_px);
	CHECK_EQ(h->view.y + h->view.h, r.m.h_px);
	int list[PK_HOME_ITEMS_MAX];

	/* Kategorierna i den ordning de först förekommer, Övrigt sist; versal först; ingen app kör
	 * och ingen är senast använd: bara kategorirubrikerna. */
	const char *cats[] = { NULL, "spel", "verktyg", "Spel", "övrigt", "spel" };
	for (int i = 0; i < 6; i++) {
		char name[16];
		snprintf(name, sizeof(name), "App%d", i);
		pk_home_set_tile(h, i, name, 0x40a050 + i);
		pk_home_set_tile_cat(h, i, cats[i]);
	}
	CHECK_EQ(h->nheads, 3);
	CHECK(!strcmp(h->head[0].text, "Spel") && !strcmp(h->head[1].text, "Verktyg") &&
	      !strcmp(h->head[2].text, PK_HOME_OTHER));
	CHECK_EQ(section_tiles(h, "Spel", list), 3);
	CHECK(list[0] == 1 && list[1] == 3 && list[2] == 5);
	CHECK_EQ(section_tiles(h, PK_HOME_OTHER, list), 2);
	CHECK(list[0] == 0 && list[1] == 4);
	CHECK_EQ(head_index(h, PK_HOME_RUNNING), -1);
	CHECK_EQ(head_index(h, PK_HOME_RECENT), -1);
	CHECK_EQ(pk_home_scroll_max(h), 0);

	/* En app kör: 'Spelas just nu' överst med en stor ruta, och den står kvar i sin kategori. */
	pk_home_set_tile_state(h, 3, true, false);
	CHECK_EQ(head_index(h, PK_HOME_RUNNING), 0);
	CHECK(h->item[0].big && h->item[0].tile == 3 && !h->item[0].cat);
	CHECK_EQ(h->item[0].r.w, pk_mm_to_px_x(&r.m, PK_HOME_BIG_MM));
	CHECK_EQ(section_tiles(h, "Spel", list), 3);
	/* Senast använda: de som inte kör och finns, i ordning; en tom ruta (9) visas inte. */
	const int recent[] = { 2, 3, 9, 0 };
	pk_home_set_recent(h, recent, 4);
	CHECK_EQ(head_index(h, PK_HOME_RECENT), 1);
	CHECK_EQ(section_tiles(h, PK_HOME_RECENT, list), 2);
	CHECK(list[0] == 2 && list[1] == 0);
	/* Rubrikerna i ordning uppifrån. */
	for (int i = 1; i < h->nheads; i++)
		CHECK(h->head[i].r.y > h->head[i - 1].r.y);
	/* Högst en rad senast använda. */
	const int many[] = { 0, 1, 2, 4, 5 };
	pk_home_set_recent(h, many, 5);
	int cols = (int)((94 - 2 * PK_HOME_MARGIN_MM + PK_HOME_GAP_MM) / (PK_HOME_TILE_MM + PK_HOME_GAP_MM));
	CHECK_EQ(section_tiles(h, PK_HOME_RECENT, list), cols < PK_HOME_RECENT_MAX ? cols : PK_HOME_RECENT_MAX);
	CHECK_EQ(list[0], 0);
	/* Slutar den köra försvinner sektionen. */
	pk_home_set_tile_state(h, 3, false, false);
	CHECK_EQ(head_index(h, PK_HOME_RUNNING), -1);
	pk_home_set_tile_state(h, 3, true, false);

	/* Fler appar än vyn rymmer: rullar. */
	for (int i = 6; i < 26; i++) {
		char name[16];
		snprintf(name, sizeof(name), "Fler%d", i);
		pk_home_set_tile(h, i, name, 0x3080d0);
		pk_home_set_tile_cat(h, i, i % 2 ? "verktyg" : "spel");
	}
	int max = pk_home_scroll_max(h);
	CHECK(max > 0);
	CHECK_EQ(h->scroll, 0);
	frame(&r);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-dashboard.ppm"), 0);

	/* Ett tryck utan rörelse: rutan markeras på DOWN (något ritas, tidsloggen får sin bild), appen
	 * på UP. */
	int vis = -1;
	for (int i = 6; i < 26 && vis < 0; i++)
		if (pk_rect_contains(h->view, pk_rect_union(h->tile[i].r, h->tile[i].label)))
			vis = i;
	CHECK(vis >= 0);
	if (vis < 0) {
		rig_close(&r);
		return;
	}
	struct pk_rect t = h->tile[vis].r;
	unsigned seq = r.c.seq;
	last_app = -1;
	finger(&r, PK_TOUCH_DOWN, t.x + t.w / 2, t.y + t.h / 2);
	CHECK(r.c.seq != seq);
	CHECK_EQ(last_app, -1);
	CHECK_EQ(bg_px(&r, t.x + 1, t.y + 1), 0x80b0e0);
	finger(&r, PK_TOUCH_MOTION, t.x + t.w / 2 + 3, t.y + t.h / 2 + pk_mm_to_px_y(&r.m, 2)); /* darrar */
	finger(&r, PK_TOUCH_UP, t.x + t.w / 2 + 3, t.y + t.h / 2 + pk_mm_to_px_y(&r.m, 2));
	CHECK_EQ(last_app, vis);
	CHECK_EQ(h->scroll, 0);
	CHECK_EQ(bg_px(&r, t.x + 1, t.y + 1), 0x3080d0);

	/* Ett drag över 3 mm rullar med fingret, och är inget tryck. Skadan är bara vyn. */
	frame(&r);
	frame(&r);
	last_app = -1;
	int y0 = h->view.y + h->view.h - 40, x0 = t.x + t.w / 2;
	finger(&r, PK_TOUCH_DOWN, x0, y0);
	finger(&r, PK_TOUCH_MOTION, x0, y0 - 10);
	CHECK_EQ(h->scroll, 0);
	finger(&r, PK_TOUCH_MOTION, x0, y0 - 300);
	CHECK_EQ(h->scroll, 300);
	CHECK(r.c.cur.n >= 1);
	for (int i = 0; i < r.c.cur.n; i++) {
		CHECK(pk_rect_contains(h->view, r.c.cur.r[i]));
		CHECK(!overlaps(r.c.cur.r[i], h->line));
	}
	finger(&r, PK_TOUCH_MOTION, x0, y0 - 250);
	CHECK_EQ(h->scroll, 250);
	finger(&r, PK_TOUCH_UP, x0, y0 - 250);
	CHECK_EQ(last_app, -1);
	/* Rutorna har flyttat med; ett tryck träffar rätt ruta efter rullningen. */
	struct pk_rect t2 = h->tile[vis].r;
	CHECK_EQ(t2.y, t.y - 250);
	CHECK_EQ(t2.x, t.x);
	int target = -1;
	for (int i = 6; i < 26 && target < 0; i++)
		if (pk_rect_contains(h->view, h->tile[i].r) && h->tile[i].r.y > h->view.y + h->view.h / 2)
			target = i;
	CHECK(target >= 0);
	if (target >= 0) {
		struct pk_rect tt = h->tile[target].r;
		finger(&r, PK_TOUCH_DOWN, tt.x + 2, tt.y + 2);
		finger(&r, PK_TOUCH_UP, tt.x + 2, tt.y + 2);
		CHECK_EQ(last_app, target);
		/* Namnet under rutan träffar också. */
		last_app = -1;
		struct pk_rect tl = h->tile[target].label;
		finger(&r, PK_TOUCH_DOWN, tt.x + 2, tl.y + tl.h / 2);
		finger(&r, PK_TOUCH_UP, tt.x + 2, tl.y + tl.h / 2);
		CHECK_EQ(last_app, target);
	}
	/* Mellan rutorna (marginalen till vänster): inget. */
	last_app = -1;
	finger(&r, PK_TOUCH_DOWN, 2, h->view.y + h->view.h / 2);
	finger(&r, PK_TOUCH_UP, 2, h->view.y + h->view.h / 2);
	CHECK_EQ(last_app, -1);
	/* Rullning stannar vid kanterna. */
	pk_home_scroll_to(h, -50);
	CHECK_EQ(h->scroll, 0);
	pk_home_scroll_to(h, max + 50);
	CHECK_EQ(h->scroll, max);

	/* Små steg (flytta pixlarna, rita remsan) ger samma bild som att rita allt. */
	pk_home_scroll_to(h, 0);
	pk_home_scroll_to(h, 333); /* hopp längre än vyn när max räcker, annars en remsa */
	uint32_t *ref = copy_view(&r);
	pk_home_scroll_to(h, max);
	pk_home_scroll_to(h, 0);
	for (int y = 0; y < 333; y += 17)
		pk_home_scroll_to(h, y);
	pk_home_scroll_to(h, 333);
	CHECK(same_view(&r, ref));
	for (int y = 333 + 120; y > 333; y -= 7)
		pk_home_scroll_to(h, y);
	pk_home_scroll_to(h, 333);
	CHECK(same_view(&r, ref));
	free(ref);

	/* Tiden: ett steg i rullningen och en hel omritning av vyn (plattan är långsammare). */
	frame(&r);
	uint64_t a = pk_now_us();
	int steps = 0;
	for (int y = 0; y <= max; y += 8, steps++)
		pk_home_scroll_to(h, y);
	uint64_t b = pk_now_us();
	pk_home_set_bottom(h, r.m.h_px - 1);
	pk_home_set_bottom(h, r.m.h_px);
	uint64_t c = pk_now_us();
	printf("hem: rullning %.0f µs per steg (8 px), hel vy %.0f µs\n", (double)(b - a) / steps,
	       (double)(c - b) / 2);

	/* Med tangentbordet igen: vyn slutar vid det och rutor där bakom går inte att trycka på. */
	pk_surface_set_visible(&r.c, PK_SURF_KBD, true);
	pk_home_set_bottom(h, r.ui.kbd.rect.y);
	CHECK_EQ(h->view.y + h->view.h, r.ui.kbd.rect.y);
	CHECK(pk_home_scroll_max(h) > max);
	rig_close(&r);
}

static void test_applist(void)
{
	struct pk_applist l = { .n = 0 };
	char *errbuf = NULL;
	size_t errlen = 0;
	FILE *err = open_memstream(&errbuf, &errlen);
	const char *text = "# kommentar\n"
			   "\n"
			   "Terminal|foot\n"
			   "  Webb | epiphany --new-window |#3366cc \r\n"
			   "utan streck\n"
			   "|tomt namn\n"
			   "Tom|  \n"
			   "Färg|x|blå\n"
			   "Färg2|x|#12345\n"
			   "Kort|a|b|#123456\n"
			   "Sist|sist\n"
			   "Spel|spel|landscape\n"
			   "Spel2|spel2| #00ff00 | landscape\n"
			   "Spel3|spel3|liggande\n"
			   "Film|film|ljud\n"
			   "Spel4|spel4| ljud |#0000ff|landscape\n"
			   "Spel5|spel5|Ljud\n"
			   "Ikon|ikon| icon=/usr/share/x.png |#102030\n"
			   "Ikon2|ikon2|landscape|icon=foot\n"
			   "Ikon3|ikon3|icon=\n"
			   "Ikon4|ikon4|icon\n"
			   "Alla|alla|icon=alla|ljud|#010203|landscape\n"
			   "Mus|mus| mus |landscape\n"
			   "Mus2|mus2|Mus\n"

			   "Kat|kat| kat=spel |#123456|landscape\n"
			   "Kat2|kat2|icon=x|kat= Verktyg för text |ljud\n"
			   "Kat3|kat3|kat=\n"
			   "Kat4|kat4|Kat=spel\n"
			   "Kat5|kat5|kat=0123456789012345678901234567890123\n"
			   "Telefon|linphone| bakgrund |mus| vaken| väck ";
	CHECK_EQ(pk_applist_parse(&l, text, "test.conf", err), 14);
	fclose(err);
	CHECK_EQ(l.n, 14);
	CHECK(l.a[13].background && l.a[13].mouse && l.a[13].wake && !strcmp(l.a[13].cmd, "linphone"));
	CHECK(l.a[13].awake);
	for (int i = 0; i < 13; i++)
		CHECK(!l.a[i].background && !l.a[i].awake && !l.a[i].wake);
	/* kat= i valfri ordning bland de andra fälten, trimmad; utan kat= tom (Övrigt). */
	CHECK(!strcmp(l.a[11].cat, "spel") && l.a[11].landscape && l.a[11].color == 0x123456);
	CHECK(!strcmp(l.a[12].cat, "Verktyg för text") && l.a[12].audio && !strcmp(l.a[12].icon, "x"));
	for (int i = 0; i < 11; i++)
		CHECK(!l.a[i].cat[0]);
	CHECK(l.a[10].mouse == PK_MOUSE_HOVER && !l.a[10].mouse_arg && l.a[10].landscape && !l.a[10].audio &&
	      !strcmp(l.a[10].cmd, "mus"));
	for (int i = 0; i < 10; i++)
		CHECK(!l.a[i].mouse);
	CHECK(l.a[5].audio && !l.a[5].landscape && !l.a[5].has_color && !strcmp(l.a[5].cmd, "film"));
	CHECK(l.a[6].audio && l.a[6].landscape && l.a[6].has_color && l.a[6].color == 0x0000ff);
	CHECK(!l.a[0].audio && !l.a[3].audio && !l.a[4].audio);
	CHECK(!strcmp(l.a[7].icon, "/usr/share/x.png") && l.a[7].has_color && l.a[7].color == 0x102030);
	CHECK(!strcmp(l.a[8].icon, "foot") && l.a[8].landscape && !l.a[8].has_color && !l.a[8].audio);
	CHECK(!l.a[0].icon[0] && !l.a[5].icon[0]);
	CHECK(!strcmp(l.a[9].icon, "alla") && l.a[9].audio && l.a[9].landscape && l.a[9].color == 0x010203);
	CHECK(l.a[3].landscape && !l.a[3].has_color && !strcmp(l.a[3].cmd, "spel"));
	CHECK(l.a[4].landscape && l.a[4].has_color && l.a[4].color == 0x00ff00);
	CHECK(!l.a[0].landscape && !l.a[1].landscape);
	CHECK(!strcmp(l.a[0].name, "Terminal") && !strcmp(l.a[0].cmd, "foot") && !l.a[0].has_color);
	CHECK(!strcmp(l.a[1].name, "Webb") && !strcmp(l.a[1].cmd, "epiphany --new-window"));
	CHECK(l.a[1].has_color);
	CHECK_EQ(l.a[1].color, 0x3366cc);
	CHECK(!strcmp(l.a[2].name, "Sist") && !strcmp(l.a[2].cmd, "sist"));
	int lines = 0;
	for (size_t i = 0; i < errlen; i++)
		lines += errbuf[i] == '\n';
	CHECK_EQ(lines, 14);
	CHECK(strstr(errbuf, "test.conf:27: tom kategori"));
	CHECK(strstr(errbuf, "test.conf:28: fälten"));
	CHECK(strstr(errbuf, "test.conf:29: för lång kategori"));
	CHECK(strstr(errbuf, "test.conf:5: saknar '|'"));
	CHECK(strstr(errbuf, "test.conf:6: tomt namn"));
	CHECK(strstr(errbuf, "test.conf:7: tomt kommando"));
	CHECK(strstr(errbuf, "test.conf:8: fälten efter kommandot ska vara #rrggbb, landscape, stående, ljud, mus, mus=…, bakgrund, vaken, väck, utantgb, autostart, länk, tyst, icon=…, kat=…, skala=… eller push=…"));
	CHECK(strstr(errbuf, "test.conf:9: fälten"));
	CHECK(strstr(errbuf, "test.conf:10: fälten"));
	CHECK(strstr(errbuf, "test.conf:14: fälten"));
	CHECK(strstr(errbuf, "test.conf:17: fälten")); /* 'Ljud': bara gemener, som landscape */
	CHECK(strstr(errbuf, "test.conf:24: fälten")); /* 'Mus' likaså */
	CHECK(strstr(errbuf, "test.conf:20: tom ikon"));
	CHECK(strstr(errbuf, "test.conf:21: fälten"));
	free(errbuf);

	/* stående: alltid stående; inte ihop med landscape. */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Bok|bok| stående |#102030\nBåda|b|landscape|stående\nFel|f|Stående\n", "s.conf", err), 1);
	fclose(err);
	CHECK(l.a[0].portrait && !l.a[0].landscape && l.a[0].color == 0x102030);
	CHECK(strstr(errbuf, "s.conf:2: landscape och stående samtidigt"));
	CHECK(strstr(errbuf, "s.conf:3: fälten"));
	free(errbuf);

	/* mus=drag (det gamla musläget), mus=höjd och mus=N (mm ovanför fingret, 0-40). */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l,
				  "Drag|d|mus=drag\nHöjd|h|mus=höjd|landscape\nTolv|t| mus=12 \nNoll|n|mus=0\n"
				  "Fel|f|mus=sväva\nFel2|f|mus=41\nFel3|f|mus=-1\nFel4|f|mus=12x\nFel5|f|mus=\n",
				  "m.conf", err),
		 4);
	fclose(err);
	CHECK(l.a[0].mouse == PK_MOUSE_DRAG && !l.a[0].mouse_arg);
	CHECK(l.a[1].mouse == PK_MOUSE_HOVER && l.a[1].mouse_arg == PK_WL_LIFT_MM && l.a[1].landscape);
	CHECK(l.a[2].mouse == PK_MOUSE_HOVER && l.a[2].mouse_arg == 12);
	CHECK(l.a[3].mouse == PK_MOUSE_HOVER && !l.a[3].mouse_arg);
	for (int i = 5; i <= 9; i++) {
		char want[32];
		snprintf(want, sizeof(want), "m.conf:%d: mus= ska vara", i);
		CHECK(strstr(errbuf, want));
	}
	free(errbuf);

	/* mus=styr (styrplatta, faktorn 1) och mus=styr:F (0.1-5.0, en decimal, i tiondelar). */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l,
				  "Styr|s|mus=styr\nSnabb|s|mus=styr:1.5\nTvå|s|mus=styr:2\nLångsam|s|mus=styr:0.3\n"
				  "Fel|f|mus=styr:\nFel2|f|mus=styr:0\nFel3|f|mus=styr:5.1\nFel4|f|mus=styr:1.55\n"
				  "Fel5|f|mus=styr:.5\nFel6|f|mus=styr:1,5\nFel7|f|mus=styr:999999999999\n",
				  "p.conf", err),
		 4);
	fclose(err);
	CHECK(l.a[0].mouse == PK_MOUSE_PAD && !l.a[0].mouse_arg);
	CHECK(l.a[1].mouse == PK_MOUSE_PAD && l.a[1].mouse_arg == 15);
	CHECK(l.a[2].mouse == PK_MOUSE_PAD && l.a[2].mouse_arg == 20);
	CHECK(l.a[3].mouse == PK_MOUSE_PAD && l.a[3].mouse_arg == 3);
	for (int i = 5; i <= 11; i++) {
		char want[32];
		snprintf(want, sizeof(want), "p.conf:%d: mus=styr: ska", i);
		CHECK(strstr(errbuf, want));
	}
	free(errbuf);

	/* utantgb: en stående app startar utan tangentbord; bara gemener. */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Karta|campeur|utantgb\nTerm|foot\nFel|f|UtanTgb\n", "u.conf", err), 2);
	fclose(err);
	CHECK(l.a[0].no_kbd && !l.a[1].no_kbd);
	CHECK(strstr(errbuf, "u.conf:3: fälten"));
	free(errbuf);

	/* autostart: skalet startar appen dold; bara gemener. */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Telefon|pktelefon| autostart |vaken\nTerm|foot\nFel|f|Autostart\n", "a.conf", err), 2);
	fclose(err);
	CHECK(l.a[0].autostart && l.a[0].awake && !l.a[1].autostart);
	CHECK(strstr(errbuf, "a.conf:3: fälten"));
	free(errbuf);

	/* tyst: inga notiser överst; bara gemener. */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Chatt|neochat| tyst \nTerm|foot\nFel|f|Tyst\n", "t.conf", err), 2);
	fclose(err);
	CHECK(l.a[0].quiet && !l.a[1].quiet);
	CHECK(strstr(errbuf, "t.conf:3: fälten"));
	free(errbuf);

	/* skala=N: 1..4; utan = 0 (ingen). */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Retro|retroarch|landscape| skala=2 \nTerm|foot\nFel|f|skala=5\nFel2|f|skala=\n"
				  "Fel3|f|skala=22\nTre|t|skala=3\n", "k.conf", err), 3);
	fclose(err);
	CHECK(l.a[0].scale == 2 && l.a[0].landscape && l.a[1].scale == 0 && l.a[2].scale == 3);
	CHECK(strstr(errbuf, "k.conf:3: skala= ska vara 1, 2, 3 eller 4"));
	CHECK(strstr(errbuf, "k.conf:4: skala="));
	CHECK(strstr(errbuf, "k.conf:5: skala="));
	free(errbuf);

	/* länk: appen som öppnar länkar; bara gemener. */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Webb|pkwebb.sh %u| länk |#3366cc\nTerm|foot\nFel|f|Länk\n", "l.conf", err), 2);
	fclose(err);
	CHECK(l.a[0].link && !l.a[1].link && l.a[0].color == 0x3366cc);
	CHECK(strstr(errbuf, "l.conf:3: fälten"));
	free(errbuf);

	/* Kommandot med länken: %u byts (varje), annars sist; citerad för sh; utan länk bort. */
	char run[PK_APP_RUN_MAX];
	CHECK_EQ(pk_applist_cmd(run, sizeof(run), "pkwebb.sh %u", "https://a.se/?q=1&b=2"), 0);
	CHECK(!strcmp(run, "pkwebb.sh 'https://a.se/?q=1&b=2'"));
	CHECK_EQ(pk_applist_cmd(run, sizeof(run), "pkwebb.sh %u", NULL), 0);
	CHECK(!strcmp(run, "pkwebb.sh "));
	CHECK_EQ(pk_applist_cmd(run, sizeof(run), "epiphany --new-window", "https://x/$(id)'`;"), 0);
	CHECK(!strcmp(run, "epiphany --new-window 'https://x/$(id)'\\''`;'"));
	CHECK_EQ(pk_applist_cmd(run, sizeof(run), "w %u --och %u", "a"), 0);
	CHECK(!strcmp(run, "w 'a' --och 'a'"));
	CHECK_EQ(pk_applist_cmd(run, sizeof(run), "foot", NULL), 0);
	CHECK(!strcmp(run, "foot"));
	CHECK_EQ(pk_applist_cmd(run, 8, "pkwebb.sh", NULL), -1);
	CHECK_EQ(pk_applist_cmd(run, 12, "w", "https://a"), -1);
	char longurl[PK_APP_URL_MAX];
	memset(longurl, '\'', sizeof(longurl) - 1);
	longurl[sizeof(longurl) - 1] = 0;
	char maxcmd[PK_APP_CMD_MAX];
	memset(maxcmd, 'x', sizeof(maxcmd) - 1);
	maxcmd[sizeof(maxcmd) - 1] = 0;
	CHECK_EQ(pk_applist_cmd(run, sizeof(run), maxcmd, longurl), 0); /* värsta fallet ryms */
	CHECK(pk_applist_url_ok("https://a.se/x?y=1#z") && pk_applist_url_ok("mailto:a@b.se"));
	CHECK(!pk_applist_url_ok("") && !pk_applist_url_ok("-x") && !pk_applist_url_ok("a b"));
	CHECK(!pk_applist_url_ok("a\tb") && !pk_applist_url_ok("a\nb") && !pk_applist_url_ok("a\x7f"));
	CHECK(pk_applist_url_ok(longurl));
	char toolong[PK_APP_URL_MAX + 1];
	memset(toolong, 'a', sizeof(toolong) - 1);
	toolong[sizeof(toolong) - 1] = 0;
	CHECK(!pk_applist_url_ok(toolong));

	/* push=APPID: pkpush:s id, bara tecken som inte behöver citeras. */
	l.n = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, "Chatt|chatt| push=org.ex.Chatt_1 |ljud\nP2|p|push=\nP3|p|push=a b\n"
				      "P4|p|push=å\nP5|p\n", "push.conf", err), 2);
	fclose(err);
	CHECK(!strcmp(l.a[0].push, "org.ex.Chatt_1") && l.a[0].audio);
	CHECK(!l.a[1].push[0]);
	CHECK(strstr(errbuf, "push.conf:2: push= ska vara"));
	CHECK(strstr(errbuf, "push.conf:3: push= ska vara"));
	CHECK(strstr(errbuf, "push.conf:4: push= ska vara"));
	free(errbuf);
	char longpush[PK_APP_PUSH_MAX + 20];
	snprintf(longpush, sizeof(longpush), "A|a|push=%0*d", PK_APP_PUSH_MAX, 0);
	CHECK_EQ(pk_applist_parse(&l, longpush, "lång", NULL), 0);
	l.n = 0;
	CHECK_EQ(pk_applist_parse(&l, text, "test.conf", NULL), 14);

	/* Användarens fil efter systemets: samma namn ersätts på sin plats, nya sist. */
	CHECK_EQ(pk_applist_parse(&l, "Webb|firefox\nNy|ny|#ffffff\n", "user.conf", NULL), 2);
	CHECK_EQ(l.n, 15);
	CHECK(!strcmp(l.a[1].name, "Webb") && !strcmp(l.a[1].cmd, "firefox") && !l.a[1].has_color);
	CHECK(!strcmp(l.a[14].name, "Ny"));

	/* För långa fält, och en full lista. */
	char longline[400];
	memset(longline, 'x', sizeof(longline));
	longline[0] = 'A';
	longline[1] = '|';
	longline[sizeof(longline) - 1] = 0;
	l.n = 0;
	CHECK_EQ(pk_applist_parse(&l, longline, "lång", NULL), 0);
	char longicon[PK_APP_ICON_MAX + 20];
	snprintf(longicon, sizeof(longicon), "A|a|icon=%0*d", PK_APP_ICON_MAX, 0);
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_parse(&l, longicon, "lång", err), 0);
	fclose(err);
	CHECK(strstr(errbuf, "lång:1: för lång"));
	free(errbuf);
	for (int i = 0; i < PK_APPLIST_MAX + 3; i++) {
		char line[32];
		snprintf(line, sizeof(line), "App%d|cmd", i);
		pk_applist_parse(&l, line, "full", NULL);
	}
	CHECK_EQ(l.n, PK_APPLIST_MAX);

	/* Saknad fil; --app som en lista med en rad; standardlistan. */
	CHECK_EQ(pk_applist_load(&l, "/finns/inte/apps.conf", NULL), -1);
	CHECK_EQ(pk_applist_single(&l, "/usr/bin/foot -e htop", NULL), 0);
	CHECK_EQ(l.n, 1);
	CHECK(!strcmp(l.a[0].name, "foot") && !strcmp(l.a[0].cmd, "/usr/bin/foot -e htop"));
	/* För långt --app och för stor fil: avvisas med en rad, inte kapade. */
	char longcmd[PK_APP_CMD_MAX + 10];
	memset(longcmd, 'x', sizeof(longcmd) - 1);
	longcmd[sizeof(longcmd) - 1] = 0;
	errbuf = NULL;
	err = open_memstream(&errbuf, &errlen);
	CHECK_EQ(pk_applist_single(&l, longcmd, err), -1);
	CHECK_EQ(l.n, 0);
	char path[256];
	snprintf(path, sizeof(path), "%s/apps-stor.conf", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	FILE *big = fopen(path, "w");
	CHECK(big != NULL);
	if (big) {
		for (int i = 0; ftell(big) <= PK_APPLIST_FILE_MAX; i++)
			fprintf(big, "App%d|cmd\n", i);
		fclose(big);
		CHECK_EQ(pk_applist_load(&l, path, err), -1);
		CHECK_EQ(errno, EFBIG);
		CHECK_EQ(l.n, 0);
		unlink(path);
	}
	fclose(err);
	CHECK(strstr(errbuf, "--app: kommandot är längre än 255 byte"));
	CHECK(strstr(errbuf, "större än 65536 byte"));
	free(errbuf);
	pk_applist_default(&l);
	CHECK_EQ(l.n, 1);
	CHECK(!strcmp(l.a[0].name, "Terminal") && !strcmp(l.a[0].cmd, "foot"));
}

/* Bevakningen: skrivning, rename och borttagning av den bevakade filen märks, annat i katalogen
 * inte; omläsningen väntar PK_APPWATCH_DEBOUNCE_MS efter den senaste ändringen. */
static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

static void test_recent(void)
{
	struct pk_recent r = { .n = 0 };
	pk_recent_touch(&r, "A");
	pk_recent_touch(&r, "B");
	pk_recent_touch(&r, "C");
	CHECK(r.dirty);
	CHECK_EQ(r.n, 3);
	CHECK_EQ(pk_recent_rank(&r, "C"), 0);
	CHECK_EQ(pk_recent_rank(&r, "A"), 2);
	CHECK_EQ(pk_recent_rank(&r, "D"), -1);
	/* Visas en igen flyttas den först; de andra behåller sin ordning. */
	pk_recent_touch(&r, "A");
	CHECK(!strcmp(r.name[0], "A") && !strcmp(r.name[1], "C") && !strcmp(r.name[2], "B"));
	CHECK_EQ(r.n, 3);
	/* Full: den äldsta faller bort. */
	struct pk_recent full = { .n = 0 };
	for (int i = 0; i < PK_RECENT_MAX + 2; i++) {
		char name[16];
		snprintf(name, sizeof(name), "App%d", i);
		pk_recent_touch(&full, name);
	}
	CHECK_EQ(full.n, PK_RECENT_MAX);
	CHECK_EQ(pk_recent_rank(&full, "App1"), -1);
	CHECK_EQ(pk_recent_rank(&full, "App2"), PK_RECENT_MAX - 1);
	CHECK_EQ(pk_recent_rank(&full, "App17"), 0);

	/* Sparad och läst igen: samma ordning; katalogen skapas; ingen .ny kvar. */
	char dir[256], path[300], tmp[310];
	snprintf(dir, sizeof(dir), "%s/pk-senast-XXXXXX", tmpdir());
	if (!mkdtemp(dir)) {
		CHECK(!"mkdtemp");
		return;
	}
	snprintf(path, sizeof(path), "%s/lib/senast", dir);
	snprintf(tmp, sizeof(tmp), "%s.ny", path);
	CHECK_EQ(pk_recent_save(&r, path, stderr), 0);
	CHECK(!r.dirty);
	CHECK(access(tmp, F_OK) != 0);
	struct pk_recent back = { .n = 0 };
	CHECK_EQ(pk_recent_load(&back, path, stderr), 0);
	CHECK_EQ(back.n, 3);
	CHECK(!strcmp(back.name[0], "A") && !strcmp(back.name[1], "C") && !strcmp(back.name[2], "B"));
	CHECK(!back.dirty);
	/* En fil skriven för hand: tomma rader, dubbletter och för långa rader hoppas över. */
	char longname[PK_APP_NAME_MAX + 10], text[200];
	memset(longname, 'x', sizeof(longname) - 1);
	longname[sizeof(longname) - 1] = 0;
	snprintf(text, sizeof(text), "Spel\n\n%s\nSpel\nMusik", longname);
	write_file(path, text);
	CHECK_EQ(pk_recent_load(&back, path, stderr), 0);
	CHECK_EQ(back.n, 2);
	CHECK(!strcmp(back.name[0], "Spel") && !strcmp(back.name[1], "Musik"));
	/* Saknad fil: -1 utan rad; listan orörd. Går inte att skriva: -1 och en rad. */
	char *errbuf = NULL;
	size_t errlen = 0;
	FILE *err = open_memstream(&errbuf, &errlen);
	snprintf(tmp, sizeof(tmp), "%s/finns-inte", dir);
	CHECK_EQ(pk_recent_load(&back, tmp, err), -1);
	CHECK_EQ(back.n, 2);
	snprintf(tmp, sizeof(tmp), "%s/finns/inte/senast", dir);
	back.dirty = true;
	CHECK_EQ(pk_recent_save(&back, tmp, err), -1);
	CHECK(back.dirty);
	fclose(err);
	CHECK_EQ(count_lines(errbuf), 1);
	free(errbuf);
	unlink(path);
	snprintf(tmp, sizeof(tmp), "%s/lib", dir);
	rmdir(tmp);
	rmdir(dir);
}

static void test_appwatch(void)
{
	char dir[256], conf[300], other[300], tmp[300], missing[300];
	snprintf(dir, sizeof(dir), "%s/pk-appwatch-XXXXXX", tmpdir());
	if (!mkdtemp(dir)) {
		CHECK(!"mkdtemp");
		return;
	}
	snprintf(conf, sizeof(conf), "%s/apps.conf", dir);
	snprintf(other, sizeof(other), "%s/annat.conf", dir);
	snprintf(tmp, sizeof(tmp), "%s/apps.conf.ny", dir);
	snprintf(missing, sizeof(missing), "%s/finns-inte/apps.conf", dir);
	const uint64_t D = PK_APPWATCH_DEBOUNCE_MS * 1000ULL, t = 5000000;
	struct pk_appwatch w;
	CHECK(pk_appwatch_init(&w, NULL) >= 0);
	CHECK_EQ(pk_appwatch_add(&w, conf), 0);
	CHECK_EQ(pk_appwatch_add(&w, missing), -1);
	CHECK_EQ(pk_appwatch_add(&w, "relativ"), -1);
	CHECK_EQ(pk_appwatch_read(&w, t), 0);
	CHECK_EQ(pk_appwatch_deadline(&w), 0);
	CHECK(!pk_appwatch_due(&w, t + 10 * D));

	/* En annan fil i katalogen: inget. */
	write_file(other, "x");
	CHECK_EQ(pk_appwatch_read(&w, t), 0);
	CHECK_EQ(pk_appwatch_deadline(&w), 0);

	/* Skriven: omläsning 300 ms efter. En ny skrivning innan dess flyttar fram tiden. */
	write_file(conf, "A|a\n");
	CHECK_EQ(pk_appwatch_read(&w, t), 1);
	CHECK_EQ(pk_appwatch_deadline(&w), t + D);
	write_file(conf, "A|a\nB|b\n");
	CHECK_EQ(pk_appwatch_read(&w, t + D / 2), 1);
	CHECK_EQ(pk_appwatch_deadline(&w), t + D / 2 + D);
	CHECK(!pk_appwatch_due(&w, t + D));
	CHECK(pk_appwatch_due(&w, t + D / 2 + D));
	CHECK(!pk_appwatch_due(&w, t + 3 * D)); /* en gång */
	CHECK_EQ(pk_appwatch_deadline(&w), 0);

	/* Utbytt med rename (som editorer och install gör), och borttagen. */
	write_file(tmp, "C|c\n");
	CHECK_EQ(pk_appwatch_read(&w, t), 0); /* apps.conf.ny är inte apps.conf */
	CHECK_EQ(rename(tmp, conf), 0);
	CHECK_EQ(pk_appwatch_read(&w, t), 1);
	CHECK(pk_appwatch_due(&w, t + D));
	CHECK_EQ(unlink(conf), 0);
	CHECK_EQ(pk_appwatch_read(&w, t), 1);
	CHECK(pk_appwatch_due(&w, t + D));

	/* Ändrad men aldrig stängd: väntar på IN_CLOSE_WRITE. */
	FILE *f = fopen(conf, "w");
	CHECK_EQ(pk_appwatch_read(&w, t), 0);
	if (f) {
		fputs("D|d\n", f);
		fflush(f);
		CHECK_EQ(pk_appwatch_read(&w, t), 0);
		fclose(f);
	}
	CHECK_EQ(pk_appwatch_read(&w, t), 1);
	pk_appwatch_finish(&w);
	CHECK_EQ(w.fd, -1);
	unlink(conf);
	unlink(other);
	rmdir(dir);
}

/* Raden över en app: överst på skärmen, gömd efter 4 s (falsk klocka), Esc och Meny räknar om
 * tiden. Liggande skärm (läge 1): remsan längs panelens högra långsida, bredare knappar. */
static void test_bar(void)
{
	struct rig r;
	if (rig_open(&r, 94, 151))
		return;
	struct pk_bar b;
	CHECK_EQ(pk_bar_init(&b, &r.c, r.ui.font, &r.m), 0);
	const struct pk_surface *s = &r.c.surf[PK_SURF_BAR];
	CHECK(!s->visible);
	CHECK(s->rect.x == 0 && s->rect.y == 0 && s->rect.w == 800 && s->fb.w == 800);
	CHECK(s->rect.h >= 90 && s->rect.h <= 110); /* 12 mm */
	CHECK(!pk_bar_visible(&b));
	CHECK_EQ(pk_bar_deadline(&b), 0);

	/* Stående: en rak remsa överst, hela bredden. */
	uint64_t t2 = 1000000000;
	CHECK_EQ(pk_bar_show(&b, "ScummVM", t2), 0);
	CHECK(s->visible && pk_bar_visible(&b));
	CHECK(b.close.x + b.close.w <= 800 && b.close.x + b.close.w > 790); /* × i högra hörnet */
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "bar-port.ppm"), 0);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 400, 2) & 0xffffff, 0xf4f4f0);
	int port_home_w = b.home.w;
#define BAR_PT(rr) ((rr).x + (rr).w / 2), ((rr).y + (rr).h / 2)
	struct pk_touch_event ph = { PK_TOUCH_DOWN, 0, BAR_PT(b.home), t2 }, pe = { PK_TOUCH_DOWN, 1, BAR_PT(b.esc), t2 },
			      pm = { PK_TOUCH_DOWN, 2, BAR_PT(b.menu), t2 }, px = { PK_TOUCH_DOWN, 3, BAR_PT(b.close), t2 };
	enum pk_bar_action act;
	CHECK(pk_bar_touch(&b, &ph, &act));
	CHECK_EQ(act, PK_BAR_HOME);
	CHECK(pk_bar_touch(&b, &pe, &act));
	CHECK_EQ(act, PK_BAR_ESC);
	CHECK(pk_bar_touch(&b, &pm, &act));
	CHECK_EQ(act, PK_BAR_MENU);
	CHECK(pk_bar_touch(&b, &px, &act));
	CHECK_EQ(act, PK_BAR_CLOSE);
	struct pk_touch_event below = { PK_TOUCH_DOWN, 4, 400, s->rect.h + 5, t2 };
	CHECK(!pk_bar_touch(&b, &below, &act));
	for (int k = 0; k < 4; k++) {
		struct pk_touch_event up = { PK_TOUCH_UP, k, 0, 0, t2 };
		pk_bar_touch(&b, &up, &act);
	}
	pk_bar_hide(&b);

	/* Skärmen vriden (läge 1): raden överst på den liggande skärmen, med bredare knappar, och
	 * på panelen en remsa längs högra kanten. */
	CHECK_EQ(pk_ui_rotate(&r.ui, 1), 0);
	CHECK_EQ(pk_bar_set_metrics(&b, &r.ui.home.m), 0);
	CHECK(!s->visible);
	CHECK(s->rect.x == 0 && s->rect.y == 0 && s->rect.w == 1280 && s->fb.w == 1280);
	CHECK(b.home.w > port_home_w);
	uint64_t t0 = t2 + 10000000;
	CHECK_EQ(pk_bar_show(&b, "ScummVM", t0), 0);
	CHECK(pk_bar_visible(&b) && s->visible);
	CHECK_EQ(pk_bar_deadline(&b), t0 + PK_BAR_SHOW_US);
	frame(&r);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "bar.ppm"), 0);
	int ex, ey;
	pk_comp_to_phys(&r.c, b.esc.x + 3, b.esc.y + b.esc.h / 2, &ex, &ey);
	CHECK(ex > 700 && ey == b.esc.x + 3);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), ex, ey) & 0xffffff, 0xd0d0c8);
	/* Radens bakgrund i remsan, över hemmet. */
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 800 - 2, 300) & 0xffffff, 0xf4f4f0);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 400, 300) & 0xffffff, 0x203048);
	pk_bar_tick(&b, t0 + PK_BAR_SHOW_US - 1);
	CHECK(pk_bar_visible(&b));

	/* Esc räknar om tiden; MOTION och UP för det fingret är radens. */
	uint64_t t1 = t0 + 3000000;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, BAR_PT(b.esc), t1 };
	CHECK(pk_bar_touch(&b, &ev, &act));
	CHECK_EQ(act, PK_BAR_ESC);
	CHECK_EQ(pk_bar_deadline(&b), t1 + PK_BAR_SHOW_US);
	ev.type = PK_TOUCH_MOTION;
	ev.y += 300;
	CHECK(pk_bar_touch(&b, &ev, &act));
	CHECK_EQ(act, PK_BAR_NONE);
	ev.type = PK_TOUCH_UP;
	CHECK(pk_bar_touch(&b, &ev, &act));
	ev.type = PK_TOUCH_MOTION;
	CHECK(!pk_bar_touch(&b, &ev, &act));
	struct pk_touch_event menu = { PK_TOUCH_DOWN, 1, BAR_PT(b.menu), t1 + 1 }, h = { PK_TOUCH_DOWN, 2, BAR_PT(b.home), t1 + 2 },
			      x = { PK_TOUCH_DOWN, 3, BAR_PT(b.close), t1 + 3 }, name = { PK_TOUCH_DOWN, 4, BAR_PT(b.name), t1 + 4 };
	CHECK(pk_bar_touch(&b, &menu, &act));
	CHECK_EQ(act, PK_BAR_MENU);
	CHECK_EQ(pk_bar_deadline(&b), t1 + 1 + PK_BAR_SHOW_US);
	CHECK(pk_bar_touch(&b, &h, &act));
	CHECK_EQ(act, PK_BAR_HOME);
	CHECK(pk_bar_touch(&b, &x, &act));
	CHECK_EQ(act, PK_BAR_CLOSE);
	CHECK(x.x > 1200); /* × längst bort på den långa raden */
	CHECK(pk_bar_touch(&b, &name, &act)); /* namnet: radens, men ingenting */
	CHECK_EQ(act, PK_BAR_NONE);
	CHECK_EQ(pk_bar_deadline(&b), t1 + 1 + PK_BAR_SHOW_US);
	/* Utanför raden: inte radens. */
	struct pk_touch_event out = { PK_TOUCH_DOWN, 5, 640, 400, t1 };
	CHECK(!pk_bar_touch(&b, &out, &act));
#undef BAR_PT

	/* Tiden går ut: gömd, och ett tryck där raden låg är inte radens. */
	pk_bar_tick(&b, t1 + 1 + PK_BAR_SHOW_US);
	CHECK(!pk_bar_visible(&b) && !s->visible);
	CHECK_EQ(pk_bar_deadline(&b), 0);
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 6, b.esc.x + 2, b.esc.y + 2, t1 };
	CHECK(!pk_bar_touch(&b, &ev, &act));
	frame(&r);
	frame(&r);
	int bx, by; /* Esc-knappens vänstra kant på panelen: knappen, sedan hemmets textrad */
	pk_comp_to_phys(&r.c, b.esc.x + 3, b.esc.y + b.esc.h / 2, &bx, &by);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), bx, by) & 0xffffff, 0xf4f4f0);
	/* Synlig när skärmen vrids tillbaka: ritad igen, överst på den stående. */
	pk_bar_show(&b, "x", t1);
	CHECK_EQ(pk_ui_rotate(&r.ui, 0), 0);
	CHECK_EQ(pk_bar_set_metrics(&b, &r.ui.home.m), 0);
	CHECK(pk_bar_visible(&b) && s->visible && s->rect.w == 800);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 400, 2) & 0xffffff, 0xf4f4f0);
	pk_bar_hide(&b);
	CHECK(!pk_bar_visible(&b) && !s->visible);
	rig_close(&r);
}

/* Antal pixlar i r (skärm) som inte är c. */
static int not_color(const struct pk_fb *fb, struct pk_rect r, uint32_t c)
{
	int n = 0;
	for (int y = r.y; y < r.y + r.h; y++)
		for (int x = r.x; x < r.x + r.w; x++)
			n += (*pk_fb_at(fb, x, y) & 0xffffff) != c;
	return n;
}

static void test_load(void)
{
	struct rig r;
	if (rig_open(&r, 94, 151))
		return;
	const uint32_t bg = 0x203048, on = 0xf4f4f0, off = 0x485a78;
	struct pk_rect port = pk_ui_app_area(&r.ui), land = { 0, 0, 1280, 800 };
	port.h = 1280 - port.y;
	struct pk_load l;
	pk_load_init(&l, &r.c, r.ui.font, &r.m);
	pk_surface_set_visible(&r.c, PK_SURF_KBD, false); /* som när wl_app visar laddaren */
	frame(&r);
	frame(&r);
	const struct pk_surface *s = &r.c.surf[PK_SURF_LOAD];
	CHECK(!pk_load_visible(&l) && !s->fb.px);
	CHECK_EQ(pk_load_deadline(&l), 0);

	/* Stående, utan ikon: bokstaven på rutans färg, namnet, ringen, 'pekskal' nederst. */
	uint64_t t0 = 1000000000;
	CHECK_EQ(pk_load_show(&l, "Toca", 0x40a060, NULL, 170, 170, port, t0), 0);
	CHECK(pk_load_visible(&l));
	CHECK(s->rect.y == port.y && s->rect.h == port.h && s->fb.w == 800);
	CHECK_EQ(pk_load_deadline(&l), t0 + PK_LOAD_STEP_US);
	frame(&r);
	const struct pk_fb *scr = pk_display_front(r.d);
	CHECK_EQ(pk_fb_write_ppm(scr, "load.ppm"), 0);
	CHECK_EQ(*pk_fb_at(scr, 10, port.y + 10) & 0xffffff, bg);
	int gap = pk_mm_to_px_x(&r.m, 5.0); /* ikonens nederkant ligger så långt ovanför namnets rad */
	CHECK_EQ(*pk_fb_at(scr, 400 - 85 + 20, port.y + l.name_r.y - gap - 20) & 0xffffff, 0x40a060); /* i rutan */
	CHECK(not_color(scr, (struct pk_rect){ 0, port.y + l.name_r.y, 800, l.name_r.h }, bg) > 50); /* namnet */
	CHECK(not_color(scr, (struct pk_rect){ 0, 1280 - 40, 800, 40 }, bg) > 20);                  /* 'pekskal' */
	struct pk_rect d0 = l.dot[0], d1 = l.dot[1];
#define DOT_PX(d) (*pk_fb_at(scr, (d).x + (d).w / 2, port.y + (d).y + (d).h / 2) & 0xffffff)
	CHECK_EQ(DOT_PX(d0), on);
	CHECK_EQ(DOT_PX(d1), off);
	CHECK(d0.y < d1.y && d1.x > d0.x); /* medurs från toppen */

	/* Ett steg: bara de två punkterna skadas och ritas. */
	pk_load_tick(&l, t0 + PK_LOAD_STEP_US - 1);
	CHECK(!pk_comp_has_damage(&r.c));
	frame(&r); /* båda buffertarna */
	r.c.prev.n = 0;
	pk_load_tick(&l, t0 + PK_LOAD_STEP_US);
	CHECK_EQ(r.c.cur.n, 2);
	CHECK(r.c.cur.r[0].w == d0.w && r.c.cur.r[0].h == d0.h);
	CHECK_EQ(pk_load_deadline(&l), t0 + 2 * PK_LOAD_STEP_US);
	frame(&r);
	scr = pk_display_front(r.d);
	CHECK_EQ(DOT_PX(d0), off);
	CHECK_EQ(DOT_PX(d1), on);
	/* Efter ett långt uppehåll: ett steg, inte många. */
	pk_load_tick(&l, t0 + 100 * PK_LOAD_STEP_US);
	CHECK_EQ(l.phase, 2);
	CHECK_EQ(pk_load_deadline(&l), t0 + 101 * PK_LOAD_STEP_US);

	/* Pek: laddarens (MOTION och UP för samma finger), inte textradens. */
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 400, port.y + 200, t0 };
	CHECK(pk_load_touch(&l, &ev));
	ev.type = PK_TOUCH_MOTION;
	ev.y = 5;
	CHECK(pk_load_touch(&l, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_load_touch(&l, &ev));
	ev.type = PK_TOUCH_MOTION;
	CHECK(!pk_load_touch(&l, &ev));
	struct pk_touch_event line = { PK_TOUCH_DOWN, 1, 400, port.y - 5, t0 };
	CHECK(!pk_load_touch(&l, &line));

	/* Felet: texten i namnets rad, ringen borta, inget rör sig. */
	pk_load_fail(&l, "Toca");
	CHECK_EQ(pk_load_deadline(&l), 0);
	frame(&r);
	frame(&r);
	scr = pk_display_front(r.d);
	CHECK_EQ(pk_fb_write_ppm(scr, "load_fail.ppm"), 0);
	CHECK(not_color(scr, (struct pk_rect){ 0, port.y + l.name_r.y, 800, l.name_r.h }, bg) > 50);
	CHECK_EQ(not_color(scr, (struct pk_rect){ l.ring_r.x, port.y + l.ring_r.y, l.ring_r.w, l.ring_r.h }, bg), 0);
	pk_load_tick(&l, t0 + 1000 * PK_LOAD_STEP_US);
	CHECK(!pk_comp_has_damage(&r.c));

	/* Göms: bufferten släpps, hemmet syns igen. */
	pk_load_hide(&l);
	CHECK(!pk_load_visible(&l) && !s->fb.px);
	CHECK(!pk_load_touch(&l, &ev));
	frame(&r);
	frame(&r);
	scr = pk_display_front(r.d);
	CHECK_EQ(DOT_PX(d1), bg);

	/* Liggande skärm (läge 1), med ikon: ytan 1280 x 800 vriden medurs på panelen. Ytans (x, y)
	 * syns i (799 - y, x): ikonen i mitten av panelens höjd, 'pekskal' (ytans nederkant) längs
	 * panelens vänstra kant, och ytans överkant (höger kant på panelen) är tom. */
	static uint32_t icon[170 * 170];
	for (int i = 0; i < 170 * 170; i++)
		icon[i] = 0xc02080;
	CHECK_EQ(pk_ui_rotate(&r.ui, 1), 0);
	pk_surface_set_visible(&r.c, PK_SURF_KBD, false);
	CHECK_EQ(pk_load_show(&l, "ScummVM", 0, icon, 170, 170, land, t0), 0);
	CHECK(s->fb.w == 1280 && s->fb.h == 800);
	CHECK(s->rect.x == 0 && s->rect.y == 0 && s->rect.w == 1280 && s->rect.h == 800);
	frame(&r);
	frame(&r);
	scr = pk_display_front(r.d);
	CHECK_EQ(pk_fb_write_ppm(scr, "load_land.ppm"), 0);
	CHECK_EQ(*pk_fb_at(scr, 799 - (l.name_r.y - gap - 20), 640) & 0xffffff, 0xc02080);
	CHECK(not_color(scr, (struct pk_rect){ 0, 0, 40, 1280 }, bg) > 20);
	CHECK_EQ(not_color(scr, (struct pk_rect){ 800 - 40, 0, 40, 1280 }, bg), 0);
	/* Namnets rad: en lodrät remsa på panelen, inte en vågrät. */
	CHECK(not_color(scr, (struct pk_rect){ 799 - l.name_r.y - l.name_r.h + 1, 0, l.name_r.h, 1280 }, bg) > 50);
	/* Vriden medan den syns: ritad igen i den nya rektangeln, ringen där den var. */
	pk_load_tick(&l, t0 + PK_LOAD_STEP_US);
	pk_load_tick(&l, t0 + 2 * PK_LOAD_STEP_US);
	CHECK_EQ(l.phase, 2);
	CHECK_EQ(pk_ui_rotate(&r.ui, 0), 0);
	CHECK_EQ(pk_load_move(&l, &r.ui.home.m, port), 0);
	CHECK(pk_load_visible(&l) && s->rect.y == port.y && s->rect.w == 800 && s->rect.h == port.h);
	CHECK_EQ(l.phase, 2);
	frame(&r);
	frame(&r);
	scr = pk_display_front(r.d);
	CHECK_EQ(DOT_PX(l.dot[2]), on);
	CHECK_EQ(DOT_PX(l.dot[0]), off);
	CHECK_EQ(*pk_fb_at(scr, 400 - 85 + 20, port.y + l.name_r.y - gap - 20) & 0xffffff, 0xc02080); /* ikonen */
	/* Ett fel står kvar när den vrids. */
	pk_load_fail(&l, "ScummVM");
	CHECK_EQ(pk_ui_rotate(&r.ui, 3), 0);
	CHECK_EQ(pk_load_move(&l, &r.ui.home.m, land), 0);
	CHECK(l.failed && pk_load_deadline(&l) == 0 && s->rect.w == 1280);
	pk_load_hide(&l);
	CHECK_EQ(pk_load_move(&l, &r.ui.home.m, port), 0); /* gömd: ingenting */
	CHECK(!s->fb.px);
#undef DOT_PX
	rig_close(&r);
}

static int rot_app = -1;
static void rot_on_app(void *data, int app)
{
	(void)data;
	rot_app = app;
}

/* Rutor i samma rad som ruta 0. */
static int first_row(const struct pk_home *h)
{
	int n = 0;
	for (int i = 0; i < h->ntiles; i++)
		n += h->tile[i].used && h->tile[i].r.y == h->tile[0].r.y;
	return n;
}

/*
 * Hemmet på vriden skärm, alla fyra lägen: textraden överst och dashboarden i skärmens bredd (fler
 * kolumner liggande), vyn till skärmens kant, rutornas storlek orörd, tangentbordet längs
 * nederkanten; bilden vriden på panelen; ett tryck på en ruta (skärmens koordinater) når appen.
 * Volymlisten och notisen under textraden följer med och ritas igen om de syns.
 */
static void test_home_rot(void)
{
	struct rig r;
	if (rig_open(&r, 94, 151))
		return;
	struct pk_home *h = &r.ui.home;
	for (int i = 0; i < 12; i++) {
		char n[16];
		snprintf(n, sizeof(n), "App%d", i);
		pk_home_set_tile(h, i, n, 0x40a060);
	}
	pk_home_set_on_app(h, rot_on_app, NULL);
	pk_surface_set_visible(&r.c, PK_SURF_KBD, false); /* som wl_app: hemmet utan tangentbord */
	pk_home_set_bottom(h, r.c.h);
	int y = h->line.y + h->line.h;
	struct pk_volbar vb;
	struct pk_note note;
	CHECK_EQ(pk_volbar_init(&vb, &r.c, r.ui.font, &r.m, y), 0);
	CHECK_EQ(pk_note_init(&note, &r.c, r.ui.font, &r.m, y), 0);
	int cols0 = first_row(h), tile_w = h->tile_w, tile_h = h->tile_h;
	CHECK(cols0 >= 3);
	for (int q = 0; q < 4; q++) {
		CHECK_EQ(pk_ui_rotate(&r.ui, q), 0);
		CHECK_EQ(pk_volbar_set_metrics(&vb, &h->m, h->line.y + h->line.h), 0);
		CHECK_EQ(pk_note_set_metrics(&note, &h->m, h->line.y + h->line.h), 0);
		CHECK(r.c.rot == q && h->m.w_px == (q & 1 ? 1280 : 800) && h->m.h_px == (q & 1 ? 800 : 1280));
		CHECK(h->m.w_mm == (q & 1 ? 151 : 94));
		CHECK(h->line.x == 0 && h->line.y == 0 && h->line.w == r.c.w);
		CHECK(h->vol.x + h->vol.w == r.c.w);
		CHECK(h->view.y == h->line.h && h->view.y + h->view.h == r.c.h);
		CHECK(h->tile_w == tile_w && h->tile_h == tile_h);
		CHECK(q & 1 ? first_row(h) > cols0 : first_row(h) == cols0);
		int out = 0;
		for (int i = 0; i < 12; i++)
			out += h->tile[i].r.x < 0 || h->tile[i].r.x + h->tile[i].r.w > r.c.w;
		CHECK_EQ(out, 0);
		CHECK(r.ui.kbd.rect.x == 0 && r.ui.kbd.rect.w == r.c.w && r.ui.kbd.rect.y + r.ui.kbd.rect.h == r.c.h);
		CHECK(!r.c.surf[PK_SURF_KBD].visible && r.c.surf[PK_SURF_BG].visible);
		CHECK(vb.rect.w == r.c.w && note.rect.w == r.c.w && note.rect.y == h->line.h);
		frame(&r);
		frame(&r);
		char name[32];
		snprintf(name, sizeof(name), "home_rot%d.ppm", q);
		CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), name), 0);
		/* Textradens mitt på panelen: vid kanten som är skärmens överkant. */
		int px, py;
		pk_comp_to_phys(&r.c, r.c.w / 2, 2, &px, &py);
		CHECK(q == 0 ? py == 2 : q == 1 ? px == 797 : q == 2 ? py == 1277 : px == 2);
		const struct pk_fb *bg = &r.c.surf[PK_SURF_BG].fb, *scr = pk_display_front(r.d);
		CHECK_EQ(*pk_fb_at(scr, px, py), *pk_fb_at(bg, r.c.w / 2, 2));
		/* En ruta: rutans färg nära hörnet, på panelen. */
		struct pk_rect t = h->tile[5].r;
		pk_comp_to_phys(&r.c, t.x + t.w / 2, t.y + 6, &px, &py);
		CHECK_EQ(*pk_fb_at(scr, px, py) & 0xffffff, 0x40a060);
		rot_app = -1;
		struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, t.x + t.w / 2, t.y + t.h / 2, 0 };
		pk_ui_touch(&r.ui, &ev);
		ev.type = PK_TOUCH_UP;
		pk_ui_touch(&r.ui, &ev);
		CHECK_EQ(rot_app, 5);
	}
	/* Synliga när skärmen vrids: ritade igen på sin nya plats. */
	pk_volbar_show(&vb, 40, false, 1000);
	CHECK_EQ(pk_ui_rotate(&r.ui, 1), 0);
	CHECK_EQ(pk_volbar_set_metrics(&vb, &h->m, h->line.y + h->line.h), 0);
	CHECK(pk_volbar_visible(&vb) && vb.rect.w == 1280);
	frame(&r);
	frame(&r);
	int px, py;
	pk_comp_to_phys(&r.c, vb.rect.x + vb.track.x + 3, vb.rect.y + vb.rect.h / 2, &px, &py);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), px, py) & 0xffffff, 0x3090e0); /* stapelns fyllda del */
	pk_volbar_tick(&vb, 1000 + PK_VOLBAR_SHOW_US);
	pk_note_show(&note, "Batteriet är lågt", 1000);
	CHECK_EQ(pk_ui_rotate(&r.ui, 0), 0);
	CHECK_EQ(pk_note_set_metrics(&note, &h->m, h->line.y + h->line.h), 0);
	CHECK(pk_note_visible(&note) && note.rect.w == 800 && !strcmp(note.text, "Batteriet är lågt"));
	frame(&r);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 3, note.rect.y + 2) & 0xffffff, 0x901010);
	rig_close(&r);
}

static int toast_taps[8], ntoast_taps;
static void on_toast_tap(void *data, int app)
{
	(void)data;
	if (ntoast_taps < 8)
		toast_taps[ntoast_taps++] = app;
}

/* Notiser överst: nyaste överst, högst tre, 4 s var, väntar med skärmen av, tryck och svep uppåt. */
static void test_toast(void)
{
	struct rig r;
	if (rig_open(&r, 94, 151))
		return;
	struct pk_toast t;
	pk_toast_init(&t, &r.c, r.ui.font, &r.m);
	pk_toast_set_on_tap(&t, on_toast_tap, NULL);
	ntoast_taps = 0;
	CHECK(!pk_toast_visible(&t) && pk_toast_deadline(&t) == 0);
	int h = pk_mm_to_px_y(&r.m, PK_TOAST_H_MM);
	CHECK_EQ(t.item_h, h);

	/* En utan ikon: rutans färg och bokstaven; listen överst över hela bredden. */
	CHECK_EQ(pk_toast_push(&t, 4, "Chatt", 0x40a060, NULL, 0, 0, "Anna", "Hej! Ses vi i kväll?", 1000), 0);
	CHECK(pk_toast_visible(&t));
	CHECK(t.rect.x == 0 && t.rect.y == 0 && t.rect.w == 800 && t.rect.h == h);
	CHECK_EQ(pk_toast_deadline(&t), 1000 + PK_TOAST_SHOW_US);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t.pad + 1, t.pad + 1) & 0xffffff, 0x40a060);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 799, 1) & 0xffffff, 0x30343c);
	/* Rubriken (vit) och texten (ljusgrå) finns till höger om ikonen. */
	int white = 0, grey = 0;
	for (int y = 0; y < h; y++)
		for (int x = t.pad + t.icon_px; x < 800; x++) {
			uint32_t p = *pk_fb_at(pk_display_front(r.d), x, y) & 0xffffff;
			white += p == 0xffffff;
			grey += p == 0xc8ccd4;
		}
	CHECK(white > 20 && grey > 20);

	/* En ikon (en röd ruta 40x40) skalas till listens ikon. Nyaste överst. */
	uint32_t icon[40 * 40];
	for (int i = 0; i < 40 * 40; i++)
		icon[i] = 0xc01010;
	CHECK_EQ(pk_toast_push(&t, 2, "Post", 0x2040a0, icon, 40, 40, "Faktura", "Förfaller 30/12", 2000), 0);
	CHECK(t.n == 2 && t.item[0].app == 2 && t.item[1].app == 4 && t.rect.h == 2 * h);
	frame(&r);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t.pad + 2, t.pad + 2) & 0xffffff, 0xc01010);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), t.pad + 1, h + t.pad + 1) & 0xffffff, 0x40a060);
	/* En lång rad slutar med '…' och går inte utanför listen. */
	char lng[300];
	memset(lng, 'W', sizeof(lng) - 1);
	lng[sizeof(lng) - 1] = 0;
	CHECK_EQ(pk_toast_push(&t, 1, "Webb", 0x3366cc, NULL, 0, 0, lng, lng, 3000), 0);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "toast.ppm"), 0);
	CHECK_EQ(*pk_fb_at(pk_display_front(r.d), 799 - t.pad / 2, h / 2) & 0xffffff, 0x30343c);
	/* En fjärde: den äldsta (Chatt) går. */
	CHECK_EQ(pk_toast_push(&t, 5, "Spel", 0x808080, NULL, 0, 0, "Din tur", "", 4000), 0);
	CHECK(t.n == 3 && t.item[0].app == 5 && t.item[1].app == 1 && t.item[2].app == 2 && t.rect.h == 3 * h);
	CHECK_EQ(pk_toast_deadline(&t), 2000 + PK_TOAST_SHOW_US);
	pk_toast_tick(&t, 2000 + PK_TOAST_SHOW_US);
	CHECK(t.n == 2 && t.item[1].app == 1 && t.rect.h == 2 * h);

	/* Tryck på den nedre: on_tap med dess app, och den går. Fingret är notisens till UP. */
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 1, 400, h + h / 2, 0 };
	CHECK(pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_MOTION;
	ev.x += 3;
	CHECK(pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_toast_touch(&t, &ev));
	CHECK(ntoast_taps == 1 && toast_taps[0] == 1);
	CHECK(t.n == 1 && t.item[0].app == 5 && t.rect.h == h);
	/* Under listerna: inte notisens. */
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 1, 400, h + 5, 0 };
	CHECK(!pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_toast_touch(&t, &ev));
	/* Ett drag i sidled är varken tryck eller svep. */
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 2, 100, h / 2, 0 };
	CHECK(pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_MOTION;
	ev.x = 300;
	CHECK(pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_toast_touch(&t, &ev));
	CHECK(t.n == 1 && ntoast_taps == 1);
	/* Svep uppåt: borta, utan on_tap; resten av fingret är fortfarande notisens. */
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 2, 100, h - 2, 0 };
	CHECK(pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_MOTION;
	ev.y = h - 2 - pk_mm_to_px_y(&r.m, PK_TOAST_SWIPE_MM);
	CHECK(pk_toast_touch(&t, &ev));
	CHECK(t.n == 0 && !pk_toast_visible(&t));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_toast_touch(&t, &ev));
	CHECK_EQ(ntoast_taps, 1);
	frame(&r);
	CHECK(*pk_fb_at(pk_display_front(r.d), 799, 1) != 0x30343c);

	/* Skärmen av: det som syns tas bort, nya väntar utan tid och visas när den tänds. */
	CHECK_EQ(pk_toast_push(&t, 4, "Chatt", 0x40a060, NULL, 0, 0, "Syntes", "", 10000), 0);
	pk_toast_set_asleep(&t, true, 11000);
	CHECK(t.n == 0 && !pk_toast_visible(&t));
	CHECK_EQ(pk_toast_push(&t, 4, "Chatt", 0x40a060, NULL, 0, 0, "Väntar", "1", 12000), 1);
	CHECK_EQ(pk_toast_push(&t, 2, "Post", 0x2040a0, NULL, 0, 0, "Väntar", "2", 13000), 1);
	CHECK(t.n == 2 && !pk_toast_visible(&t) && pk_toast_deadline(&t) == 0);
	pk_toast_tick(&t, 99000000);
	CHECK_EQ(t.n, 2);
	pk_toast_set_asleep(&t, false, 20000000);
	CHECK(pk_toast_visible(&t) && t.n == 2 && t.rect.h == 2 * h);
	CHECK_EQ(pk_toast_deadline(&t), 20000000 + PK_TOAST_SHOW_US);

	/* Skärmen vriden: listerna i den nya bredden, med samma höjd. */
	CHECK_EQ(pk_ui_rotate(&r.ui, 1), 0);
	CHECK_EQ(pk_toast_set_metrics(&t, &r.ui.home.m), 0);
	CHECK(pk_toast_visible(&t) && t.rect.w == 1280 && t.rect.h == 2 * h);
	pk_toast_tick(&t, 20000000 + PK_TOAST_SHOW_US);
	CHECK(t.n == 0 && !pk_toast_visible(&t));
	pk_toast_finish(&t);
	rig_close(&r);
}

int main(void)
{
	test_applist();
	test_appwatch();
	test_recent();
	test_icon_find();
	test_icon_load();
	test_home_icons();
	test_dashboard();
	test_home_rot();
	test_zones();
	test_font();
	test_layout();
	test_typing();
	test_bar();
	test_load();
	test_toast();
	test_timelog();
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller\n", checks);
	return 0;
}
