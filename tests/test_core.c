/* Värdtester. Rör aldrig /dev/dri eller /dev/input: allt går mot headless och inspelade händelser. */
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "display.h"
#include "logbuf.h"
#include "loop.h"
#include "mm.h"
#include "orient.h"
#include "pngw.h"
#include "prio.h"
#include "repaint.h"
#include "surface.h"
#include "timelog.h"
#include "touch.h"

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

static void test_abs_scaling(void)
{
	/* Plattan: 0..799 x 0..1279 till 800x1280, identitet. */
	CHECK_EQ(pk_abs_to_px(0, 0, 799, 800), 0);
	CHECK_EQ(pk_abs_to_px(400, 0, 799, 800), 400);
	CHECK_EQ(pk_abs_to_px(799, 0, 799, 800), 799);
	CHECK_EQ(pk_abs_to_px(1279, 0, 1279, 1280), 1279);
	/* Generellt: 0..4095 till 800. */
	CHECK_EQ(pk_abs_to_px(0, 0, 4095, 800), 0);
	CHECK_EQ(pk_abs_to_px(2048, 0, 4095, 800), 400);
	CHECK_EQ(pk_abs_to_px(4095, 0, 4095, 800), 799);
	/* Förskjutet intervall och värden utanför. */
	CHECK_EQ(pk_abs_to_px(100, 100, 899, 800), 0);
	CHECK_EQ(pk_abs_to_px(899, 100, 899, 800), 799);
	CHECK_EQ(pk_abs_to_px(50, 100, 899, 800), 0);
	CHECK_EQ(pk_abs_to_px(5000, 0, 4095, 800), 799);
	/* Trasigt intervall. */
	CHECK_EQ(pk_abs_to_px(5, 10, 10, 800), 0);
}

static void test_mm(void)
{
	struct pk_metrics m = { 800, 1280, PK_DEFAULT_W_MM, PK_DEFAULT_H_MM };
	CHECK_EQ(pk_mm_to_px_x(&m, 0), 0);
	CHECK_EQ(pk_mm_to_px_x(&m, 94), 800);
	CHECK_EQ(pk_mm_to_px_y(&m, 151), 1280);
	CHECK_EQ(pk_mm_to_px_x(&m, 10), 85);  /* 85.1 */
	CHECK_EQ(pk_mm_to_px_y(&m, 10), 85);  /* 84.77 */
	CHECK_EQ(pk_mm_to_px_x(&m, 8), 68);   /* 68.09 */
	CHECK_EQ(pk_mm_to_px_x(&m, -10), -85);
	struct pk_metrics m2 = { 1000, 1000, 100, 50 };
	CHECK_EQ(pk_mm_to_px_x(&m2, 1), 10);
	CHECK_EQ(pk_mm_to_px_y(&m2, 1), 20);
}

static void test_rects(void)
{
	struct pk_rect a = { 0, 0, 10, 10 }, b = { 5, 5, 10, 10 };
	struct pk_rect i = pk_rect_intersect(a, b);
	CHECK(i.x == 5 && i.y == 5 && i.w == 5 && i.h == 5);
	struct pk_rect u = pk_rect_union(a, b);
	CHECK(u.x == 0 && u.y == 0 && u.w == 15 && u.h == 15);
	CHECK(pk_rect_empty(pk_rect_intersect(a, (struct pk_rect){ 10, 0, 5, 5 })));
	CHECK(pk_rect_contains(u, a));
	CHECK(!pk_rect_contains(a, b));

	struct pk_damage d = { 0 };
	pk_damage_add(&d, (struct pk_rect){ 0, 0, 0, 5 });
	CHECK_EQ(d.n, 0);
	pk_damage_add(&d, a);
	pk_damage_add(&d, (struct pk_rect){ 2, 2, 3, 3 }); /* ryms i a */
	CHECK_EQ(d.n, 1);
	for (int k = 0; k < PK_DAMAGE_MAX + 3; k++)
		pk_damage_add(&d, (struct pk_rect){ 20 * k, 100, 2, 2 });
	CHECK(d.n <= PK_DAMAGE_MAX);
	struct pk_rect all = { 0 };
	for (int k = 0; k < d.n; k++)
		all = pk_rect_union(all, d.r[k]);
	CHECK(pk_rect_contains(all, (struct pk_rect){ 20 * (PK_DAMAGE_MAX + 2), 100, 2, 2 }));
	CHECK(pk_rect_contains(all, a));
	/* En rektangel som täcker tidigare skador ersätter dem: helskärm efter en liten ruta (klockan,
	 * förra bildens skada) målas en gång, inte två. */
	struct pk_damage e = { 0 };
	pk_damage_add(&e, (struct pk_rect){ 2, 2, 3, 3 });
	pk_damage_add(&e, (struct pk_rect){ 50, 50, 3, 3 });
	pk_damage_add(&e, (struct pk_rect){ 100, 0, 3, 3 });
	pk_damage_add(&e, (struct pk_rect){ 0, 0, 80, 80 });
	CHECK_EQ(e.n, 2);
	CHECK(e.r[0].x == 100 && e.r[1].w == 80);
}

#define RED pk_rgb(255, 0, 0)
#define GREEN pk_rgb(0, 255, 0)
#define BLUE pk_rgb(0, 0, 255)
#define WHITE pk_rgb(255, 255, 255)

static uint32_t px(struct pk_display *d, int x, int y)
{
	return *pk_fb_at(pk_display_front(d), x, y);
}

static void frame(struct pk_comp *c, struct pk_display *d)
{
	pk_comp_paint(c, pk_display_back(d));
	CHECK_EQ(pk_display_flip(d), 0);
}

static int flips;
static void count_flip(void *data, uint64_t t_us)
{
	(void)data;
	(void)t_us;
	flips++;
}

static long locked_kb(void)
{
	long kb = -1;
	char line[128];
	FILE *f = fopen("/proc/self/status", "re");
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "VmLck: %ld kB", &kb) == 1)
			break;
	if (f)
		fclose(f);
	return kb;
}

/* Efter mlockall låses nya egna ytbilder var för sig. */
static void test_surface_lock(void)
{
	struct pk_comp c;
	pk_comp_init(&c, 512, 512);
	long before = locked_kb();
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_KBD, 0, 0, 512, 512), 0); /* 1 MB */
	CHECK_EQ(locked_kb(), before);
	c.lock = true;
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_BG, 0, 0, 512, 512), 0);
	CHECK(locked_kb() >= before + 1024);
	/* En yta som släpps: låset går, och syntes den skadas den. */
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_LOAD, 0, 0, 512, 512), 0);
	pk_surface_set_visible(&c, PK_SURF_LOAD, true);
	CHECK(locked_kb() >= before + 2048);
	c.cur.n = 0;
	pk_surface_free(&c, PK_SURF_LOAD);
	CHECK(!c.surf[PK_SURF_LOAD].fb.px && !c.surf[PK_SURF_LOAD].visible);
	CHECK_EQ(c.cur.n, 1);
	CHECK(locked_kb() < before + 2048);
	pk_comp_finish(&c);
	CHECK_EQ(locked_kb(), before); /* free = munmap, låset går med */
}

/* Vriden kopia mot en pixel-för-pixel-referens, med storlekar över och under rutstorleken. */
static void test_blit_rot(void)
{
	enum { SW = 75, SH = 50 };
	static uint32_t sp[SW * SH], dp[SH * SW];
	struct pk_fb src = { sp, SW, SH, SW }, dst = { dp, SH, SW, SH };
	for (int y = 0; y < SH; y++)
		for (int x = 0; x < SW; x++)
			sp[y * SW + x] = (uint32_t)(y << 12 | x);
	struct pk_rect sr = { 3, 5, 70, 41 };
	pk_fb_fill(&dst, (struct pk_rect){ 0, 0, SH, SW }, 0xffffffff);
	pk_fb_blit_rot(&dst, 2, 1, &src, sr);
	int bad = 0;
	for (int y = 0; y < SW; y++) {
		for (int x = 0; x < SH; x++) {
			bool in = x >= 2 && x < 2 + sr.h && y >= 1 && y < 1 + sr.w;
			/* dst (2 + sr.h - 1 - (sy - sr.y), 1 + sx - sr.x) */
			uint32_t want = in ? (uint32_t)((sr.y + sr.h - 1 - (x - 2)) << 12 | (sr.x + y - 1)) : 0xffffffff;
			bad += dp[y * SH + x] != want;
		}
	}
	CHECK_EQ(bad, 0);
	/* Alla fyra kvartsvarv mot referensen: källans (sx, sy) i dst-rektangeln (bredd rw, höjd rh).
	 * Storlekar med och utan rest för SSE-blocken (4 x 4) och rutorna (32 x 32). */
	static const struct pk_rect srs[] = { { 3, 5, 70, 41 }, { 0, 0, 72, 50 }, { 1, 2, 4, 4 }, { 2, 3, 5, 7 },
					      { 7, 9, 1, 1 }, { 0, 1, 64, 33 }, { 4, 0, 3, 9 } };
	for (int k = 0; k < (int)(sizeof(srs) / sizeof(srs[0])) * 4; k++) {
		int q = k & 3;
		sr = srs[k / 4];
		static uint32_t tp[SW * SW];
		struct pk_fb t = { tp, SW, SW, SW };
		int rw = q & 1 ? sr.h : sr.w, rh = q & 1 ? sr.w : sr.h;
		pk_fb_fill(&t, (struct pk_rect){ 0, 0, SW, SW }, 0xffffffff);
		pk_fb_blit_turn(&t, 2, 1, &src, sr, q);
		bad = 0;
		for (int sy = sr.y; sy < sr.y + sr.h; sy++) {
			for (int sx = sr.x; sx < sr.x + sr.w; sx++) {
				int u = sx - sr.x, v = sy - sr.y;
				int x = q == 0 ? u : q == 1 ? rw - 1 - v : q == 2 ? rw - 1 - u : v;
				int y = q == 0 ? v : q == 1 ? u : q == 2 ? rh - 1 - v : rh - 1 - u;
				bad += *pk_fb_at(&t, 2 + x, 1 + y) != (uint32_t)(sy << 12 | sx);
			}
		}
		int outside = 0;
		for (int y = 0; y < SW; y++)
			for (int x = 0; x < SW; x++)
				outside += (x < 2 || x >= 2 + rw || y < 1 || y >= 1 + rh) && tp[y * SW + x] != 0xffffffff;
		CHECK_EQ(bad, 0);
		CHECK_EQ(outside, 0);
	}
}

/* Uppskalning med vridning mot referensen: den skalade bilden uträknad punkt för punkt och sedan
 * vriden med pk_fb_blit_turn. Heltalsskalor (SSE2-vägen), andra kvoter och nedskalning, rektanglar
 * som inte ligger på skalan, SSE-blocken eller rutorna. */
static void test_blit_scaled(void)
{
	enum { SW = 37, SH = 23, MAX = 200 };
	static uint32_t sp[SW * SH], big[MAX * MAX], got[MAX * MAX], want[MAX * MAX];
	for (int y = 0; y < SH; y++)
		for (int x = 0; x < SW; x++)
			sp[y * SW + x] = (uint32_t)(y << 12 | x);
	/* Källan är en del av en större bild (stride större än bredden), som en viewports källa. */
	struct pk_fb src = { sp + SW + 2, SW - 3, SH - 2, SW };
	static const int sizes[][2] = { { 2, 2 }, { 3, 3 }, { 4, 4 }, { 2, 3 }, { 5, 5 }, { 0, 0 }, { -1, -1 } };
	static const struct pk_rect rs[] = { { 0, 0, 1000, 1000 }, { 1, 3, 37, 29 }, { 5, 7, 1, 1 }, { 3, 0, 70, 33 },
					     { 9, 11, 5, 40 } };
	int bad = 0, n = 0;
	for (int si = 0; si < (int)(sizeof(sizes) / sizeof(sizes[0])); si++) {
		/* 0: 100 x 61 (ingen heltalskvot), -1: nedskalad till 20 x 13. */
		int sw = sizes[si][0] > 0 ? src.w * sizes[si][0] : sizes[si][0] == 0 ? 100 : 20;
		int sh = sizes[si][1] > 0 ? src.h * sizes[si][1] : sizes[si][1] == 0 ? 61 : 13;
		struct pk_fb S = { big, sw, sh, MAX };
		for (int y = 0; y < sh; y++)
			for (int x = 0; x < sw; x++)
				big[y * MAX + x] = *pk_fb_at(&src, (2 * x + 1) * src.w / (2 * sw), (2 * y + 1) * src.h / (2 * sh));
		for (int ri = 0; ri < (int)(sizeof(rs) / sizeof(rs[0])); ri++) {
			struct pk_rect sr = pk_rect_intersect(rs[ri], (struct pk_rect){ 0, 0, sw, sh });
			for (int q = 0; q < 4; q++) {
				struct pk_fb g = { got, MAX, MAX, MAX }, w = { want, MAX, MAX, MAX };
				pk_fb_fill(&g, (struct pk_rect){ 0, 0, MAX, MAX }, 0xffffffff);
				pk_fb_fill(&w, (struct pk_rect){ 0, 0, MAX, MAX }, 0xffffffff);
				pk_fb_blit_turn_scaled(&g, 3, 1, &src, sw, sh, sr, q);
				pk_fb_blit_turn(&w, 3, 1, &S, sr, q);
				bad += memcmp(got, want, sizeof(got)) != 0;
				n++;
			}
		}
	}
	CHECK_EQ(bad, 0);
	CHECK_EQ(n, 7 * 5 * 4);
	/* Samma storlek: som pk_fb_blit_turn. Heltalsskala k: (x / k, y / k). */
	struct pk_fb g = { got, MAX, MAX, MAX };
	pk_fb_blit_turn_scaled(&g, 0, 0, &src, src.w * 2, src.h * 2, (struct pk_rect){ 0, 0, 8, 8 }, 0);
	CHECK_EQ(got[5 * MAX + 7], *pk_fb_at(&src, 3, 2));
	/* dst-rader längre än ett svep (2048) delas: 2x och 2,5x längs raden, alla kvartsvarv, mot
	 * referensen. dst är LW x LH; den skalade bilden LW x LH eller (udda q) LH x LW. */
	enum { LW = 2100, LH = 3 };
	static uint32_t lsp[LW * LH], lgot[LW * LH], lwant[LW * LH], lbig[LW * LH];
	for (int i = 0; i < LW * LH; i++)
		lsp[i] = (uint32_t)i;
	bad = 0;
	for (int si = 0; si < 2; si++) {
		int along = si ? 840 : LW / 2;
		for (int q = 0; q < 4; q++) {
			bool odd = q & 1;
			struct pk_fb ls = { lsp, odd ? 2 : along, odd ? along : 2, odd ? 3 : LW };
			struct pk_fb S = { lbig, odd ? LH : LW, odd ? LW : LH, odd ? LH : LW };
			struct pk_fb g = { lgot, LW, LH, LW }, w = { lwant, LW, LH, LW };
			for (int y = 0; y < S.h; y++)
				for (int x = 0; x < S.w; x++)
					S.px[y * S.stride + x] = *pk_fb_at(&ls, (2 * x + 1) * ls.w / (2 * S.w),
									  (2 * y + 1) * ls.h / (2 * S.h));
			struct pk_rect sr = { 0, 0, S.w, S.h };
			pk_fb_blit_turn_scaled(&g, 0, 0, &ls, S.w, S.h, sr, q);
			pk_fb_blit_turn(&w, 0, 0, &S, sr, q);
			bad += memcmp(lgot, lwant, sizeof(lgot)) != 0;
		}
	}
	CHECK_EQ(bad, 0);
}

/*
 * Vriden skärm i alla fyra lägen: ytor och skador i skärmens koordinater, bilden vriden till
 * panelen, punkter och rektanglar fram och tillbaka.
 */
static void test_comp_rot(void)
{
	enum { W = 40, H = 60 };
	static uint32_t sp[W * H];
	struct pk_fb scr = { sp, W, H, W };
	for (int q = 0; q < 4; q++) {
		struct pk_comp c;
		pk_comp_init(&c, W, H);
		c.cur.n = 0;
		pk_comp_set_rot(&c, q);
		CHECK_EQ(c.rot, q);
		CHECK(c.pw == W && c.ph == H);
		CHECK(c.w == (q & 1 ? H : W) && c.h == (q & 1 ? W : H));
		CHECK(q == 0 || (c.cur.n == 1 && c.cur.r[0].w == c.w && c.cur.r[0].h == c.h)); /* allt skadat */
		CHECK_EQ(pk_surface_alloc(&c, PK_SURF_BG, 0, 0, c.w, c.h), 0);
		CHECK_EQ(pk_surface_alloc(&c, PK_SURF_APP, 4, 6, 16, 24), 0);
		struct pk_fb *bg = pk_surface_fb(&c, PK_SURF_BG), *app = pk_surface_fb(&c, PK_SURF_APP);
		for (int y = 0; y < c.h; y++)
			for (int x = 0; x < c.w; x++)
				*pk_fb_at(bg, x, y) = (uint32_t)(y << 12 | x);
		for (int y = 0; y < 24; y++)
			for (int x = 0; x < 16; x++)
				*pk_fb_at(app, x, y) = 0x800000 | (uint32_t)(y << 8 | x);
		pk_surface_set_visible(&c, PK_SURF_BG, true);
		pk_surface_set_visible(&c, PK_SURF_APP, true);
		memset(sp, 0, sizeof(sp));
		pk_comp_paint(&c, &scr);
		/* Varje skärmpunkt på sin plats på panelen, och tillbaka. */
		int bad = 0, back = 0;
		for (int y = 0; y < c.h; y++) {
			for (int x = 0; x < c.w; x++) {
				int px, py, bx, by;
				pk_comp_to_phys(&c, x, y, &px, &py);
				bool in_app = x >= 4 && x < 20 && y >= 6 && y < 30;
				uint32_t want = in_app ? 0x800000 | (uint32_t)((y - 6) << 8 | (x - 4)) : (uint32_t)(y << 12 | x);
				bad += px < 0 || py < 0 || px >= W || py >= H || *pk_fb_at(&scr, px, py) != want;
				pk_comp_from_phys(&c, px, py, &bx, &by);
				back += bx != x || by != y;
			}
		}
		CHECK_EQ(bad, 0);
		CHECK_EQ(back, 0);
		/* Läge 1 som förut: skärmens (x, y) i panelens (W - 1 - y, x); skärmens överkant till höger. */
		int px, py;
		pk_comp_to_phys(&c, 3, 5, &px, &py);
		if (q == 1)
			CHECK(px == W - 1 - 5 && py == 3);
		if (q == 2)
			CHECK(px == W - 1 - 3 && py == H - 1 - 5);
		if (q == 3)
			CHECK(px == 5 && py == H - 1 - 3);
		/* Rektangeln: hörnen i de vridna hörnen, samma yta. */
		struct pk_rect r = { 4, 6, 16, 24 }, pr = pk_comp_rect_to_phys(&c, r);
		int cx[2] = { r.x, r.x + r.w - 1 }, cy[2] = { r.y, r.y + r.h - 1 }, out = 0;
		for (int k = 0; k < 4; k++) {
			pk_comp_to_phys(&c, cx[k & 1], cy[k >> 1], &px, &py);
			out += !pk_rect_contains(pr, (struct pk_rect){ px, py, 1, 1 });
		}
		CHECK_EQ(out, 0);
		CHECK_EQ(pr.w * pr.h, r.w * r.h);
		/* En skada i ytan är i skärmens koordinater, och bara den målas. */
		c.prev.n = 0;
		*pk_fb_at(app, 5, 1) = 0xabcdef;
		pk_surface_damage(&c, PK_SURF_APP, (struct pk_rect){ 5, 1, 3, 2 });
		CHECK(c.cur.n == 1 && c.cur.r[0].x == 9 && c.cur.r[0].y == 7 && c.cur.r[0].w == 3 && c.cur.r[0].h == 2);
		*pk_fb_at(bg, 0, 0) = 0x123456; /* inte skadad: målas inte */
		pk_comp_paint(&c, &scr);
		pk_comp_to_phys(&c, 9, 7, &px, &py);
		CHECK_EQ(*pk_fb_at(&scr, px, py), 0xabcdef);
		pk_comp_to_phys(&c, 0, 0, &px, &py);
		CHECK(*pk_fb_at(&scr, px, py) != 0x123456);
		/* Hela skärmen komponerad (skärmdumpen) är panelens bild. */
		static uint32_t cp[W * H];
		struct pk_fb all = { cp, W, H, W };
		pk_comp_compose(&c, &all);
		pk_comp_to_phys(&c, 0, 0, &px, &py);
		CHECK_EQ(*pk_fb_at(&all, px, py), 0x123456);
		pk_comp_to_phys(&c, c.w - 1, c.h - 1, &px, &py);
		CHECK_EQ(*pk_fb_at(&all, px, py), (uint32_t)((c.h - 1) << 12 | (c.w - 1)));
		/* En hälften så stor bild i appytan skalas upp 2x när den målas, i alla vridningar. */
		static uint32_t hp[8 * 12];
		struct pk_fb half = { hp, 8, 12, 8 };
		for (int y = 0; y < 12; y++)
			for (int x = 0; x < 8; x++)
				hp[y * 8 + x] = 0x400000 | (uint32_t)(y << 8 | x);
		pk_surface_set_src(&c, PK_SURF_APP, &half);
		pk_surface_damage(&c, PK_SURF_APP, (struct pk_rect){ 0, 0, 16, 24 });
		pk_comp_paint(&c, &scr);
		bad = 0;
		for (int y = 0; y < 24; y++) {
			for (int x = 0; x < 16; x++) {
				pk_comp_to_phys(&c, 4 + x, 6 + y, &px, &py);
				bad += *pk_fb_at(&scr, px, py) != (0x400000 | (uint32_t)(y / 2 << 8 | x / 2));
			}
		}
		CHECK_EQ(bad, 0);
		pk_surface_set_src(&c, PK_SURF_APP, NULL);
		pk_surface_damage(&c, PK_SURF_APP, (struct pk_rect){ 0, 0, 16, 24 });
		pk_comp_paint(&c, &scr);
		/* Tillbaka till stående: allt skadat igen, i båda buffertarna. */
		pk_comp_set_rot(&c, 0);
		CHECK(c.w == W && c.h == H && (q == 0 || (c.cur.n == 1 && c.prev.n == 0)));
		/* Ytans punkt är bara förskjuten. */
		int sx, sy;
		pk_surface_from_screen(&c.surf[PK_SURF_APP], 6, 16, &sx, &sy);
		CHECK(sx == 2 && sy == 10);
		pk_surface_to_screen(&c.surf[PK_SURF_APP], 2, 10, &sx, &sy);
		CHECK(sx == 6 && sy == 16);
		pk_comp_finish(&c);
	}
}

static void test_composition(void)
{
	enum { W = 64, H = 96 };
	struct pk_display *d = pk_display_open_headless(W, H);
	CHECK(d != NULL);
	if (!d)
		return;
	pk_display_set_flip_cb(d, count_flip, NULL);
	int w_mm, h_mm;
	pk_display_mm(d, &w_mm, &h_mm);
	CHECK(w_mm == 0 && h_mm == 0);
	CHECK_EQ(pk_display_fd(d), -1);

	struct pk_comp c;
	pk_comp_init(&c, W, H);
	CHECK(!pk_comp_has_damage(&c));
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_BG, 0, 0, W, H), 0);
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_APP, 8, 8, 16, 16), 0);
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_KBD, 0, 64, W, 32), 0);
	CHECK(!pk_comp_has_damage(&c)); /* osynliga från början */
	pk_fb_fill(pk_surface_fb(&c, PK_SURF_BG), (struct pk_rect){ 0, 0, W, H }, RED);
	pk_fb_fill(pk_surface_fb(&c, PK_SURF_APP), (struct pk_rect){ 0, 0, 16, 16 }, GREEN);
	pk_fb_fill(pk_surface_fb(&c, PK_SURF_KBD), (struct pk_rect){ 0, 0, W, 32 }, BLUE);

	/* Bild 1: bara bakgrund. */
	pk_surface_set_visible(&c, PK_SURF_BG, true);
	CHECK(pk_comp_has_damage(&c));
	frame(&c, d);
	CHECK_EQ(flips, 1);
	CHECK(!pk_comp_has_damage(&c));
	CHECK_EQ(px(d, 0, 0), RED);
	CHECK_EQ(px(d, W - 1, H - 1), RED);

	/* Bild 2: app och tangentbord över, i ordning. */
	pk_surface_set_visible(&c, PK_SURF_APP, true);
	pk_surface_set_visible(&c, PK_SURF_KBD, true);
	frame(&c, d);
	CHECK_EQ(px(d, 7, 7), RED);
	CHECK_EQ(px(d, 8, 8), GREEN);
	CHECK_EQ(px(d, 23, 23), GREEN);
	CHECK_EQ(px(d, 24, 24), RED);
	CHECK_EQ(px(d, 0, 63), RED);
	CHECK_EQ(px(d, 0, 64), BLUE);
	CHECK_EQ(px(d, W - 1, H - 1), BLUE);

	/*
	 * Bild 3: måla hela bakgrunden vit men skada bara en liten ruta. Bara rutan ska ändras.
	 * Den här bufferten visade bild 1, så bild 2:s ändringar (app, tangentbord) ska också med.
	 */
	pk_fb_fill(pk_surface_fb(&c, PK_SURF_BG), (struct pk_rect){ 0, 0, W, H }, WHITE);
	pk_surface_damage(&c, PK_SURF_BG, (struct pk_rect){ 40, 10, 4, 4 });
	frame(&c, d);
	CHECK_EQ(px(d, 40, 10), WHITE);
	CHECK_EQ(px(d, 43, 13), WHITE);
	CHECK_EQ(px(d, 44, 13), RED);
	CHECK_EQ(px(d, 39, 10), RED);
	CHECK_EQ(px(d, 0, 0), RED);
	CHECK_EQ(px(d, 8, 8), GREEN);
	CHECK_EQ(px(d, 0, 64), BLUE);

	/* Bild 4 (bild 2:s buffert): ingen ny skada, men bild 3:s ruta ska komma med. */
	pk_surface_damage(&c, PK_SURF_BG, (struct pk_rect){ 0, 0, 1, 1 });
	frame(&c, d);
	CHECK_EQ(px(d, 40, 10), WHITE);
	CHECK_EQ(px(d, 0, 0), WHITE);
	CHECK_EQ(px(d, 1, 0), RED);
	CHECK_EQ(px(d, 8, 8), GREEN);

	/* Skada under en annan yta: tangentbordet ligger över, ska fortfarande synas. */
	pk_surface_damage(&c, PK_SURF_BG, (struct pk_rect){ 0, 60, W, 10 });
	frame(&c, d);
	CHECK_EQ(px(d, 0, 63), WHITE);
	CHECK_EQ(px(d, 0, 64), BLUE);

	/* Hela skärmen till en egen buffert (skärmdump): samma bild, skadan finns kvar. */
	pk_surface_damage(&c, PK_SURF_BG, (struct pk_rect){ 0, 0, 1, 1 });
	struct pk_fb snap = { calloc(W * H, 4), W, H, W };
	pk_comp_compose(&c, &snap);
	CHECK(pk_comp_has_damage(&c));
	CHECK_EQ(*pk_fb_at(&snap, 0, 63), WHITE);
	CHECK_EQ(*pk_fb_at(&snap, 8, 8), GREEN);
	CHECK_EQ(*pk_fb_at(&snap, 0, 64), BLUE);
	CHECK_EQ(*pk_fb_at(&snap, W - 1, H - 1), BLUE);
	free(snap.px);

	/* Skärmen av: inga flippar, bilden står kvar; på igen: flippar som förr. */
	CHECK(pk_display_on(d));
	CHECK_EQ(pk_display_set_power(d, false), 0);
	CHECK(!pk_display_on(d));
	int before = flips;
	pk_comp_paint(&c, pk_display_back(d));
	CHECK_EQ(pk_display_flip(d), -1);
	CHECK_EQ(flips, before);
	CHECK_EQ(px(d, 0, 64), BLUE);
	CHECK_EQ(pk_display_set_power(d, false), 0); /* redan av */
	CHECK_EQ(pk_display_set_power(d, true), 0);
	CHECK(pk_display_on(d));
	frame(&c, d);
	CHECK_EQ(flips, before + 1);
	frame(&c, d);

	/* Göm tangentbordet: bakgrunden under syns. Skada på osynlig yta räknas inte. */
	pk_surface_set_visible(&c, PK_SURF_KBD, false);
	frame(&c, d);
	CHECK_EQ(px(d, 0, 64), WHITE);
	frame(&c, d);
	pk_surface_damage(&c, PK_SURF_KBD, (struct pk_rect){ 0, 0, W, 32 });
	CHECK(!pk_comp_has_damage(&c));

	/* Ingen yta alls: clear-färgen. */
	c.clear = pk_rgb(1, 2, 3);
	pk_surface_set_visible(&c, PK_SURF_BG, false);
	frame(&c, d);
	CHECK_EQ(px(d, 0, 0), pk_rgb(1, 2, 3));
	CHECK_EQ(px(d, 8, 8), GREEN);

	/* Yta som sticker ut utanför skärmen klipps. */
	CHECK_EQ(pk_surface_alloc(&c, PK_SURF_KBD, W - 8, H - 8, 16, 16), 0);
	pk_fb_fill(pk_surface_fb(&c, PK_SURF_KBD), (struct pk_rect){ 0, 0, 16, 16 }, BLUE);
	pk_surface_set_visible(&c, PK_SURF_KBD, true);
	frame(&c, d);
	CHECK_EQ(px(d, W - 1, H - 1), BLUE);
	CHECK_EQ(px(d, W - 9, H - 9), pk_rgb(1, 2, 3));

	CHECK_EQ(pk_fb_write_ppm(pk_display_front(d), "comp.ppm"), 0);
	FILE *f = fopen("comp.ppm", "rb");
	CHECK(f != NULL);
	if (f) {
		char hdr[16] = { 0 };
		CHECK(fread(hdr, 1, 11, f) == 11);
		CHECK(strcmp(hdr, "P6\n64 96\n25") == 0);
		fseek(f, 0, SEEK_END);
		CHECK_EQ(ftell(f), 13 + W * H * 3);
		fclose(f);
	}

	pk_comp_finish(&c);
	pk_display_close(d);
}

/* ---- evdev ---- */

static struct pk_touch_event got[32];
static int ngot;

static void record(void *data, const struct pk_touch_event *ev)
{
	(void)data;
	if (ngot < 32)
		got[ngot++] = *ev;
}

#define EV(sec, usec, t, c, v) \
	{ .input_event_sec = (sec), .input_event_usec = (usec), .type = (t), .code = (c), .value = (v) }
#define SYN(sec, usec) EV(sec, usec, EV_SYN, SYN_REPORT, 0)

static int32_t fake_id[PK_TOUCH_SLOTS], fake_x[PK_TOUCH_SLOTS], fake_y[PK_TOUCH_SLOTS];

static int fake_get_slots(struct pk_touch *t, unsigned code, int32_t *vals, int n)
{
	(void)t;
	const int32_t *src = code == ABS_MT_TRACKING_ID ? fake_id
			     : code == ABS_MT_POSITION_X ? fake_x
			     : fake_y;
	memcpy(vals, src, sizeof(int32_t) * n);
	return 0;
}

static void feed(struct pk_touch *t, const struct input_event *ev, size_t n)
{
	for (size_t i = 0; i < n; i++)
		pk_touch_feed(t, &ev[i]);
}

static unsigned key_got[8][2];
static int nkey_got;

static void record_key(void *data, unsigned code, int value, uint64_t t_us)
{
	(void)data, (void)t_us;
	if (nkey_got < 8) {
		key_got[nkey_got][0] = code;
		key_got[nkey_got++][1] = (unsigned)value;
	}
}

/* Pekskärmens hemknapp (KEY_LEFTMETA) går till key_cb; andra tangenter, upprepning och det som
 * kommer efter SYN_DROPPED gör det inte, och fingrarna påverkas inte. */
static void test_touch_key(void)
{
	struct pk_touch t;
	pk_touch_init(&t, (struct pk_touch_axis){ 0, 799, 800 }, (struct pk_touch_axis){ 0, 1279, 1280 },
		      record, NULL);
	static const struct input_event s[] = {
		EV(1, 0, EV_KEY, KEY_LEFTMETA, 1),
		SYN(1, 0),
		EV(1, 100, EV_KEY, KEY_LEFTMETA, 2), /* upprepning */
		EV(1, 200, EV_KEY, KEY_LEFTMETA, 0),
		EV(1, 200, EV_KEY, BTN_TOUCH, 1),
		EV(1, 200, EV_ABS, ABS_MT_TRACKING_ID, 3),
		EV(1, 200, EV_ABS, ABS_MT_POSITION_X, 10),
		EV(1, 200, EV_ABS, ABS_MT_POSITION_Y, 20),
		SYN(1, 200),
		EV(1, 300, EV_SYN, SYN_DROPPED, 0),
		EV(1, 300, EV_KEY, KEY_LEFTMETA, 1),
		SYN(1, 400),
	};
	ngot = nkey_got = 0;
	feed(&t, s, 3); /* utan key_cb: inget */
	CHECK_EQ(nkey_got, 0);
	t.key_cb = record_key;
	feed(&t, s, sizeof(s) / sizeof(s[0]));
	CHECK_EQ(nkey_got, 2);
	CHECK(key_got[0][0] == KEY_LEFTMETA && key_got[0][1] == 1);
	CHECK(key_got[1][0] == KEY_LEFTMETA && key_got[1][1] == 0);
	/* Fingret: ned, och upp vid omläsningen efter SYN_DROPPED (ingen get_slots). */
	CHECK_EQ(ngot, 2);
	CHECK(got[0].type == PK_TOUCH_DOWN && got[0].x == 10 && got[0].y == 20);
}

static void test_evdev(void)
{
	struct pk_touch t;
	/* Goodix-liknande: 0..799 x 0..1279, men skärmen 400x640 så skalningen syns. */
	pk_touch_init(&t, (struct pk_touch_axis){ 0, 799, 400 }, (struct pk_touch_axis){ 0, 1279, 640 },
		      record, NULL);

	/* Inspelad ström: ett finger ned, flytt, andra fingret ned, första upp, andra upp. */
	static const struct input_event s[] = {
		EV(10, 1000, EV_ABS, ABS_MT_SLOT, 0),
		EV(10, 1000, EV_ABS, ABS_MT_TRACKING_ID, 7),
		EV(10, 1000, EV_ABS, ABS_MT_POSITION_X, 200),
		EV(10, 1000, EV_ABS, ABS_MT_POSITION_Y, 600),
		EV(10, 1000, EV_ABS, ABS_MT_TOUCH_MAJOR, 30), /* ignoreras */
		EV(10, 1000, EV_KEY, BTN_TOUCH, 1),           /* ignoreras */
		EV(10, 1000, EV_ABS, ABS_X, 200),             /* ignoreras */
		SYN(10, 1000),
		EV(10, 9000, EV_ABS, ABS_MT_POSITION_X, 210),
		SYN(10, 9000),
		EV(10, 17000, EV_ABS, ABS_MT_SLOT, 1),
		EV(10, 17000, EV_ABS, ABS_MT_TRACKING_ID, 8),
		EV(10, 17000, EV_ABS, ABS_MT_POSITION_X, 798),
		EV(10, 17000, EV_ABS, ABS_MT_POSITION_Y, 1279),
		SYN(10, 17000),
		EV(10, 25000, EV_ABS, ABS_MT_SLOT, 0),
		EV(10, 25000, EV_ABS, ABS_MT_TRACKING_ID, -1),
		SYN(10, 25000),
		EV(10, 33000, EV_ABS, ABS_MT_SLOT, 1),
		EV(10, 33000, EV_ABS, ABS_MT_TRACKING_ID, -1),
		EV(10, 33000, EV_KEY, BTN_TOUCH, 0),
		SYN(11, 0),
	};
	ngot = 0;
	feed(&t, s, sizeof(s) / sizeof(s[0]));
	CHECK_EQ(ngot, 5);
	CHECK(got[0].type == PK_TOUCH_DOWN && got[0].slot == 0);
	CHECK_EQ(got[0].x, 100);
	CHECK_EQ(got[0].y, 300);
	CHECK_EQ(got[0].t_us, 10001000);
	CHECK(got[1].type == PK_TOUCH_MOTION && got[1].slot == 0);
	CHECK_EQ(got[1].x, 105);
	CHECK_EQ(got[1].y, 300);
	CHECK_EQ(got[1].t_us, 10009000);
	CHECK(got[2].type == PK_TOUCH_DOWN && got[2].slot == 1);
	CHECK_EQ(got[2].x, 399);
	CHECK_EQ(got[2].y, 639);
	CHECK(got[3].type == PK_TOUCH_UP && got[3].slot == 0);
	CHECK_EQ(got[3].x, 105);
	CHECK(got[4].type == PK_TOUCH_UP && got[4].slot == 1);
	CHECK_EQ(got[4].t_us, 11000000);

	/* Ingen SYN_REPORT, inget ut. */
	static const struct input_event half[] = {
		EV(12, 0, EV_ABS, ABS_MT_SLOT, 0),
		EV(12, 0, EV_ABS, ABS_MT_TRACKING_ID, 9),
		EV(12, 0, EV_ABS, ABS_MT_POSITION_X, 0),
		EV(12, 0, EV_ABS, ABS_MT_POSITION_Y, 0),
	};
	ngot = 0;
	feed(&t, half, 4);
	CHECK_EQ(ngot, 0);
	static const struct input_event rest[] = { SYN(12, 500) };
	feed(&t, rest, 1);
	CHECK_EQ(ngot, 1);
	CHECK(got[0].type == PK_TOUCH_DOWN && got[0].x == 0 && got[0].y == 0);

	/*
	 * SYN_DROPPED: det trasiga paketet slängs och alla slots läses om. Under tappet lyftes
	 * slot 0 och ett nytt finger kom i slot 1.
	 */
	for (int i = 0; i < PK_TOUCH_SLOTS; i++)
		fake_id[i] = -1;
	fake_id[1] = 20, fake_x[1] = 400, fake_y[1] = 640;
	t.get_slots = fake_get_slots;
	static const struct input_event drop[] = {
		EV(13, 0, EV_ABS, ABS_MT_POSITION_X, 300), /* före tappet, i det trasiga paketet */
		EV(13, 0, EV_SYN, SYN_DROPPED, 0),
		EV(13, 0, EV_ABS, ABS_MT_POSITION_X, 777),
		SYN(13, 4000),
		EV(13, 8000, EV_ABS, ABS_MT_SLOT, 1),
		EV(13, 8000, EV_ABS, ABS_MT_POSITION_Y, 0),
		SYN(13, 8000),
	};
	ngot = 0;
	feed(&t, drop, 7);
	CHECK_EQ(ngot, 3);
	CHECK(got[0].type == PK_TOUCH_UP && got[0].slot == 0 && got[0].x == 0);
	CHECK_EQ(got[0].t_us, 13004000);
	CHECK(got[1].type == PK_TOUCH_DOWN && got[1].slot == 1);
	CHECK_EQ(got[1].x, 200);
	CHECK_EQ(got[1].y, 320);
	CHECK(got[2].type == PK_TOUCH_MOTION && got[2].slot == 1 && got[2].y == 0);

	/* Fingret i slot 1 lyftes och sattes ned igen under tappet (nytt id): UP och sen DOWN. */
	fake_id[1] = 21, fake_x[1] = 0, fake_y[1] = 0;
	static const struct input_event drop2[] = {
		EV(15, 0, EV_SYN, SYN_DROPPED, 0),
		SYN(15, 0),
	};
	ngot = 0;
	feed(&t, drop2, 2);
	CHECK_EQ(ngot, 2);
	CHECK(got[0].type == PK_TOUCH_UP && got[0].slot == 1);
	CHECK(got[1].type == PK_TOUCH_DOWN && got[1].slot == 1 && got[1].x == 0);

	/* Går slots inte att läsa: alla fingrar lyfts, så inget fastnar nere. */
	t.get_slots = NULL;
	ngot = 0;
	feed(&t, drop2, 2);
	CHECK_EQ(ngot, 1);
	CHECK(got[0].type == PK_TOUCH_UP && got[0].slot == 1);
	static const struct input_event again[] = {
		EV(16, 0, EV_ABS, ABS_MT_SLOT, 1),
		EV(16, 0, EV_ABS, ABS_MT_TRACKING_ID, 22),
		SYN(16, 0),
	};
	ngot = 0;
	feed(&t, again, 3);
	CHECK_EQ(ngot, 1);
	CHECK(got[0].type == PK_TOUCH_DOWN);

	/* Ned och upp i samma rapport ger inget; slot utanför intervallet ignoreras. */
	static const struct input_event odd[] = {
		EV(14, 0, EV_ABS, ABS_MT_SLOT, 3),
		EV(14, 0, EV_ABS, ABS_MT_TRACKING_ID, 10),
		EV(14, 0, EV_ABS, ABS_MT_TRACKING_ID, -1),
		EV(14, 0, EV_ABS, ABS_MT_SLOT, 99),
		EV(14, 0, EV_ABS, ABS_MT_TRACKING_ID, 11),
		SYN(14, 0),
	};
	ngot = 0;
	feed(&t, odd, 6);
	CHECK_EQ(ngot, 0);
}

static struct pk_touch_event tap(unsigned flags, struct pk_touch_axis ax, struct pk_touch_axis ay,
				 int raw_x, int raw_y)
{
	struct pk_touch t;
	pk_touch_init(&t, ax, ay, record, NULL);
	t.flags = flags;
	const struct input_event ev[] = {
		EV(1, 0, EV_ABS, ABS_MT_TRACKING_ID, 1),
		EV(1, 0, EV_ABS, ABS_MT_POSITION_X, raw_x),
		EV(1, 0, EV_ABS, ABS_MT_POSITION_Y, raw_y),
		SYN(1, 0),
	};
	ngot = 0;
	feed(&t, ev, 4);
	CHECK_EQ(ngot, 1);
	return got[0];
}

static void test_touch_flags(void)
{
	/* Skärm 800x1280. Utan swap: X 0..799 -> 800, Y 0..1279 -> 1280. */
	struct pk_touch_axis x = { 0, 799, 800 }, y = { 0, 1279, 1280 };
	struct pk_touch_event e = tap(0, x, y, 10, 20);
	CHECK(e.x == 10 && e.y == 20);
	e = tap(PK_TOUCH_INVERT_X, x, y, 10, 20);
	CHECK(e.x == 789 && e.y == 20);
	e = tap(PK_TOUCH_INVERT_Y, x, y, 10, 20);
	CHECK(e.x == 10 && e.y == 1259);
	e = tap(PK_TOUCH_INVERT_X | PK_TOUCH_INVERT_Y, x, y, 0, 0);
	CHECK(e.x == 799 && e.y == 1279);

	/*
	 * Liggande pekpanel på stående skärm: enhetens X 0..1279 längs skärmens höjd, Y 0..799
	 * längs bredden (så som pk_touch_open sätter px med swap).
	 */
	struct pk_touch_axis sx = { 0, 1279, 1280 }, sy = { 0, 799, 800 };
	e = tap(PK_TOUCH_SWAP_XY, sx, sy, 1000, 30);
	CHECK(e.x == 30 && e.y == 1000);
	e = tap(PK_TOUCH_SWAP_XY | PK_TOUCH_INVERT_X, sx, sy, 1000, 30);
	CHECK(e.x == 769 && e.y == 1000);
	e = tap(PK_TOUCH_SWAP_XY | PK_TOUCH_INVERT_Y, sx, sy, 1279, 799);
	CHECK(e.x == 799 && e.y == 0);
}

/* ---- tidslogg ---- */

static void test_timelog(void)
{
	char buf[1024] = { 0 };
	FILE *f = fmemopen(buf, sizeof(buf), "w");
	struct pk_timelog l;
	pk_timelog_init(&l, f);
	pk_timelog_input(&l, 1000000, 1, 2);
	pk_timelog_drawn(&l, 1002000);
	pk_timelog_input(&l, 1003000, 3, 4); /* kom efter ritningen: nästa bild */
	pk_timelog_flip(&l, 1016000);
	CHECK_EQ(l.n, 1);
	pk_timelog_drawn(&l, 1017000);
	pk_timelog_flip(&l, 1032000);
	CHECK_EQ(l.n, 0);
	fclose(f);
	CHECK(strstr(buf, "touch x=1 y=2 input=1000.000 drawn=1002.000 flip=1016.000 "
			  "input->drawn=2.000 input->flip=16.000 ms\n") == buf);
	CHECK(strstr(buf, "touch x=3 y=4 input=1003.000 drawn=1017.000 flip=1032.000 "
			  "input->drawn=14.000 input->flip=29.000 ms\n") != NULL);

	pk_timelog_init(&l, NULL); /* av */
	pk_timelog_input(&l, 1, 0, 0);
	CHECK_EQ(l.n, 0);
}

/* ---- loggbuffert ---- */

static int writes;
static char written[2 * PK_LOGBUF_SIZE];
static size_t written_len;

static int fail_errno;  /* nästa anrop misslyckas med detta errno */
static size_t fail_after; /* ...efter så här många byte (0 = direkt) */

static ssize_t fake_write(int fd, const void *buf, size_t n)
{
	(void)fd;
	writes++;
	if (fail_errno && !fail_after) {
		errno = fail_errno;
		if (fail_errno == EINTR)
			fail_errno = 0; /* en gång */
		return -1;
	}
	if (fail_errno && n > fail_after)
		n = fail_after;
	if (fail_errno)
		fail_after -= n;
	if (n > 100)
		n = 100; /* korta skrivningar: resten ska skrivas i nästa anrop */
	if (written_len + n <= sizeof(written)) {
		memcpy(written + written_len, buf, n);
		written_len += n;
	}
	return (ssize_t)n;
}

/* En krasch skriver det som låg i bufferten och dör av samma signal. */
static void crash_child(int sig)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/pekskal-krasch-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	unlink(path);
	FILE *out = fdopen(fd, "w+");
	pid_t pid = fork();
	if (pid == 0) {
		struct rlimit none = { 0, 0 };
		setrlimit(RLIMIT_CORE, &none);
		static struct pk_logbuf b;
		pk_logbuf_init(&b, fileno(out), NULL);
		FILE *f = pk_logbuf_file(&b);
		pk_logbuf_on_crash(&b, NULL);
		fprintf(f, "före krasch\n");
		fprintf(f, "kraschmeddelandet\n");
		if (sig == SIGABRT)
			abort();
		raise(sig);
		_exit(0);
	}
	int st = 0;
	CHECK_EQ(waitpid(pid, &st, 0), pid);
	CHECK(WIFSIGNALED(st));
	CHECK_EQ(WTERMSIG(st), sig);
	char got[128] = { 0 };
	rewind(out);
	CHECK(fread(got, 1, sizeof(got) - 1, out) > 0);
	CHECK(strcmp(got, "före krasch\nkraschmeddelandet\n") == 0);
	fclose(out);
}

static void test_logbuf(void)
{
	static struct pk_logbuf b;
	pk_logbuf_init(&b, 7, fake_write);
	FILE *f = pk_logbuf_file(&b);
	CHECK(f != NULL);
	CHECK_EQ(pk_logbuf_wait(&b, 1000000, 0), -1); /* tomt */

	/* Tryckvägen: input, ritning, flip, många gånger. Inget skrivs. */
	struct pk_timelog l;
	pk_timelog_init(&l, f);
	uint64_t t = 1000000;
	for (int i = 0; i < 50; i++, t += 16000) {
		pk_timelog_input(&l, t, i, i);
		pk_timelog_drawn(&l, t + 2000);
		pk_timelog_flip(&l, t + 10000);
	}
	fprintf(f, "loop: rad\n");
	CHECK_EQ(writes, 0);
	CHECK_EQ(pk_logbuf_wait(&b, t, 0), 0); /* aldrig skrivet: direkt när loopen är ledig */

	/* Ledig: allt i en omgång, i ordning. */
	pk_logbuf_flush(&b, t);
	CHECK(writes > 0);
	CHECK_EQ(b.len, 0);
	CHECK(written_len > 0 && strncmp(written, "touch x=0 y=0 ", 14) == 0);
	CHECK(written_len > 10 && memcmp(written + written_len - 10, "loop: rad\n", 10) == 0);

	/* Ett tryck nyss: vänta 200 ms efter det, även när 5 s har gått. */
	pk_logbuf_add(&b, "q\n", 2);
	CHECK_EQ(pk_logbuf_wait(&b, t + PK_LOGBUF_PERIOD_US, t + PK_LOGBUF_PERIOD_US - 50000),
		 PK_LOGBUF_QUIET_US - 50000);
	CHECK_EQ(pk_logbuf_wait(&b, t + PK_LOGBUF_PERIOD_US + 150000, t + PK_LOGBUF_PERIOD_US - 50000), 0);
	b.len -= 2;

	/* Batchning: nästa rad väntar 5 s efter skrivningen. */
	int w = writes;
	fprintf(f, "en till\n");
	CHECK_EQ(pk_logbuf_wait(&b, t + 1000000, 0), PK_LOGBUF_PERIOD_US - 1000000);
	CHECK_EQ(pk_logbuf_wait(&b, t + PK_LOGBUF_PERIOD_US, 0), 0);
	CHECK_EQ(writes, w);
	pk_logbuf_flush(&b, t + PK_LOGBUF_PERIOD_US);
	CHECK_EQ(writes, w + 1);
	pk_logbuf_flush(&b, t + PK_LOGBUF_PERIOD_US); /* inget kvar: ingen skrivning */
	CHECK_EQ(writes, w + 1);

	/* Full buffert: de äldsta raderna slängs och räknas, de nyaste finns kvar hela. */
	written_len = 0;
	int lines = PK_LOGBUF_SIZE / 16 + 10; /* 16 byte per rad */
	for (int i = 0; i < lines; i++)
		fprintf(f, "rad %011d\n", i);
	CHECK_EQ(writes, w + 1);
	CHECK(b.len <= PK_LOGBUF_SIZE);
	CHECK_EQ(b.dropped, 10);
	pk_logbuf_flush(&b, t + 2 * PK_LOGBUF_PERIOD_US);
	written[written_len] = 0;
	CHECK(strncmp(written, "logg: 10 rader slängda", 22) == 0);
	CHECK(strstr(written, "\nrad 00000000010\n") != NULL);
	CHECK(strstr(written, "rad 00000000009") == NULL);
	CHECK_EQ(b.dropped, 0);

	/* En halv rad som slängs räknas också. */
	pk_logbuf_add(&b, "utan slut", 9);
	char big[PK_LOGBUF_SIZE];
	memset(big, 'x', sizeof(big));
	big[sizeof(big) - 1] = '\n';
	pk_logbuf_add(&b, big, sizeof(big));
	CHECK_EQ(b.dropped, 1);
	CHECK_EQ(b.len, PK_LOGBUF_SIZE);
	fclose(f);

	/* En ensam skrivning större än bufferten: de gamla raderna och början av den nya räknas. */
	pk_logbuf_init(&b, 7, fake_write);
	pk_logbuf_add(&b, "gammal\n", 7);
	static char huge[PK_LOGBUF_SIZE + 100];
	memset(huge, 'y', sizeof(huge));
	huge[10] = '\n'; /* en hel rad i början som inte ryms */
	huge[sizeof(huge) - 1] = '\n';
	pk_logbuf_add(&b, huge, sizeof(huge));
	CHECK_EQ(b.len, PK_LOGBUF_SIZE);
	CHECK_EQ(b.dropped, 3); /* gammal, raden i början, och den halva raden som kapades */

		/* EINTR: försöks igen, allt kommer ut. */
	pk_logbuf_init(&b, 7, fake_write);
	written_len = 0;
	pk_logbuf_add(&b, "a\nb\n", 4);
	fail_errno = EINTR;
	fail_after = 0;
	pk_logbuf_flush(&b, 1);
	CHECK_EQ(written_len, 4);
	CHECK_EQ(b.len, 0);

	/* EAGAIN efter 2 byte: resten ligger kvar och kommer ut nästa gång. */
	written_len = 0;
	pk_logbuf_add(&b, "ett\ntva\n", 8);
	fail_errno = EAGAIN;
	fail_after = 2;
	pk_logbuf_flush(&b, 2);
	CHECK_EQ(written_len, 2);
	CHECK_EQ(b.len, 6);
	CHECK_EQ(b.dropped, 0);
	fail_errno = 0;
	pk_logbuf_flush(&b, 3);
	CHECK_EQ(written_len, 8);
	CHECK(memcmp(written, "ett\ntva\n", 8) == 0);

	/* Annat fel: raderna slängs men räknas, och nästa skrivning säger det. */
	written_len = 0;
	pk_logbuf_add(&b, "x\ny\nz", 5);
	fail_errno = EIO;
	fail_after = 0;
	pk_logbuf_flush(&b, 4);
	CHECK_EQ(b.len, 0);
	CHECK_EQ(b.dropped, 3);
	fail_errno = 0;
	pk_logbuf_flush(&b, 5);
	written[written_len] = 0;
	CHECK(strncmp(written, "logg: 3 rader slängda", 21) == 0);
}

/* ---- loop ---- */

static int hits;
static void on_pipe(void *data, int fd, short revents)
{
	struct pk_loop *l = data;
	(void)revents;
	char c;
	if (read(fd, &c, 1) == 1)
		hits++;
	pk_loop_remove(l, fd);
	l->quit = true;
}

static int prepared;
static bool skip;
static void on_prepare(void *data)
{
	struct pk_loop *l = data;
	prepared++;
	if (l) {
		l->wake_ms = 20;
		uint64_t t = pk_now_us();
		usleep(2000); /* ett långsamt varv */
		if (skip)
			l->skip_us += pk_now_us() - t;
	}
}

static void test_loop(void)
{
	int p[2];
	CHECK_EQ(pipe(p), 0);
	struct pk_loop l;
	pk_loop_init(&l);
	pk_loop_set_prepare(&l, on_prepare, NULL);
	CHECK_EQ(pk_loop_add(&l, p[0], on_pipe, &l), 0);
	CHECK_EQ(pk_loop_once(&l, 0), 0); /* inget att läsa */
	CHECK_EQ(hits, 0);
	CHECK_EQ(write(p[1], "x", 1), 1);
	CHECK_EQ(pk_loop_run(&l), 0);
	CHECK_EQ(hits, 1);
	CHECK_EQ(prepared, 2);
	CHECK_EQ(l.n, 0);
	for (int i = 0; i < PK_LOOP_MAX_FDS; i++)
		pk_loop_add(&l, p[0], on_pipe, &l);
	CHECK_EQ(pk_loop_add(&l, p[0], on_pipe, &l), -1);
	close(p[0]);
	close(p[1]);

	/* pending: läsbar fd syns utan att något läses. */
	CHECK_EQ(pipe(p), 0);
	pk_loop_init(&l);
	pk_loop_add(&l, p[0], on_pipe, &l);
	CHECK(!pk_loop_pending(&l));
	CHECK_EQ(write(p[1], "x", 1), 1);
	CHECK(pk_loop_pending(&l));
	CHECK(pk_loop_pending(&l));
	close(p[0]);
	close(p[1]);

	/* prepare kortar poll (wake_ms), och tiden från poll-retur till nästa poll mäts. */
	pk_loop_init(&l);
	pk_loop_set_prepare(&l, on_prepare, &l);
	uint64_t t0 = pk_now_us();
	CHECK_EQ(pk_loop_once(&l, -1), 0); /* inga fd:er: hade väntat för evigt */
	CHECK(pk_now_us() - t0 >= 20000);
	CHECK_EQ(l.busy_max_us, 0); /* första varvet: ingen poll-retur före */
	CHECK_EQ(pk_loop_once(&l, -1), 0);
	CHECK(l.busy_max_us >= 2000 && l.busy_max_us < 1000000);
	/* Det prepare säger åt loopen att inte räkna (loggskrivningen) syns inte i varvet. */
	skip = true;
	l.busy_max_us = 0;
	CHECK_EQ(pk_loop_once(&l, -1), 0);
	CHECK_EQ(pk_loop_once(&l, -1), 0);
	CHECK(l.busy_max_us < 1500);
}

/*
 * Skalets loop med falsk klocka: en tråd, kopian (c us) körs när commit kommer, målningen
 * (p us + 0..pj) när fönstret öppnar eller direkt inom det, och flippen landar vid första vblank
 * efter målningen. Klienten committar var 16 667:e us med fasen ph efter en vblank. Räknar
 * flippar, missade (flip efter målets vblank) och commits som skrivits över innan de visats,
 * efter de första 64 (fönstret ställer in sig).
 */
struct rp_sim {
	int flips, missed, overwritten, commits;
	int64_t window_us;
};

static struct rp_sim rp_sim(int c, int p, int pj, int ph, int n)
{
	const uint64_t T = PK_REPAINT_PERIOD_US, v0 = 1000000;
	struct pk_repaint r;
	pk_repaint_init(&r, PK_REPAINT_AUTO, NULL);
	struct rp_sim o = { 0 };
	uint64_t t = v0, next = v0 + (uint64_t)ph, timer = 0, flip_at = 0, tg = 0;
	int pend = 0, warm = 64;
	unsigned seed = 1;
	pk_repaint_flip(&r, v0);
	while (o.commits < n + warm) {
		uint64_t ev = next;
		if (flip_at && flip_at < ev)
			ev = flip_at;
		if (timer && timer < ev)
			ev = timer;
		if (ev > t)
			t = ev;
		if (flip_at && flip_at <= t) {
			pk_repaint_flip(&r, flip_at);
			if (o.commits > warm) {
				o.flips++;
				o.missed += flip_at > tg;
			}
			flip_at = 0;
		}
		bool due = timer && timer <= t;
		if (due)
			timer = 0;
		if (next <= t) {
			t += c;
			pk_repaint_commit(&r, t, c);
			if (pend && o.commits > warm)
				o.overwritten++;
			pend = 1;
			o.commits++;
			next += T;
		}
		if (pend && !flip_at) {
			int64_t w = due ? 0 : pk_repaint_delay(&r, t);
			if (w > 0) {
				timer = t + w;
			} else {
				timer = 0;
				pk_repaint_painted(&r, t);
				tg = r.target;
				seed = seed * 1103515245 + 12345;
				int took = p + (pj ? (int)(seed >> 16) % pj : 0);
				t += took;
				pk_repaint_paint_time(&r, took);
				flip_at = v0 + ((t - v0) / T + 1) * T;
				pend = 0;
			}
		}
	}
	o.window_us = r.window_us;
	return o;
}

/* En klient som committar 60 gånger/s får 60 flippar/s, vilken fas den än har (plattan med
 * RetroArch NES skala=2: kopian 1,8 ms, målningen 2,8–3,8 ms). */
static void test_repaint_phase(void)
{
	int worst = 0, worst_ph = 0;
	for (int ph = 0; ph < PK_REPAINT_PERIOD_US; ph += 250) {
		struct rp_sim o = rp_sim(1800, 2800, 1000, ph, 600);
		int lost = o.missed + o.overwritten + (o.commits - 64 - 1 - o.flips);
		if (lost > worst) {
			worst = lost;
			worst_ph = ph;
		}
		/* Fönstret räknar med kopian: p90 av målning + kopia, plus 1 ms. */
		CHECK(o.window_us >= 1800 + 3500 + 1000);
	}
	if (worst)
		printf("repaint: fas %d us: %d bildrutor förlorade\n", worst_ph, worst);
	CHECK_EQ(worst, 0);
	/* Utan klient räknas ingen kopia: hemmet får sitt golv. */
	struct pk_repaint r;
	pk_repaint_init(&r, PK_REPAINT_AUTO, NULL);
	pk_repaint_paint_time(&r, 1000);
	CHECK_EQ(r.window_us, PK_REPAINT_MIN_US);
}

static void test_repaint(void)
{
	struct pk_repaint r;
	pk_repaint_init(&r, 6, NULL);
	const uint64_t t0 = 1000000, p = PK_REPAINT_PERIOD_US;
	CHECK_EQ(pk_repaint_delay(&r, t0), 0); /* ingen flip än: måla direkt */
	pk_repaint_flip(&r, t0);
	/* 1 ms efter vblank: vänta till 6 ms före nästa. */
	CHECK_EQ(pk_repaint_delay(&r, t0 + 1000), p - 6000 - 1000);
	/* Redan inom fönstret: direkt, som utan fönster (aldrig senare än förr). */
	CHECK_EQ(pk_repaint_delay(&r, t0 + p - 5000), 0);
	CHECK_EQ(pk_repaint_delay(&r, t0 + p - 6000), 0);
	/* Långt efter (vila): fasen räknas fram. */
	CHECK_EQ(pk_repaint_delay(&r, t0 + 10 * p + 1000), p - 6000 - 1000);
	/* Den som väntar och den som målar direkt siktar på samma vblank. */
	pk_repaint_painted(&r, t0 + 1000 + (p - 7000));
	CHECK_EQ(r.target, t0 + p);
	pk_repaint_painted(&r, t0 + 1000);
	CHECK_EQ(r.target, t0 + p);

	/* Statistik: en missad av 100. */
	char *buf = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	pk_repaint_init(&r, 6, f);
	uint64_t t = t0;
	pk_repaint_flip(&r, t);
	for (int i = 0; i < 100; i++) {
		pk_repaint_painted(&r, t + 1000);
		pk_repaint_paint_time(&r, i == 10 ? 5000 : 2000);
		t += i == 50 ? 2 * p : p; /* en flip landar en bildruta för sent */
		pk_repaint_flip(&r, t);
	}
	fflush(f);
	CHECK(buf && strstr(buf, "repaint: 1 av 100 bildrutor missade"));
	/* 99 bildrutor på 100 perioder (en kom sent), målningen 2 ms utom en på 5 ms. */
	CHECK(buf && strstr(buf, "59.4 bilder/s, målning snitt 2.03 ms, längst 5.00 ms"));
	fclose(f);
	free(buf);

	/* Commit-statistiken: var i perioden, överskrivna, under flip, commit → flip och sen start. */
	buf = NULL;
	f = open_memstream(&buf, &len);
	pk_repaint_init(&r, 6, f);
	t = t0;
	pk_repaint_flip(&r, t);
	for (int i = 0; i < 100; i++) {
		pk_repaint_commit(&r, t + 2000, 500); /* 14,7 ms före vblank */
		if (i == 5)
			pk_repaint_commit(&r, t + 3000, 500); /* skriver över den förra */
		CHECK(pk_repaint_delay(&r, t + 3000) > 0);
		pk_repaint_painted(&r, t + p - 6000 + (i == 7 ? 2000 : 0)); /* en startar 2 ms sent */
		pk_repaint_paint_time(&r, 2000);
		if (i == 9)
			pk_repaint_commit(&r, t + p - 1000, 500); /* under flippen, 1 ms före vblank; skrivs över */
		t += p;
		pk_repaint_flip(&r, t);
	}
	fflush(f);
	CHECK(buf && strstr(buf, "repaint: 102 commits, 2 överskrivna, 1 under flip, "
				 "före vblank 0–4/4–8/8–12/12– ms: 1/0/0/101; "
				 "commit→flip snitt 14.66 ms, längst 14.67 ms; "
				 "start efter fönstret snitt 0.02 ms, längst 2.00 ms"));
	fclose(f);
	free(buf);

	/* Perioden följer flipparna (50 Hz). */
	pk_repaint_init(&r, 6, NULL);
	for (t = t0; t < t0 + 200 * 20000; t += 20000)
		pk_repaint_flip(&r, t);
	CHECK(r.period_us > 19900 && r.period_us < 20100);

	/* --repaint-ms 0: alltid direkt. */
	pk_repaint_init(&r, 0, NULL);
	pk_repaint_flip(&r, t0);
	CHECK_EQ(pk_repaint_delay(&r, t0 + 1000), 0);
	/* Fast fönster rörs inte av målningstiden. */
	pk_repaint_init(&r, 6, NULL);
	pk_repaint_paint_time(&r, 9000);
	CHECK_EQ(r.window_us, 6000);

	/* Anpassat: 6 ms tills något målats, sedan p90 + 1 ms inom 4..12 ms. */
	pk_repaint_init(&r, PK_REPAINT_AUTO, NULL);
	CHECK_EQ(r.window_us, PK_REPAINT_DEFAULT_MS * 1000);
	pk_repaint_paint_time(&r, 1000);
	CHECK_EQ(r.window_us, 4000); /* golvet */
	/* Helskärmsappen: 7,6 ms per målning ger 8,6 ms, och målningen startar i tid. */
	for (int i = 0; i < PK_REPAINT_HIST; i++)
		pk_repaint_paint_time(&r, 7600);
	CHECK_EQ(r.window_us, 8600);
	pk_repaint_flip(&r, t0);
	CHECK_EQ(pk_repaint_delay(&r, t0 + 1000), p - 8600 - 1000);
	/* p90: tre långa av 32 räknas inte, fyra gör det. */
	for (int i = 0; i < PK_REPAINT_HIST; i++)
		pk_repaint_paint_time(&r, i >= PK_REPAINT_HIST - 3 ? 10000 : 2000);
	CHECK_EQ(r.window_us, 4000);
	pk_repaint_paint_time(&r, 10000); /* skriver över den äldsta, en kort */
	CHECK_EQ(r.window_us, 11000);
	/* Taket. */
	for (int i = 0; i < PK_REPAINT_HIST; i++)
		pk_repaint_paint_time(&r, 30000);
	CHECK_EQ(r.window_us, 12000);
	/* Gamla långa målningar glöms: bara de 32 senaste räknas. */
	for (int i = 0; i < PK_REPAINT_HIST; i++)
		pk_repaint_paint_time(&r, 3500);
	CHECK_EQ(r.window_us, 4500);
	/* Statistikraden säger fönstret och att det är anpassat. */
	buf = NULL;
	f = open_memstream(&buf, &len);
	pk_repaint_init(&r, PK_REPAINT_AUTO, f);
	t = t0;
	pk_repaint_flip(&r, t);
	for (int i = 0; i < 100; i++) {
		pk_repaint_painted(&r, t + 1000);
		pk_repaint_paint_time(&r, 7600);
		t += p;
		pk_repaint_flip(&r, t);
	}
	fflush(f);
	CHECK(buf && strstr(buf, "fönster 8.6 ms anpassat"));
	fclose(f);
	free(buf);
}

/* Minsta PNG-läsaren: egna CRC32 och Adler32 (bit för bit), bara okomprimerade block. */
static uint32_t ref_crc(const unsigned char *p, size_t n)
{
	uint32_t c = 0xffffffff;
	for (size_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++)
			c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
	}
	return ~c;
}

static uint32_t be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Läs filen: 0 om allt stämmer, pixlarna (0xrrggbb) i px. Annars raden där det föll. */
static int read_png(const unsigned char *f, size_t len, int *w, int *h, uint32_t *px, size_t max_px)
{
	static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	if (len < 8 || memcmp(f, sig, 8))
		return __LINE__;
	static unsigned char z[4 << 20];
	size_t zn = 0, off = 8;
	bool ihdr = false, iend = false;
	while (off + 12 <= len && !iend) {
		uint32_t n = be32(f + off);
		if (off + 12 + n > len || be32(f + off + 8 + n) != ref_crc(f + off + 4, 4 + n))
			return __LINE__;
		const unsigned char *type = f + off + 4, *d = f + off + 8;
		if (!memcmp(type, "IHDR", 4)) {
			if (n != 13 || d[8] != 8 || d[9] != 2 || d[10] || d[11] || d[12])
				return __LINE__;
			*w = (int)be32(d);
			*h = (int)be32(d + 4);
			ihdr = true;
		} else if (!memcmp(type, "IDAT", 4)) {
			if (zn + n > sizeof(z))
				return __LINE__;
			memcpy(z + zn, d, n);
			zn += n;
		} else if (!memcmp(type, "IEND", 4)) {
			iend = true;
		}
		off += 12 + n;
	}
	if (!ihdr || !iend || off != len || zn < 6 || (z[0] * 256 + z[1]) % 31 || (z[0] & 0x0f) != 8)
		return __LINE__;
	size_t stride = 1 + 3 * (size_t)*w, raw = stride * *h;
	if ((size_t)*w * *h > max_px)
		return __LINE__;
	static unsigned char r[4 << 20];
	size_t rn = 0, zo = 2;
	for (bool last = false; !last;) {
		if (zo + 5 > zn || (z[zo] & 6))
			return __LINE__; /* bara stored */
		last = z[zo] & 1;
		unsigned bl = z[zo + 1] | z[zo + 2] << 8, nl = z[zo + 3] | z[zo + 4] << 8;
		if ((bl ^ 0xffff) != nl || zo + 5 + bl > zn || rn + bl > sizeof(r))
			return __LINE__;
		memcpy(r + rn, z + zo + 5, bl);
		rn += bl;
		zo += 5 + bl;
	}
	uint32_t a = 1, b = 0;
	for (size_t i = 0; i < rn; i++) {
		a = (a + r[i]) % 65521;
		b = (b + a) % 65521;
	}
	if (rn != raw || zo + 4 != zn || be32(z + zo) != (b << 16 | a))
		return __LINE__;
	for (int y = 0; y < *h; y++) {
		const unsigned char *row = r + y * stride;
		if (row[0])
			return __LINE__;
		for (int x = 0; x < *w; x++)
			px[y * *w + x] = (uint32_t)row[1 + 3 * x] << 16 | row[2 + 3 * x] << 8 | row[3 + 3 * x];
	}
	return 0;
}

static void png_roundtrip(int w, int h)
{
	struct pk_fb fb = { calloc((size_t)w * h, 4), w, h, w };
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			*pk_fb_at(&fb, x, y) = 0xff000000 | ((uint32_t)(x * 7 + y) << 8 ^ (uint32_t)(y * 13) << 16 ^ x);
	char path[] = "/tmp/pk-png-XXXXXX";
	const char *tmp = getenv("TMPDIR");
	char tpath[256];
	snprintf(tpath, sizeof(tpath), "%s/pk-png-XXXXXX", tmp ? tmp : "/tmp");
	int fd = mkstemp(tmp ? tpath : path);
	CHECK(fd >= 0);
	CHECK_EQ(pk_png_write(fd, &fb), 0);
	off_t len = lseek(fd, 0, SEEK_END);
	CHECK_EQ(len, (long long)pk_png_size(w, h));
	unsigned char *buf = malloc(len);
	CHECK_EQ(pread(fd, buf, len, 0), len);
	close(fd);
	unlink(tmp ? tpath : path);
	uint32_t *px = malloc((size_t)w * h * 4);
	int rw = 0, rh = 0;
	int bad = read_png(buf, len, &rw, &rh, px, (size_t)w * h);
	if (bad)
		fprintf(stderr, "png %dx%d: läsaren föll på rad %d\n", w, h, bad);
	CHECK_EQ(bad, 0);
	CHECK_EQ(rw, w);
	CHECK_EQ(rh, h);
	int diff = 0;
	for (int i = 0; !bad && i < w * h; i++)
		diff += px[i] != (fb.px[i] & 0xffffff);
	CHECK_EQ(diff, 0);
	free(px);
	free(buf);
	free(fb.px);
}

static void test_png(void)
{
	CHECK_EQ(pk_crc32(0, "123456789", 9), 0xcbf43926);
	CHECK_EQ(pk_adler32(1, "Wikipedia", 9), 0x11e60398);
	/* En pixel, ett block som precis fylls (21845 * 3 + 1 = 65536 byte rad: två block), skärmen. */
	png_roundtrip(1, 1);
	png_roundtrip(21845, 1);
	png_roundtrip(3, 21845);
	png_roundtrip(800, 1280);
	/* Skrivfel syns. */
	struct pk_fb fb = { (uint32_t[4]){ 0 }, 2, 2, 2 };
	int p[2];
	CHECK_EQ(pipe(p), 0);
	close(p[0]);
	signal(SIGPIPE, SIG_IGN);
	CHECK_EQ(pk_png_write(p[1], &fb), -1);
	CHECK_EQ(errno, EPIPE);
	close(p[1]);
	signal(SIGPIPE, SIG_DFL);
	fb.w = PK_PNG_MAX_W + 1;
	CHECK_EQ(pk_png_write(1, &fb), -1);
}

/* uclamp_min på den egna tråden. Utan CONFIG_UCLAMP_TASK (ENOSYS) eller rätt (EPERM) prövas inget. */
static void test_uclamp(void)
{
	int was = pk_prio_uclamp_get();
	int ret = pk_prio_uclamp(PK_PRIO_UCLAMP_MIN, NULL);
	if (ret) {
		printf("uclamp: %s, prövas inte\n", strerror(-ret));
		return;
	}
	CHECK_EQ(pk_prio_uclamp_get(), PK_PRIO_UCLAMP_MIN);
	CHECK_EQ(pk_prio_uclamp(0, NULL), 0);
	CHECK_EQ(pk_prio_uclamp_get(), 0);
	/* Fel loggas en gång: utanför 0..1024 är EINVAL. */
	char *buf = NULL;
	size_t len = 0;
	FILE *log = open_memstream(&buf, &len);
	CHECK_EQ(pk_prio_uclamp(1025, log), -EINVAL);
	CHECK_EQ(pk_prio_uclamp(2000, log), -EINVAL);
	fclose(log);
	CHECK(strstr(buf, "uclamp_min 1025"));
	CHECK(!strstr(buf, "uclamp_min 2000"));
	free(buf);
	if (was >= 0)
		pk_prio_uclamp(was, NULL);
}

static void test_orient_parse(void)
{
	double m[9];
	CHECK_EQ(pk_orient_parse_matrix("0, 1, 0; -1, 0, 0; 0, 0, 1", m), 0);
	CHECK(m[0] == 0 && m[1] == 1 && m[3] == -1 && m[8] == 1);
	CHECK_EQ(pk_orient_parse_matrix("1, 0, 0; 0, 1, 0; 0, 0, -1\n", m), 0);
	CHECK(m[8] == -1);
	CHECK_EQ(pk_orient_parse_matrix("1, 2, 3", m), -1);
	CHECK_EQ(pk_orient_parse_matrix("1, 0, 0; 0, 1, 0; 0, 0, 1; 7", m), -1);
	/* Rättat värde: x' = y, y' = -x. */
	struct pk_orient o;
	pk_orient_init(&o, NULL, NULL, NULL);
	CHECK_EQ(pk_orient_parse_matrix("0, 1, 0; -1, 0, 0; 0, 0, 1", o.mount), 0);
	double v[3];
	pk_orient_mount(&o, (double[3]){ 2, 5, 7 }, v);
	CHECK(v[0] == 5 && v[1] == -2 && v[2] == 7);

	char f[32];
	CHECK_EQ(pk_orient_pick_freq("1.562000 3.125000 6.250000 12.500000\n", 4, f, sizeof(f)), 0);
	CHECK(!strcmp(f, "6.250000"));
	CHECK_EQ(pk_orient_pick_freq("12.5 6.25 25", 4, f, sizeof(f)), 0);
	CHECK(!strcmp(f, "6.25"));
	CHECK_EQ(pk_orient_pick_freq("0.5 1", 4, f, sizeof(f)), 0); /* inget räcker: den högsta */
	CHECK(!strcmp(f, "1"));
	CHECK_EQ(pk_orient_pick_freq("4", 4, f, sizeof(f)), 0);
	CHECK(!strcmp(f, "4"));
	CHECK_EQ(pk_orient_pick_freq(" \n", 4, f, sizeof(f)), -1);
}

/* Vinkeln deg i skärmens plan (0 = stående, 90 = liggande läge 1), lutad tilt grader från plant. */
static bool at(struct pk_orient *o, double deg, double tilt, uint64_t ms)
{
	double r = deg * M_PI / 180, t = tilt * M_PI / 180;
	/* Plattans konvention: upprätt stående ger y < 0. */
	return pk_orient_decide(o, 9.8 * sin(t) * sin(r), -9.8 * sin(t) * cos(r), 9.8 * cos(t), ms * 1000);
}

static void test_orient_decide(void)
{
	struct pk_orient o;
	pk_orient_init(&o, NULL, NULL, NULL);
	CHECK_EQ(pk_orient_get(&o), 0);
	CHECK(!at(&o, 0, 90, 0));
	/* Liggande: först när läget hållit i 500 ms. */
	CHECK(!at(&o, 90, 90, 1000));
	CHECK(!at(&o, 90, 90, 1250));
	CHECK(at(&o, 90, 90, 1500));
	CHECK_EQ(pk_orient_get(&o), 1);
	CHECK(!at(&o, 90, 90, 2000));
	/* Hysteres: tillbaka mot stående räcker inte 15° från stående (75° från liggande). */
	CHECK(!at(&o, 15, 90, 3000));
	CHECK(!at(&o, 15, 90, 9000));
	CHECK_EQ(pk_orient_get(&o), 1);
	CHECK(!at(&o, 9, 90, 10000));
	CHECK(at(&o, 9, 90, 10500)); /* 81° från liggande */
	CHECK_EQ(pk_orient_get(&o), 0);
	/* 75° från stående är fortfarande stående, 81° blir liggande; åt andra hållet läge 3. */
	CHECK(!at(&o, -75, 90, 11000));
	CHECK(!at(&o, -75, 90, 12000));
	CHECK(!at(&o, -81, 90, 13000));
	CHECK(at(&o, -81, 90, 13500));
	CHECK_EQ(pk_orient_get(&o), 3);
	/* Ett avbrott börjar om väntan. */
	CHECK(!at(&o, 180, 90, 14000));
	CHECK(!at(&o, 270, 90, 14300));
	CHECK(!at(&o, 180, 90, 14400));
	CHECK(!at(&o, 180, 90, 14800));
	CHECK(at(&o, 180, 90, 14900));
	CHECK_EQ(pk_orient_get(&o), 2);
	/* Nästan plant: inget räknas, inte heller som början på en väntan. */
	CHECK(!at(&o, 0, 20, 15000));
	CHECK(!at(&o, 0, 20, 16000));
	CHECK(!at(&o, 0, 60, 16100));
	CHECK(!at(&o, 0, 60, 16500));
	CHECK(at(&o, 0, 60, 16600));
	CHECK_EQ(pk_orient_get(&o), 0);
	/* Låst: läget står, sensorn räknar vidare under; upplåst börjar den från det låsta. */
	CHECK_EQ(pk_orient_set_lock(&o, 1), 0);
	CHECK_EQ(pk_orient_get(&o), 1);
	CHECK(!at(&o, 180, 90, 17000));
	CHECK(!at(&o, 180, 90, 18000));
	CHECK_EQ(pk_orient_get(&o), 1);
	CHECK_EQ(pk_orient_set_lock(&o, -1), 0);
	CHECK_EQ(pk_orient_get(&o), 1);
	CHECK_EQ(pk_orient_set_lock(&o, 4), -1);
}

static void put(const char *dir, const char *name, const char *text)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "w");
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

static void get(const char *dir, const char *name, char *out, size_t size)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "r");
	out[0] = 0;
	if (f && fgets(out, (int)size, f))
		out[strcspn(out, "\n")] = 0;
	if (f)
		fclose(f);
}

/* Sensorn i en falsk sysfs: mount_matrix, frekvensen, läsning bara när den är aktiv, låset sparat. */
static void test_orient_sysfs(void)
{
	char root[128], dev[160], other[160], lock[160], buf[64];
	const char *t = getenv("TMPDIR");
	snprintf(root, sizeof(root), "%s/pk-iio-XXXXXX", t && strlen(t) < 60 ? t : "/tmp");
	if (!mkdtemp(root)) {
		CHECK(!"mkdtemp");
		return;
	}
	snprintf(other, sizeof(other), "%s/iio:device0", root); /* ingen accelerometer */
	snprintf(dev, sizeof(dev), "%s/iio:device1", root);
	snprintf(lock, sizeof(lock), "%s/lib/rotation", root);
	mkdir(other, 0755);
	mkdir(dev, 0755);
	put(other, "in_temp_raw", "20\n");
	/* Sensorn sitter vriden: x' = -y, y' = x. */
	put(dev, "in_accel_mount_matrix", "0, -1, 0; 1, 0, 0; 0, 0, 1\n");
	put(dev, "in_accel_sampling_frequency", "12.500000\n");
	put(dev, "in_accel_sampling_frequency_available", "1.562000 3.125000 6.250000 12.500000 25.000000\n");
	put(dev, "in_accel_x_raw", "0\n");
	put(dev, "in_accel_y_raw", "-1000\n"); /* x' = 1000: liggande, läge 1 */
	put(dev, "in_accel_z_raw", "50\n");

	struct pk_orient o;
	pk_orient_init(&o, root, lock, NULL);
	CHECK(!strcmp(o.dir, dev));
	CHECK(o.mount[1] == -1 && o.mount[3] == 1);
	CHECK_EQ(o.lock, -1);
	/* Skärmen av: ingen läsning, frekvensen orörd. */
	pk_orient_set_active(&o, false, 1000);
	CHECK_EQ(pk_orient_deadline(&o), 0);
	CHECK(!pk_orient_tick(&o, 2000000));
	get(dev, "in_accel_sampling_frequency", buf, sizeof(buf));
	CHECK(!strcmp(buf, "12.500000"));
	/* På: lägsta frekvens som räcker för 4 Hz, läsning direkt och sedan var 250 ms. */
	pk_orient_set_active(&o, true, 3000000);
	get(dev, "in_accel_sampling_frequency", buf, sizeof(buf));
	CHECK(!strcmp(buf, "6.250000"));
	CHECK_EQ(pk_orient_deadline(&o), 3000000);
	CHECK(!pk_orient_tick(&o, 3000000));
	CHECK_EQ(pk_orient_deadline(&o), 3000000 + PK_ORIENT_POLL_US);
	CHECK(!pk_orient_tick(&o, 3100000)); /* inte dags */
	CHECK(!pk_orient_tick(&o, 3250000));
	CHECK(pk_orient_tick(&o, 3500000));
	CHECK_EQ(pk_orient_get(&o), 1);
	/* Låst: ingen läsning, och låset sparas. */
	CHECK_EQ(pk_orient_set_lock(&o, 2), 0);
	CHECK_EQ(pk_orient_deadline(&o), 0);
	pk_orient_set_active(&o, true, 4000000);
	CHECK_EQ(pk_orient_deadline(&o), 0);
	get(root, "lib/rotation", buf, sizeof(buf));
	CHECK(!strcmp(buf, "180"));
	/* Frekvensen tillbaka vid avslut. */
	pk_orient_finish(&o);
	get(dev, "in_accel_sampling_frequency", buf, sizeof(buf));
	CHECK(!strcmp(buf, "12.500000"));
	/* Låset läses vid start; auto sparas som 'auto'. */
	pk_orient_init(&o, root, lock, NULL);
	CHECK_EQ(o.lock, 2);
	CHECK_EQ(pk_orient_get(&o), 2);
	CHECK_EQ(pk_orient_set_lock(&o, -1), 0);
	get(root, "lib/rotation", buf, sizeof(buf));
	CHECK(!strcmp(buf, "auto"));
	pk_orient_set_active(&o, true, 5000000);
	CHECK_EQ(pk_orient_deadline(&o), 5000000);
	/* En sensor som inte går att läsa: inget läge, ingen krasch. */
	put(dev, "in_accel_x_raw", "");
	CHECK(!pk_orient_tick(&o, 5000000));
	CHECK_EQ(pk_orient_get(&o), 2);
	/* Utan sensor blir den aldrig aktiv. */
	pk_orient_init(&o, other, NULL, NULL);
	CHECK(!o.dir[0]);
	pk_orient_set_active(&o, true, 1);
	CHECK_EQ(pk_orient_deadline(&o), 0);
	char cmd[256];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
	CHECK_EQ(system(cmd), 0);
}

int main(void)
{
	test_abs_scaling();
	test_mm();
	test_rects();
	test_composition();
	test_blit_rot();
	test_blit_scaled();
	test_comp_rot();
	test_surface_lock();
	test_evdev();
	test_touch_key();
	test_touch_flags();
	test_timelog();
	test_logbuf();
	crash_child(SIGABRT);
	crash_child(SIGSEGV);
	test_loop();
	test_repaint();
	test_repaint_phase();
	test_png();
	test_uclamp();
	test_orient_parse();
	test_orient_decide();
	test_orient_sysfs();
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller\n", checks);
	return 0;
}
