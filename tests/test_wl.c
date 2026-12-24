/*
 * Värdtester för Wayland-servern: headless-skärm, servern och en testklient i samma process och
 * tråd, pumpade i tur och ordning. Socketen ligger i en egen tillfällig XDG_RUNTIME_DIR.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/input-event-codes.h>
#include <linux/ioprio.h>

#include <drm_fourcc.h>
#include <wayland-server-core.h>

#include "applist.h"
#include "appwatch.h"
#include "display_priv.h"
#include "loop.h"
#include "power.h"
#include "prio.h"
#include "repaint.h"
#include "surface.h"
#include "text-input-unstable-v3-server-protocol.h"
#include "timelog.h"
#include "wl_client.h"
#include "wl_keymap.h"
#include "ui_shell.h"
#include "wake.h"
#include "wl_app.h"
#include "wl_dmabuf.h"
#include "linux-dmabuf-v1-server-protocol.h"
#include "xdg-activation-v1-server-protocol.h"
#include "wl_server.h"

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

#define CHECK_STR(a, b)                                                                    \
	do {                                                                               \
		const char *_a = (a), *_b = (b);                                           \
		checks++;                                                                  \
		if (strcmp(_a, _b)) {                                                      \
			failed++;                                                          \
			fprintf(stderr, "%s:%d: FEL: %s = '%s', väntade '%s'\n", __FILE__,  \
				__LINE__, #a, _a, _b);                                     \
		}                                                                          \
	} while (0)

#define SCREEN_W 800
#define SCREEN_H 1280
/* Appen under en statusrad, tangentbordet över appens nedre del. */
static const struct pk_rect app_rect = { 0, 40, 800, 840 };
static const struct pk_rect kbd_rect = { 0, 600, 800, 280 };

/* Skalet i miniatyr, som main kopplar det. */
static struct srv {
	struct pk_display *disp;
	struct pk_comp comp;
	struct pk_loop loop;
	struct pk_wl *wl;
	struct pk_dmabuf_ctx *dma;
	int flips, maps, unmaps;
	/* Bara i test_integration: */
	struct pk_ui ui;
	struct pk_app app;
	struct pk_timelog log;
	/* Repaint-fönster med falsk klocka (bara när use_rp). */
	bool use_rp;
	struct pk_repaint rp;
	uint64_t now;
} S;

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

static void srv_prepare(void *data)
{
	(void)data;
	/* Som main, men med falsk klocka; timern ersätts av att testet flyttar klockan och pumpar. */
	if (pk_comp_has_damage(&S.comp) && !pk_display_flip_pending(S.disp) && pk_display_on(S.disp) &&
	    !(S.use_rp && pk_repaint_delay(&S.rp, S.now) > 0)) {
		pk_comp_paint(&S.comp, pk_display_back(S.disp));
		pk_timelog_drawn(&S.log, pk_now_us());
		if (S.use_rp)
			pk_repaint_painted(&S.rp, S.now);
		pk_display_flip(S.disp);
		pk_wl_painted(S.wl, pk_now_us());
	}
	pk_wl_flush(S.wl);
}

static void srv_flip(void *data, uint64_t t_us)
{
	(void)data;
	S.flips++;
	if (S.use_rp)
		pk_repaint_flip(&S.rp, S.rp.target ? S.rp.target : S.now); /* landar vid målets vblank */
	if (S.log.out)
		pk_timelog_flip(&S.log, t_us);
	pk_wl_flip_done(S.wl, t_us);
}

static void srv_wl(void *data, int fd, short revents)
{
	(void)data, (void)fd, (void)revents;
	pk_wl_dispatch(S.wl);
}

static void srv_map(void *data, struct wl_client *c, bool mapped)
{
	(void)data, (void)c;
	if (mapped)
		S.maps++;
	else
		S.unmaps++;
	pk_surface_set_visible(&S.comp, PK_SURF_APP, pk_wl_mapped(S.wl));
}

/* Ett fält ur /proc/self/status i kB (VmRSS, RssAnon, RssShmem …). */
static long status_kb(const char *field)
{
	FILE *f = fopen("/proc/self/status", "r");
	char line[128];
	long kb = -1;
	size_t n = strlen(field);
	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, field, n) && line[n] == ':' && sscanf(line + n + 1, "%ld", &kb) == 1)
			break;
	if (f)
		fclose(f);
	return kb;
}

static long rss_kb(void)
{
	return status_kb("VmRSS");
}

/* ---- dmabuf ---- */

/* Servers synk runt kopian: ordningen räknas, och fill skrivs i bufferten vid START (som om GPU:n
 * blev klar först då), så att det syns att läsningen sker efter START. */
static struct {
	int starts, ends;
	bool open, bad_order;
	uint32_t fill;
	long vm_kb; /* VmSize vid senaste START, medan bufferten är mappad */
} SY;

static int test_sync(void *data, int fd, bool start)
{
	(void)data;
	if (start) {
		SY.bad_order |= SY.open;
		SY.open = true;
		SY.starts++;
		SY.vm_kb = status_kb("VmSize");
		off_t n = lseek(fd, 0, SEEK_END);
		uint32_t *m = SY.fill && n > 0 ? mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
		if (m != MAP_FAILED) {
			for (off_t i = 0; i < n / 4; i++)
				m[i] = SY.fill;
			munmap(m, n);
		}
	} else {
		SY.bad_order |= !SY.open;
		SY.open = false;
		SY.ends++;
	}
	return 0;
}

#define TEST_RENDER_DEV makedev(226, 128)

/* Värden har ingen dma-buf att ge: testerna tar memfd i stället. */
static bool accept_memfd(int fd)
{
	(void)fd;
	return true;
}

static char rundir[64];

static void srv_start(void)
{
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, srv_flip, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	pk_surface_alloc(&S.comp, PK_SURF_BG, 0, 0, SCREEN_W, SCREEN_H);
	pk_surface_set_visible(&S.comp, PK_SURF_BG, true);
	pk_surface_alloc(&S.comp, PK_SURF_APP, app_rect.x, app_rect.y, app_rect.w, app_rect.h);
	pk_surface_alloc(&S.comp, PK_SURF_KBD, kbd_rect.x, kbd_rect.y, kbd_rect.w, kbd_rect.h);
	long before = rss_kb();
	S.wl = pk_wl_create(&S.comp, S.disp, 107, 172);
	printf("rss: pk_wl_create +%ld kB\n", rss_kb() - before);
	if (!S.wl)
		return;
	pk_wl_set_map_cb(S.wl, srv_map, NULL);
	S.dma = pk_wl_enable_dmabuf(S.wl, TEST_RENDER_DEV);
	if (S.dma) {
		pk_dmabuf_set_sync(S.dma, test_sync, NULL);
		pk_dmabuf_set_check(S.dma, accept_memfd);
	}
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, srv_prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), srv_wl, NULL);
}

static void srv_stop(void)
{
	pk_wl_destroy(S.wl);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
}

/* Några varv klient → server → klient. Inget väntar: allt är icke-blockerande. */
/* En flip som landar först när testet säger till (pk_display_flip_done), som på KMS. */
static int slow_flip(struct pk_display *d)
{
	d->pending = true;
	return 0;
}

static void pump(struct tc *a, struct tc *b)
{
	for (int i = 0; i < 6; i++) {
		if (a)
			tc_flush(a);
		if (b)
			tc_flush(b);
		pk_loop_once(&S.loop, 0);
		if (a)
			tc_read(a);
		if (b)
			tc_read(b);
	}
}

/* Klient över socketpair: fungerar även i en sandlåda där socket i filsystemet är förbjudet. */
static struct wl_client *last_client;

static struct tc *connect_client_flags(struct tc_state *st, int flags)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) {
		perror("socketpair");
		return NULL;
	}
	if (!(last_client = pk_wl_add_client_fd(S.wl, sv[0]))) {
		close(sv[1]);
		return NULL;
	}
	pk_wl_show(S.wl, last_client);
	return tc_connect_fd_flags(sv[1], st, flags);
}

static struct tc *connect_client(struct tc_state *st)
{
	return connect_client_flags(st, 0);
}

static uint32_t screen_px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

/* Skärmens punkt (vriden som skärmen är nu) på panelen. */
static uint32_t rot_px(int x, int y)
{
	int px, py;
	pk_comp_to_phys(&S.comp, x, y, &px, &py);
	return screen_px(px, py);
}

static void test_keymap_lookup(void)
{
	uint32_t code = 0, mods = 9;
	CHECK(pk_keymap_lookup(pk_keysym_from_cp(0xe5), &code, &mods)); /* å */
	CHECK_EQ(code, KEY_LEFTBRACE);
	CHECK_EQ(mods, 0);
	CHECK(pk_keymap_lookup(pk_keysym_from_cp(0xc4), &code, &mods)); /* Ä */
	CHECK_EQ(code, KEY_APOSTROPHE);
	CHECK_EQ(mods, PK_MOD_SHIFT);
	CHECK(pk_keymap_lookup(pk_keysym_from_cp(0xf6), &code, &mods)); /* ö */
	CHECK_EQ(code, KEY_SEMICOLON);
	CHECK(pk_keymap_lookup(pk_keysym_from_cp('@'), &code, &mods));
	CHECK_EQ(code, KEY_2);
	CHECK_EQ(mods, PK_MOD_ALTGR);
	CHECK(pk_keymap_lookup(pk_keysym_from_cp('\n'), &code, &mods));
	CHECK_EQ(code, KEY_ENTER);
	CHECK(pk_keymap_lookup(PK_KEYSYM_BACKSPACE, &code, &mods));
	CHECK_EQ(code, KEY_BACKSPACE);
	CHECK(!pk_keymap_lookup(pk_keysym_from_cp(0x263a), &code, &mods)); /* ☺ finns inte */
	CHECK(pk_keymap_lookup(PK_KEYSYM_ESCAPE, &code, &mods));
	CHECK_EQ(code, KEY_ESC);
	CHECK(pk_keymap_lookup(PK_KEYSYM_F(5), &code, &mods));
	CHECK_EQ(code, KEY_F5);
	CHECK_EQ(mods, 0);
	CHECK(pk_keymap_lookup(PK_KEYSYM_F(12), &code, &mods));
	CHECK_EQ(code, KEY_F12);

	const char *s = "aå€☺";
	CHECK_EQ(pk_utf8_next(&s), 'a');
	CHECK_EQ(pk_utf8_next(&s), 0xe5);
	CHECK_EQ(pk_utf8_next(&s), 0x20ac);
	CHECK_EQ(pk_utf8_next(&s), 0x263a);
	CHECK_EQ(pk_utf8_next(&s), 0);
	const char *bad = "\xc3";
	CHECK_EQ(pk_utf8_next(&bad), 0xfffd);

	size_t len;
	char *km = pk_keymap_string(&len);
	CHECK(km && strlen(km) + 1 == len);
	CHECK(km && strstr(km, "<AD11> = 34;"));
	CHECK(km && strstr(km, "key <AD11> { type = \"TWO_LEVEL\", [ aring, Aring ] };"));
	CHECK(km && strstr(km, "key <FK05> { type = \"ONE_LEVEL\", [ F5 ] };"));
	CHECK(km && strstr(km, "modifier_map Control { <LCTL> };"));
	free(km);
}

static void test_client(void)
{
	struct tc_state st, st2;
	pump(NULL, NULL); /* skalets första bild, så att RSS nedan bara är wayland */
	long before = rss_kb();
	struct tc *c = connect_client(&st);
	CHECK(c != NULL);
	if (!c)
		return;
	pump(c, NULL);
	CHECK(st.globals);
	/* wl_output är appytan: 800x840, millimetrarna i samma proportion som skärmens. */
	CHECK_EQ(st.out_w_mm, 107);
	CHECK_EQ(st.out_h_mm, 172 * app_rect.h / SCREEN_H);
	CHECK_EQ(st.mode_w, app_rect.w);
	CHECK_EQ(st.mode_h, app_rect.h);
	CHECK_EQ(st.out_done, 1);
	CHECK(st.keymap_ok);
	CHECK(st.keymap_size > 0);

	/* Klient nummer två får också allt; den första lever vidare. */
	struct wl_client *wc = last_client;
	struct tc *c2 = connect_client(&st2);
	CHECK(c2 != NULL);
	if (c2) {
		pump(c, c2);
		CHECK_EQ(tc_error(c2), 0);
		CHECK(st2.globals);
		tc_disconnect(c2);
		pump(c, NULL);
	}
	CHECK_EQ(tc_error(c), 0);
	CHECK(!pk_wl_shown(S.wl));
	pk_wl_show(S.wl, wc);

	/* configure med appytans storlek. */
	tc_make_toplevel(c);
	pump(c, NULL);
	CHECK_EQ(st.configures, 1);
	CHECK_EQ(st.cfg_w, app_rect.w);
	CHECK_EQ(st.cfg_h, app_rect.h);
	CHECK_EQ(st.enters, 1);
	printf("rss: klient ansluten med toplevel, ingen buffert +%ld kB (server och klient)\n",
	       rss_kb() - before);
	before = rss_kb();

	/* En fylld färg hamnar i appytan och på skärmen; frame-callback efter flippen. */
	int flips = S.flips;
	tc_draw(c, app_rect.w, app_rect.h, 0xff336699, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(S.maps, 1);
	CHECK(pk_wl_mapped(S.wl));
	/* Fönstret fyller appytan ensamt: dess bild visas direkt, appytans egen ritas inte. */
	CHECK(S.comp.surf[PK_SURF_APP].src != NULL);
	CHECK_EQ(*pk_fb_at(S.comp.surf[PK_SURF_APP].src, 5, 5) & 0xffffff, 0x336699);
	CHECK_EQ(*pk_fb_at(pk_surface_fb(&S.comp, PK_SURF_APP), 5, 5) & 0xffffff, 0);
	CHECK_EQ(S.flips, flips + 1);
	CHECK_EQ(screen_px(10, app_rect.y + 10), 0x336699);
	CHECK_EQ(screen_px(799, app_rect.y + app_rect.h - 1), 0x336699);
	CHECK_EQ(screen_px(10, app_rect.y - 1), 0); /* bakgrunden ovanför */
	CHECK_EQ(st.frames_done, 1);
	CHECK_EQ(st.releases, 1);
	printf("rss: första bilden +%ld kB (appytans buffert rörs för första gången, "
	       "klientens shm räknas också)\n",
	       rss_kb() - before);

	/* Bara det skadade kopieras. */
	tc_draw(c, app_rect.w, app_rect.h, 0xffff0000, 100, 100, 20, 10);
	pump(c, NULL);
	CHECK_EQ(screen_px(100, app_rect.y + 100), 0xff0000);
	CHECK_EQ(screen_px(119, app_rect.y + 109), 0xff0000);
	CHECK_EQ(screen_px(120, app_rect.y + 100), 0x336699);
	CHECK_EQ(screen_px(5, app_rect.y + 5), 0x336699);
	CHECK_EQ(st.frames_done, 2);

	/* Med appytan dold skadas inget och ingen flip kommer; frame-callbacken kommer ändå,
	 * men först efter en bildtid. */
	pk_surface_set_visible(&S.comp, PK_SURF_APP, false);
	pump(c, NULL);
	flips = S.flips;
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ff00, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(S.flips, flips);
	CHECK_EQ(st.releases, 3); /* bufferten släpps ändå direkt efter kopian */
	usleep(25000);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, 3);
	CHECK_EQ(S.flips, flips);
	pk_surface_set_visible(&S.comp, PK_SURF_APP, true);
	pump(c, NULL);
	CHECK_EQ(S.flips, flips + 1);
	CHECK_EQ(st.frames_done, 3);
	CHECK_EQ(screen_px(10, app_rect.y + 10), 0x00ff00);

	/* Commit medan en flip är på väg: callbacken väntar på flippen därefter. */
	S.disp->pending = true;
	tc_draw(c, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, 3);
	pk_display_flip_done(S.disp, pk_now_us()); /* den gamla flippen landar */
	tc_read(c);
	CHECK_EQ(st.frames_done, 3);
	pump(c, NULL); /* nu målas och flippas den nya bilden */
	CHECK_EQ(st.frames_done, 4);
	CHECK_EQ(screen_px(10, app_rect.y + 10), 0x0000ff);

	/* Callbacken skickas när bilden målats, inte när flippen landar: med en flip som tar tid
	 * (som KMS) har klienten sin done medan flippen är på väg, och det den committar då kommer
	 * med i nästa målning och får sin done först där. */
	struct pk_display_ops slow = *S.disp->ops;
	const struct pk_display_ops *fast = S.disp->ops;
	slow.flip = slow_flip;
	S.disp->ops = &slow;
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ffff, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK(pk_display_flip_pending(S.disp));
	CHECK_EQ(st.frames_done, 5);
	tc_draw(c, app_rect.w, app_rect.h, 0xffffff00, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, 5);
	pk_display_flip_done(S.disp, pk_now_us());
	pump(c, NULL);
	CHECK_EQ(st.frames_done, 6);
	CHECK(pk_display_flip_pending(S.disp));
	pk_display_flip_done(S.disp, pk_now_us());
	S.disp->ops = fast;
	CHECK_EQ(screen_px(10, app_rect.y + 10), 0xffff00);

	/* Pek: appens koordinater, tangentbordet över appen tar sitt, utanför tar skalet. */
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 100, 240, 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_MOTION;
	ev.x = 110;
	ev.y = 250;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 6);
	CHECK_EQ(st.touch[0].type, TC_DOWN);
	CHECK_EQ(st.touch[0].id, 0);
	CHECK_EQ(st.touch[0].x, 100);
	CHECK_EQ(st.touch[0].y, 200);
	CHECK_EQ(st.touch[1].type, TC_FRAME);
	CHECK_EQ(st.touch[2].type, TC_MOTION);
	CHECK_EQ(st.touch[2].x, 110);
	CHECK_EQ(st.touch[2].y, 210);
	CHECK_EQ(st.touch[4].type, TC_UP);
	CHECK_EQ(st.touch[5].type, TC_FRAME);

	pk_surface_set_visible(&S.comp, PK_SURF_KBD, true);
	struct pk_touch_event on_kbd = { PK_TOUCH_DOWN, 1, 100, kbd_rect.y + 10, 2000 };
	CHECK(!pk_wl_touch(S.wl, &on_kbd));
	on_kbd.type = PK_TOUCH_UP;
	CHECK(!pk_wl_touch(S.wl, &on_kbd));
	struct pk_touch_event above = { PK_TOUCH_DOWN, 2, 100, 10, 3000 };
	CHECK(!pk_wl_touch(S.wl, &above));
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 6);
	/* Ett finger som gick ned i appen följs även in över tangentbordet. */
	struct pk_touch_event drag = { PK_TOUCH_DOWN, 3, 50, 300, 4000 };
	CHECK(pk_wl_touch(S.wl, &drag));
	drag.type = PK_TOUCH_MOTION;
	drag.y = kbd_rect.y + 50;
	CHECK(pk_wl_touch(S.wl, &drag));
	drag.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &drag));
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 12);
	CHECK_EQ(st.touch[8].y, kbd_rect.y + 50 - app_rect.y);

	/* Tangentbord: å utan shift, Å med shift, @ med AltGr. */
	CHECK_EQ(pk_wl_send_utf8(S.wl, "å"), 0);
	pump(c, NULL);
	CHECK_EQ(st.nkey, 2);
	CHECK_EQ(st.key[0].key, KEY_LEFTBRACE);
	CHECK_EQ(st.key[0].pressed, 1);
	CHECK_EQ(st.key[0].mods, 0);
	CHECK_EQ(st.key[1].key, KEY_LEFTBRACE);
	CHECK_EQ(st.key[1].pressed, 0);
	CHECK_EQ(pk_wl_send_utf8(S.wl, "Å@"), 0);
	pump(c, NULL);
	CHECK_EQ(st.nkey, 6);
	CHECK_EQ(st.key[2].key, KEY_LEFTBRACE);
	CHECK_EQ(st.key[2].mods, PK_MOD_SHIFT);
	CHECK_EQ(st.key[4].key, KEY_2);
	CHECK_EQ(st.key[4].mods, PK_MOD_ALTGR);
	CHECK_EQ(st.mods, 0);
	CHECK_EQ(pk_wl_send_keysym(S.wl, PK_KEYSYM_BACKSPACE), 0);
	CHECK_EQ(pk_wl_send_utf8(S.wl, "☺"), -1);
	pump(c, NULL);
	CHECK_EQ(st.nkey, 8);
	CHECK_EQ(st.key[6].key, KEY_BACKSPACE);
	/* Ctrl+F5 (ScummVM:s meny): som ett riktigt tangentbord, Control_L ned (sedan modifiers),
	 * F5 ned och upp med Ctrl, Control_L upp, sedan inga modifierare. SDL kräver tangenten. */
	CHECK_EQ(pk_wl_send_key(S.wl, PK_KEYSYM_F(5), PK_MOD_CTRL), 0);
	pump(c, NULL);
	CHECK_EQ(st.nkey, 12);
	CHECK_EQ(st.key[8].key, KEY_LEFTCTRL);
	CHECK_EQ(st.key[8].pressed, 1);
	CHECK_EQ(st.key[8].mods, 0);
	CHECK_EQ(st.key[9].key, KEY_F5);
	CHECK_EQ(st.key[9].pressed, 1);
	CHECK_EQ(st.key[9].mods, PK_MOD_CTRL);
	CHECK_EQ(st.key[10].key, KEY_F5);
	CHECK_EQ(st.key[10].pressed, 0);
	CHECK_EQ(st.key[10].mods, PK_MOD_CTRL);
	CHECK_EQ(st.key[11].key, KEY_LEFTCTRL);
	CHECK_EQ(st.key[11].pressed, 0);
	CHECK_EQ(st.mods, 0);

	/* Klienten går: appen avkartas och en ny klient får komma in. */
	tc_disconnect(c);
	pump(NULL, NULL);
	CHECK_EQ(S.unmaps, 1);
	CHECK(!pk_wl_mapped(S.wl));
	CHECK_EQ(pk_wl_send_utf8(S.wl, "a"), -1);
	CHECK(!pk_wl_touch(S.wl, &ev));
	c = connect_client(&st);
	CHECK(c != NULL);
	if (c) {
		pump(c, NULL);
		CHECK(st.globals);
		CHECK_EQ(tc_error(c), 0);
		tc_disconnect(c);
		pump(NULL, NULL);
	}
}

/* Ett fönster med en enfärgad bild. */
static struct tc *open_window(struct tc_state *st, int flags, uint32_t argb)
{
	struct tc *c = connect_client_flags(st, flags);
	if (!c)
		return NULL;
	pump(c, NULL);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, app_rect.w, app_rect.h, argb, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	return c;
}

static void close_window(struct tc *c)
{
	tc_disconnect(c);
	pump(NULL, NULL);
}

#define APP_PX() screen_px(10, app_rect.y + 10)

/* Två klienter samtidigt: bara den visade ritas och får tangenter och pek; den dolda behåller sin
 * bild, men ritar den dolt sparas bufferten osläppt i stället, och frame-callbacks stryps; byte ger leave/enter och
 * configure med/utan ACTIVATED; close går till klientens toplevels. */
static void test_multi(void)
{
	struct tc_state sa, sb;
	struct tc *a = open_window(&sa, 0, 0xffff0000);
	struct wl_client *wa = last_client;
	CHECK(a != NULL);
	if (!a)
		return;
	CHECK_EQ(APP_PX(), 0xff0000);
	CHECK(sa.activated);
	struct tc *b = open_window(&sb, 0, 0xff00ff00);
	struct wl_client *wb = last_client;
	CHECK(b != NULL);
	if (!b)
		return;
	pump(a, b);
	CHECK(pk_wl_shown(S.wl) == wb);
	CHECK_EQ(APP_PX(), 0x00ff00);
	CHECK(!sa.activated);
	CHECK(sb.activated);
	CHECK_EQ(sa.leaves, 1);
	CHECK_EQ(sb.enters, 1);
	CHECK(pk_wl_client_mapped(S.wl, wa) && pk_wl_client_mapped(S.wl, wb));

	/* A ritar dolt: syns inte, bufferten hålls kvar, callbacken väntar en sekund. */
	int rel = sa.releases, fr = sa.frames_done;
	tc_draw(a, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, 10, 10);
	pump(a, b);
	usleep(30000);
	pump(a, b);
	CHECK_EQ(APP_PX(), 0x00ff00);
	CHECK_EQ(sa.releases, rel);
	CHECK_EQ(sa.frames_done, fr);
	uint64_t end = pk_now_us() + 1500000;
	while (sa.frames_done == fr && pk_now_us() < end) {
		usleep(10000);
		pump(a, b);
	}
	CHECK_EQ(sa.frames_done, fr + 1);
	/* Samma buffert committad igen medan den hålls: ingen release (den är fortfarande vår). */
	tc_recommit(a);
	pump(a, b);
	CHECK_EQ(sa.releases, rel);
	CHECK_EQ(tc_error(a), 0);

	/* Tangenter och pek bara till B. */
	CHECK_EQ(pk_wl_send_utf8(S.wl, "a"), 0);
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 100, app_rect.y + 100, 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(a, b);
	CHECK_EQ(sb.nkey, 2);
	CHECK_EQ(sb.ntouch, 4);
	CHECK_EQ(sa.nkey, 0);
	CHECK_EQ(sa.ntouch, 0);

	/* Byt till A: dess sparade buffert (hela, inte bara det skadade) syns direkt och släpps. */
	pk_wl_show(S.wl, wa);
	pump(a, b);
	CHECK(pk_wl_shown(S.wl) == wa);
	CHECK_EQ(APP_PX(), 0x0000ff);
	CHECK_EQ(screen_px(400, app_rect.y + 400), 0x0000ff);
	CHECK_EQ(sa.releases, rel + 1); /* en gång, inte två */
	CHECK(sa.activated);
	CHECK(!sb.activated);
	CHECK_EQ(sa.enters, 2);
	CHECK_EQ(sb.leaves, 1);
	CHECK_EQ(pk_wl_send_utf8(S.wl, "a"), 0);
	pump(a, b);
	CHECK_EQ(sa.nkey, 2);
	CHECK_EQ(sb.nkey, 2);

	/* close går bara till den som stängs. */
	CHECK_EQ(pk_wl_close(S.wl, wb), 1);
	pump(a, b);
	CHECK_EQ(sb.closes, 1);
	CHECK_EQ(sa.closes, 0);

	/* Den dolda B går: A visas vidare. Ingen visad: appytan svart, inga tangenter. */
	int unmaps = S.unmaps;
	tc_disconnect(b);
	pump(a, NULL);
	CHECK_EQ(S.unmaps, unmaps + 1);
	CHECK(pk_wl_shown(S.wl) == wa);
	CHECK_EQ(APP_PX(), 0x0000ff);
	pk_wl_show(S.wl, NULL);
	pump(a, NULL);
	CHECK(!pk_wl_shown(S.wl));
	CHECK(!pk_wl_mapped(S.wl));
	CHECK_EQ(APP_PX(), 0);
	CHECK_EQ(pk_wl_send_utf8(S.wl, "a"), -1);
	CHECK_EQ(sa.leaves, 2);
	/* Visas igen utan att ha ritat medan den var dold (ScummVM som står still): bilden från förra
	 * gången syns direkt, utan ny commit. */
	int cfg = sa.configures, rel2 = sa.releases;
	pk_wl_show(S.wl, wa);
	pump(a, NULL);
	CHECK(sa.configures > cfg);
	CHECK_EQ(APP_PX(), 0x0000ff);
	CHECK_EQ(screen_px(400, app_rect.y + 400), 0x0000ff);
	CHECK_EQ(sa.releases, rel2);
	tc_draw(a, app_rect.w, app_rect.h, 0xffffff00, 0, 0, app_rect.w, app_rect.h);
	pump(a, NULL);
	CHECK_EQ(APP_PX(), 0xffff00);
	CHECK_EQ(tc_error(a), 0);
	close_window(a);
}

/* xdg_activation_v1 på servern: senaste aktiveringen som skalet fick, och vad det svarar. */
static struct {
	int n;
	struct wl_client *c;
	bool trusted, launch, grant;
} ACT;

static bool srv_activate(void *data, struct wl_client *c, bool trusted, bool launch)
{
	(void)data;
	ACT.n++;
	ACT.c = c;
	ACT.trusted = trusted;
	ACT.launch = launch;
	return ACT.grant;
}

/*
 * Token och activate: betrodd bara med en token som den visade klienten fått medan skärmen var
 * på, en gång; en dold klients egen token, en okänd, en använd och en från skärm av är inte
 * betrodda. Skalet bestämmer; säger det ja blir ytan klientens aktiva toplevel. Två commit på
 * samma token är ett protokollfel.
 */
static void test_activation(void)
{
	memset(&ACT, 0, sizeof(ACT));
	pk_wl_set_activate_cb(S.wl, srv_activate, NULL);
	struct tc_state sa, sb;
	struct tc *a = open_window(&sa, 0, 0xffff0000);
	struct wl_client *wa = last_client;
	struct tc *b = open_window(&sb, 0, 0xff00ff00);
	struct wl_client *wb = last_client;
	CHECK(a && b);
	if (!a || !b)
		return;
	CHECK(sa.activation && sb.activation);
	pk_wl_show(S.wl, wa);
	pump(a, b);
	CHECK_EQ(APP_PX(), 0xff0000);

	/* B är dold: dess egen token går att få men är inte betrodd. */
	tc_get_token(b, false);
	pump(a, b);
	CHECK_EQ(sb.tokens, 1);
	CHECK_EQ(strlen(sb.token), PK_WL_TOKEN_LEN);
	tc_activate(b, sb.token);
	pump(a, b);
	CHECK_EQ(ACT.n, 1);
	CHECK(ACT.c == wb && !ACT.trusted);
	CHECK(pk_wl_shown(S.wl) == wa); /* servern visar inget själv */

	/* A är visad: dess token, lämnad till B, är betrodd en gång. */
	tc_get_token(a, false);
	pump(a, b);
	CHECK_EQ(sa.tokens, 1);
	CHECK(strcmp(sa.token, sb.token));
	tc_activate(b, sa.token);
	pump(a, b);
	CHECK_EQ(ACT.n, 2);
	CHECK(ACT.c == wb && ACT.trusted);
	tc_activate(b, sa.token);
	pump(a, b);
	CHECK_EQ(ACT.n, 3);
	CHECK(!ACT.trusted);
	tc_activate(b, "finns-inte");
	pump(a, b);
	CHECK_EQ(ACT.n, 4);
	CHECK(!ACT.trusted);

	/* Skärmen av: inte heller den visades token är betrodd. */
	pk_wl_set_asleep(S.wl, true);
	tc_get_token(a, false);
	pump(a, b);
	pk_wl_set_asleep(S.wl, false);
	tc_activate(b, sa.token);
	pump(a, b);
	CHECK_EQ(ACT.n, 5);
	CHECK(!ACT.trusted);

	/* Skalet säger ja: B:s andra fönster (dolt bakom det första) blir dess aktiva. */
	tc_select(b, 1);
	tc_make_toplevel(b);
	pump(a, b);
	tc_draw(b, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, app_rect.w, app_rect.h);
	pump(a, b);
	tc_select(b, 0);
	tc_frame_commit(b); /* inget byte: fönster 1 är fortfarande B:s aktiva */
	pk_wl_show(S.wl, wb);
	pump(a, b);
	CHECK_EQ(APP_PX(), 0x0000ff);
	ACT.grant = true;
	tc_get_token(b, false);
	pump(a, b);
	tc_activate(b, sb.token);
	pump(a, b);
	CHECK(ACT.c == wb && ACT.trusted);
	CHECK_EQ(APP_PX(), 0x00ff00);
	CHECK_EQ(tc_error(a), 0);
	CHECK_EQ(tc_error(b), 0);

	/* Startnyckel för A: dold eller inte, betrodd för A en gång; B kan inte använda den, och
	 * den står kvar efter B:s försök. */
	ACT.grant = false;
	char key[PK_WL_TOKEN_LEN + 1], key2[PK_WL_TOKEN_LEN + 1];
	CHECK_EQ(pk_wl_launch_token(S.wl, wa, key), 0);
	CHECK_EQ(pk_wl_launch_token(S.wl, wa, key2), 0);
	CHECK_EQ(strlen(key), PK_WL_TOKEN_LEN);
	CHECK(strcmp(key, key2));
	int n = ACT.n;
	tc_activate(b, key);
	pump(a, b);
	CHECK_EQ(ACT.n, n + 1);
	CHECK(ACT.c == wb && !ACT.trusted && !ACT.launch);
	tc_activate(a, key);
	pump(a, b);
	CHECK(ACT.c == wa && ACT.trusted && ACT.launch);
	tc_activate(a, key);
	pump(a, b);
	CHECK(ACT.c == wa && !ACT.trusted && !ACT.launch);
	/* En vanlig betrodd token är ingen startnyckel. */
	pk_wl_show(S.wl, wa);
	tc_get_token(a, false);
	pump(a, b);
	tc_activate(b, sa.token);
	pump(a, b);
	CHECK(ACT.c == wb && ACT.trusted && !ACT.launch);
	CHECK_EQ(pk_wl_launch_token(S.wl, NULL, key), -1);

	/* Två commit: protokollfel. */
	tc_get_token(a, true);
	pump(a, b);
	const char *iface = NULL;
	CHECK_EQ(tc_protocol_error(a, &iface), XDG_ACTIVATION_TOKEN_V1_ERROR_ALREADY_USED);
	CHECK(iface && !strcmp(iface, "xdg_activation_token_v1"));
	close_window(a);
	close_window(b);
	pk_wl_set_activate_cb(S.wl, NULL, NULL);
}

/* Granskning 1: en andra toplevel (dialog) får appytan vid sin första bild och lämnar tillbaka
 * den när den stängs eller döljs; huvudfönstrets bild kommer tillbaka. */
static void test_dialog(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	CHECK_EQ(APP_PX(), 0x0000ff);
	int maps = S.maps, unmaps = S.unmaps;
	CHECK_EQ(st.enters, 1);

	/* Dialogen utan bild tar ingenting. */
	tc_select(c, 1);
	tc_make_toplevel(c);
	pump(c, NULL);
	CHECK_EQ(st.configures, 2);
	CHECK_EQ(st.enters, 1);
	CHECK_EQ(APP_PX(), 0x0000ff);
	/* Med sin första bild blir den aktiv, utan att appen avkartas emellan. */
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ff00, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(APP_PX(), 0x00ff00);
	CHECK_EQ(st.enters, 2);
	CHECK_EQ(st.leaves, 1);
	CHECK_EQ(S.maps, maps);
	CHECK_EQ(S.unmaps, unmaps);

	/* Huvudfönstret ritar bakom dialogen: syns inte, men bilden sparas och bufferten släpps. */
	int rel = st.releases;
	tc_select(c, 0);
	tc_draw(c, app_rect.w, app_rect.h, 0xffff0000, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(APP_PX(), 0x00ff00);
	CHECK_EQ(st.releases, rel + 1);

	/* Dialogen stängs: huvudfönstret lyfts med sin bild och får fokus igen. */
	tc_select(c, 1);
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK(pk_wl_mapped(S.wl));
	CHECK_EQ(APP_PX(), 0xff0000);
	CHECK_EQ(st.enters, 3);
	CHECK_EQ(S.unmaps, unmaps);
	/* Och dess commits syns igen, även bara det skadade. */
	tc_select(c, 0);
	tc_draw(c, app_rect.w, app_rect.h, 0xffffff00, 0, 0, 20, 20);
	pump(c, NULL);
	CHECK_EQ(APP_PX(), 0xffff00);

	/* Huvudfönstret har inte ritat medan dialogen visades: dess senaste bild kommer tillbaka
	 * direkt, utan ny configure; därefter ändras bara det klienten skadar. */
	tc_select(c, 1);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ff00, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	int cfg = st.configures;
	tc_attach_null(c); /* Qt döljer en dialog så */
	pump(c, NULL);
	CHECK(pk_wl_mapped(S.wl));
	CHECK_EQ(APP_PX(), 0xffff00);
	CHECK_EQ(screen_px(400, app_rect.y + 400), 0xff0000);
	CHECK_EQ(st.configures, cfg);
	tc_select(c, 0);
	tc_draw(c, app_rect.w, app_rect.h, 0xffff00ff, 0, 0, 10, 10);
	pump(c, NULL);
	CHECK_EQ(screen_px(5, app_rect.y + 5), 0xff00ff);
	CHECK_EQ(APP_PX(), 0xffff00);
	CHECK_EQ(screen_px(400, app_rect.y + 400), 0xff0000);
	/* Den dolda dialogen visas igen med en ny bild. */
	tc_select(c, 1);
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ffff, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(APP_PX(), 0x00ffff);
	CHECK_EQ(S.unmaps, unmaps);
	CHECK_EQ(tc_error(c), 0);

	/* Huvudfönstret stängs medan dialogen visas: dialogen är kvar. */
	tc_select(c, 0);
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK(pk_wl_mapped(S.wl));
	CHECK_EQ(APP_PX(), 0x00ffff);
	/* Sista fönstret stängs: avkartat. */
	tc_select(c, 1);
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK(!pk_wl_mapped(S.wl));
	CHECK_EQ(S.unmaps, unmaps + 1);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/* Granskning 2: xdg_surface förstörd före sin toplevel ger protokollfel, ingen krasch. */
static void test_defunct_xdg_surface(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	tc_destroy_xdg_surface_only(c);
	pump(c, NULL);
	CHECK(tc_error(c) != 0);
	pk_wl_configure(S.wl); /* sonden: configure efter att xdg_surface försvunnit */
	pump(c, NULL);
	CHECK(!pk_wl_mapped(S.wl));
	close_window(c);

	/* Samma före första commit (sonden xdg-before-commit). */
	c = connect_client(&st);
	CHECK(c != NULL);
	if (!c)
		return;
	pump(c, NULL);
	tc_make_toplevel(c);
	tc_destroy_xdg_surface_only(c);
	tc_frame_commit(c);
	pump(c, NULL);
	CHECK(tc_error(c) != 0);
	close_window(c);
}

/* Granskning 3: frame-callback utan ny bild, och på en yta som inte visas, kommer ändå. */
static void test_frame_without_flip(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	int frames = st.frames_done, flips = S.flips;
	tc_frame_commit(c);
	pump(c, NULL);
	usleep(25000);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, frames + 1);
	CHECK_EQ(S.flips, flips);
	/* En dialog som ännu inte har någon bild. */
	tc_select(c, 1);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_frame_commit(c);
	pump(c, NULL);
	usleep(25000);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, frames + 2);
	CHECK_EQ(S.flips, flips);
	close_window(c);
}

/* Skärmen av: ingen flip, och den visade klientens callbacks stryps som för en dold (högst en
 * gång per sekund); på igen: nästa callback kommer med flippen. */
static void test_asleep(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	/* En callback på väg när skärmen släcks stryps också. */
	int frames = st.frames_done, flips = S.flips;
	tc_frame_commit(c);
	CHECK_EQ(pk_display_set_power(S.disp, false), 0);
	pk_wl_set_asleep(S.wl, true);
	pump(c, NULL);
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ff00, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	usleep(30000);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, frames);
	CHECK_EQ(S.flips, flips);
	uint64_t t0 = pk_now_us(), end = t0 + 1500000;
	while (st.frames_done == frames && pk_now_us() < end) {
		usleep(10000);
		pump(c, NULL);
	}
	CHECK_EQ(st.frames_done, frames + 2);
	CHECK(pk_now_us() - t0 > 900000);
	CHECK_EQ(S.flips, flips);
	/* På: den nya bilden flippas, och en callback som väntar strypt kommer med den. */
	tc_frame_commit(c);
	pump(c, NULL);
	CHECK_EQ(st.frames_done, frames + 2);
	CHECK_EQ(pk_display_set_power(S.disp, true), 0);
	pk_wl_set_asleep(S.wl, false);
	pk_comp_damage_all(&S.comp);
	pump(c, NULL);
	CHECK_EQ(S.flips, flips + 1);
	CHECK_EQ(st.frames_done, frames + 3);
	CHECK_EQ(APP_PX(), 0x00ff00);
	close_window(c);
}

/* Granskning 4: popupen får configure (popup + xdg_surface) före popup_done. */
static void test_popup(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	int cfg = st.configures;
	tc_make_popup(c);
	pump(c, NULL);
	CHECK_EQ(st.popup_configures, 1);
	CHECK_EQ(st.popup_done, 1);
	CHECK(!st.popup_done_first);
	CHECK_EQ(st.configures, cfg + 1);
	CHECK_EQ(APP_PX(), 0x0000ff);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

static enum wl_iterator_result count_callbacks(struct wl_resource *r, void *data)
{
	if (!strcmp(wl_resource_get_class(r), "wl_callback"))
		(*(int *)data)++;
	return WL_ITERATOR_CONTINUE;
}

static int callbacks(void)
{
	int n = 0;
	wl_client_for_each_resource(last_client, count_callbacks, &n);
	return n;
}

/* Granskning 5: frame-callbacks som aldrig committats förstörs med ytan. */
static void test_frames_on_destroyed_surface(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	usleep(25000);
	pump(c, NULL);
	CHECK_EQ(callbacks(), 0);
	tc_frame_request(c);
	tc_frame_request(c);
	pump(c, NULL);
	CHECK_EQ(callbacks(), 2);
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK_EQ(callbacks(), 0);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/* Granskning 6: en klient utan wl_touch får inga tryck; skalet tar dem. */
static void test_no_touch(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, TC_NO_TOUCH, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	CHECK(pk_wl_mapped(S.wl));
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 100, app_rect.y + 100, 1000 };
	CHECK(!pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_wl_touch(S.wl, &ev));
	close_window(c);
	/* Med wl_touch tar klienten samma tryck. */
	c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	ev.type = PK_TOUCH_DOWN;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	close_window(c);
}

/* wl_pointer: sätet har den; en klient utan wl_touch får ett finger som vänster musknapp (enter,
 * knapp, motion, knapp, leave), ett finger i taget. Med wl_touch går trycket bara dit. */
static void test_pointer(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, TC_NO_TOUCH | TC_POINTER, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	CHECK(st.seat_caps & WL_SEAT_CAPABILITY_POINTER);
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 100, app_rect.y + 100, 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	struct pk_touch_event ev2 = { PK_TOUCH_DOWN, 1, 300, app_rect.y + 300, 1000 };
	CHECK(!pk_wl_touch(S.wl, &ev2)); /* andra fingret: skalets */
	ev.type = PK_TOUCH_MOTION;
	ev.x += 7;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev2.type = PK_TOUCH_UP;
	CHECK(!pk_wl_touch(S.wl, &ev2));
	pump(c, NULL);
	static const int want[] = { TC_P_ENTER, TC_P_FRAME, TC_P_BUTTON, TC_P_FRAME, TC_P_MOTION, TC_P_FRAME,
				    TC_P_BUTTON, TC_P_FRAME, TC_P_LEAVE, TC_P_FRAME };
	int n = sizeof(want) / sizeof(want[0]);
	CHECK_EQ(st.ntouch, n);
	for (int i = 0; i < n && i < st.ntouch; i++)
		CHECK_EQ(st.touch[i].type, want[i]);
	CHECK(st.touch[0].x == 100 && st.touch[0].y == 100);
	CHECK_EQ(st.touch[2].id, 1);
	CHECK(st.touch[4].x == 107 && st.touch[4].y == 100);
	CHECK_EQ(st.touch[6].id, 0);

	/* Appen döljs mitt i ett tryck: knappen släpps och pekaren lämnar. */
	st.ntouch = 0;
	ev.type = PK_TOUCH_DOWN;
	CHECK(pk_wl_touch(S.wl, &ev));
	pk_wl_show(S.wl, NULL);
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 8);
	if (st.ntouch == 8)
		CHECK(st.touch[4].type == TC_P_BUTTON && st.touch[4].id == 0 && st.touch[6].type == TC_P_LEAVE);
	close_window(c);

	/* Med både wl_touch och wl_pointer: bara touch. */
	c = open_window(&st, TC_POINTER, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	ev.type = PK_TOUCH_DOWN;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 4);
	CHECK_EQ(st.touch[0].type, TC_DOWN);
	close_window(c);
}

/* set_fullscreen: configure med FULLSCREEN i stället för MAXIMIZED och appytans storlek (SDL slår
 * annars av helskärmen igen); tillståndet står kvar när klienten döljs och visas; unset tillbaka. */
static void test_fullscreen(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	struct wl_client *wc = last_client;
	CHECK(st.maximized && !st.fullscreen);
	int n = st.configures;
	tc_fullscreen(c, true);
	pump(c, NULL);
	CHECK_EQ(st.configures, n + 1);
	CHECK(st.fullscreen && !st.maximized && st.activated);
	CHECK_EQ(st.cfg_w, app_rect.w);
	CHECK_EQ(st.cfg_h, app_rect.h);
	/* Igen: en configure till, fortfarande helskärm. */
	tc_fullscreen(c, true);
	pump(c, NULL);
	CHECK_EQ(st.configures, n + 2);
	CHECK(st.fullscreen);
	pk_wl_show(S.wl, NULL);
	pump(c, NULL);
	CHECK(st.fullscreen && !st.activated);
	pk_wl_show(S.wl, wc);
	pump(c, NULL);
	CHECK(st.fullscreen && st.activated);
	tc_fullscreen(c, false);
	pump(c, NULL);
	CHECK(st.maximized && !st.fullscreen && st.activated);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/* Klientens pekarhändelser sedan n, som typ/id-par jämförda med want (id -2 = struntar i). */
static bool ptr_seq(const struct tc_state *st, int n, const int *want, int nwant)
{
	if (st->ntouch - n != nwant / 2) {
		fprintf(stderr, "  %d händelser, väntade %d:", st->ntouch - n, nwant / 2);
		for (int i = n; i < st->ntouch; i++)
			fprintf(stderr, " %d/%d", st->touch[i].type, st->touch[i].id);
		fprintf(stderr, "\n");
		return false;
	}
	for (int i = 0; i < nwant / 2; i++)
		if (st->touch[n + i].type != want[2 * i] || (want[2 * i + 1] != -2 && st->touch[n + i].id != want[2 * i + 1]))
			return false;
	return true;
}

#define F TC_P_FRAME, -2
#define PTR_SEQ(st, n, ...)                                                   \
	do {                                                                    \
		static const int w_[] = { __VA_ARGS__ };                        \
		CHECK(ptr_seq(&(st), (n), w_, sizeof(w_) / sizeof(w_[0]))); \
	} while (0)

/* Pumpa i väggtid tills ett klick i musläge är klart (PK_WL_CLICK_GAP_MS + PK_WL_CLICK_HOLD_MS). */
static void pump_click(struct tc *c)
{
	uint64_t t0 = pk_now_us();
	while (pk_now_us() - t0 < (PK_WL_CLICK_GAP_MS + PK_WL_CLICK_HOLD_MS + 30) * 1000ull) {
		tc_flush(c);
		pk_loop_once(&S.loop, 5);
		tc_read(c);
	}
	pump(c, NULL);
}

/*
 * Som en klient som bara läser musknappens tillstånd en gång per bildruta (var 16:e ms, Beneath a
 * Steel Skys kontrollpanel): pumpa ett klick från händelse n0 och räkna de bildrutor där
 * knappen var nere. *motion_first: en bildruta såg pekaren flyttad men knappen inte nere än.
 */
static int sample_click(struct tc *c, struct tc_state *st, int n0, bool *motion_first)
{
	int down = 0;
	*motion_first = false;
	uint64_t t0 = pk_now_us();
	while (pk_now_us() - t0 < (PK_WL_CLICK_GAP_MS + PK_WL_CLICK_HOLD_MS + 50) * 1000ull) {
		uint64_t until = pk_now_us() + 16000;
		while (pk_now_us() < until) {
			tc_flush(c);
			pk_loop_once(&S.loop, 1);
		}
		tc_read(c); /* bildrutan: allt som kommit sedan förra */
		bool pressed = false, moved = false;
		for (int i = n0; i < st->ntouch; i++) {
			if (st->touch[i].type == TC_P_MOTION)
				moved = true;
			if (st->touch[i].type == TC_P_BUTTON)
				pressed = st->touch[i].id & 1;
		}
		down += pressed;
		if (moved && !pressed && !down)
			*motion_first = true;
	}
	return down;
}

/* Musläge med drag ('|mus=drag'): ingen wl_touch i sätet; kort tryck = vänsterklick där fingret gick ned, långt
 * (PK_WL_LONG_PRESS_MS, via händelsernas tid eller timern) = högerklick, drag (PK_WL_SLOP_MM) =
 * vänster nere medan pekaren följer fingret. Ett klick: motion, knappen ned en bildruta senare
 * och nere PK_WL_CLICK_HOLD_MS, leave efter. */
static void test_mouse(void)
{
	struct tc_state st;
	struct tc *c = connect_client_flags(&st, TC_POINTER);
	CHECK(c != NULL);
	if (!c)
		return;
	struct wl_client *wc = last_client;
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_DRAG, 0);
	pump(c, NULL);
	CHECK(st.seat_caps & WL_SEAT_CAPABILITY_POINTER);
	CHECK(!(st.seat_caps & WL_SEAT_CAPABILITY_TOUCH));
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	const int x0 = 100, y0 = app_rect.y + 100;
	/* 3 mm på en 107 mm bred panel med 800 bildpunkter: 22 bildpunkter. */
	const int slop = PK_WL_SLOP_MM * SCREEN_W / 107;

	/* Kort tryck som darrar lite: vänsterklick i punkten där fingret gick ned. */
	int n = st.ntouch = 0; /* TC_MAX_EV: räkna om från 0 för varje del */
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, x0, y0, 1000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + slop - 2, y0, 1100000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 1150000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F); /* knappen inte nere än */
	bool motion_first;
	int frames = sample_click(c, &st, n, &motion_first);
	CHECK(motion_first);
	CHECK(frames >= PK_WL_CLICK_HOLD_MS / 16 - 1);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 1, F, TC_P_BUTTON, 0, F, TC_P_LEAVE, -1, F);
	CHECK(st.touch[n].x == 100 && st.touch[n].y == 100 && st.touch[n + 2].x == 100);

	/* Långt tryck (enligt händelsernas tid): högerklick, inget vänsterklick. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 2000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 3, y0 + 3, 2000000 + PK_WL_LONG_PRESS_MS * 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us += 300000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 3, F, TC_P_BUTTON, 2, F, TC_P_LEAVE, -1, F);

	/* Långt tryck medan fingret ligger still: timern ger högerklicket innan fingret släpps. */
	n = st.ntouch = 0;
	uint64_t t0 = pk_now_us();
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, t0 };
	CHECK(pk_wl_touch(S.wl, &ev));
	while (st.ntouch < n + 8 && pk_now_us() - t0 < 2000000) {
		tc_flush(c);
		pk_loop_once(&S.loop, 20);
		tc_read(c);
	}
	CHECK(pk_now_us() - t0 >= (PK_WL_LONG_PRESS_MS + PK_WL_CLICK_HOLD_MS) * 1000ull);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 3, F, TC_P_BUTTON, 2, F);
	n = st.ntouch = 0;
	ev.type = PK_TOUCH_UP;
	ev.t_us = pk_now_us();
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_LEAVE, -1, F);

	/* Drag: inget under slop, sedan vänster ned (i punkten där fingret gick ned) och motion. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 3000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 10, y0, 3050000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.x = x0 + 50;
	ev.t_us = 3100000;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.x = x0 + 60;
	ev.t_us = 3900000; /* länge, men fingret har rört sig: inget högerklick */
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_BUTTON, 1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 0,
		F, TC_P_LEAVE, -1, F);
	if (st.ntouch == n + 12)
		CHECK(st.touch[n + 4].x == 150 && st.touch[n + 6].x == 160);

	/* Utan musläge: sätet har wl_touch igen och klienten tar den. */
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_OFF, 0);
	pump(c, NULL);
	CHECK(st.seat_caps & WL_SEAT_CAPABILITY_TOUCH);
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 4000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	CHECK_EQ(st.ntouch, n + 4);
	CHECK_EQ(st.touch[n].type, TC_DOWN);

	/* Musläge igen fast klienten har wl_touch: pek går ändå till pekaren. */
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_DRAG, 0);
	pump(c, NULL);
	CHECK(!(st.seat_caps & WL_SEAT_CAPABILITY_TOUCH));
	n = st.ntouch = 0;
	ev.type = PK_TOUCH_DOWN;
	CHECK(pk_wl_touch(S.wl, &ev));
	/* Appen döljs mitt i trycket: bara leave, inget klick och ingen timer som slår till sedan. */
	pk_wl_show(S.wl, NULL);
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_LEAVE, -1, F);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/* Musläge ('|mus', PK_MOUSE_HOVER): svep flyttar pekaren utan knapp och den står kvar när fingret
 * lyfts; kort tryck (också ett som darrar eller är långsamt) = motion dit och sedan vänsterklick,
 * motion en bildruta före knappen och knappen nere PK_WL_CLICK_HOLD_MS; ett kort svep som stått still på slutet klickar
 * också; långt = högerklick; två fingrar: tryck = högerklick, svep = drag med vänster nere;
 * lift_mm: pekaren ovanför fingret. Varje gest blir en rad i loggen. */
static void test_mouse_hover(void)
{
	struct tc_state st;
	struct tc *c = connect_client_flags(&st, TC_POINTER);
	CHECK(c != NULL);
	if (!c)
		return;
	char *logbuf = NULL;
	size_t loglen = 0;
	FILE *log = open_memstream(&logbuf, &loglen);
	pk_wl_set_mouse_log(S.wl, log);
	struct wl_client *wc = last_client;
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_HOVER, 0);
	pump(c, NULL);
	CHECK(st.seat_caps & WL_SEAT_CAPABILITY_POINTER);
	CHECK(!(st.seat_caps & WL_SEAT_CAPABILITY_TOUCH));
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	const int x0 = 100, y0 = app_rect.y + 100;
	/* 107 mm på 800 bildpunkter: 1 mm är 7,5 bildpunkter. */
	const int mm4 = 4 * SCREEN_W / 107;

	/* Svep: enter och motion dit fingret gick ned, motion efter fingret, ingen knapp och ingen
	 * leave när det lyfts. */
	int n = st.ntouch = 0;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, x0, y0, 1000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 50, y0, 1050000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 1100000; /* kort, men fingret har rört sig och inte stått still: inget klick */
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);
	if (st.ntouch == n + 6) {
		CHECK(st.touch[n].x == 100 && st.touch[n].y == 100);
		CHECK(st.touch[n + 2].x == 100 && st.touch[n + 4].x == 150 && st.touch[n + 4].y == 100);
	}

	/* Kort tryck någon annanstans som darrar 4 mm: pekaren står redan på ytan (ingen enter),
	 * motion dit, motion efter darret och motion igen; vänster ned en bildruta senare och upp
	 * PK_WL_CLICK_HOLD_MS efter det. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0 + 200, y0 + 50, 2000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 200 + mm4, y0 + 50, 2050000 }; /* darrar */
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 2000000 + (PK_WL_TAP_MS - 50) * 1000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);
	bool motion_first;
	int frames = sample_click(c, &st, n, &motion_first);
	CHECK(motion_first);
	CHECK(frames >= PK_WL_CLICK_HOLD_MS / 16 - 1);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 1, F, TC_P_BUTTON, 0, F);
	CHECK(st.touch[n].x == 300 && st.touch[n].y == 150);
	CHECK(st.touch[n + 4].x == 300 + mm4);

	/* Långsamt tryck som darrar fram och tillbaka (400 ms): klick. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 2500000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	static const int jx[] = { 3, 12, 25, 18, 28, 10, 4 }, jy[] = { 2, -8, 5, 20, -12, 3, 0 };
	for (int i = 0; i < 7; i++) {
		ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + jx[i], y0 + jy[i], 2500000 + 50000 * (i + 1) };
		CHECK(pk_wl_touch(S.wl, &ev));
	}
	ev.type = PK_TOUCH_UP;
	ev.t_us = 2900000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	CHECK_EQ(st.ntouch, n + 2 * (1 + 7 + 1 + 2));
	if (st.ntouch == n + 22) {
		CHECK(st.touch[n + 16].type == TC_P_MOTION && st.touch[n + 16].x == x0 + 4);
		CHECK(st.touch[n + 18].type == TC_P_BUTTON && st.touch[n + 18].id == 1);
		CHECK(st.touch[n + 20].type == TC_P_BUTTON && st.touch[n + 20].id == 0);
	}

	/* Ett tryck som ligger kvar för länge för ett klick men inte för högerklick: bara motion. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 3000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 3000000 + (PK_WL_TAP_MS + 25) * 1000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F);

	/* Kort svep som står still PK_WL_STILL_MS på slutet: klick där fingret står. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 3500000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 60, y0, 3580000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 62, y0 + 1, 3600000 }; /* darr */
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 3580000 + PK_WL_STILL_MS * 1000 + 10000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 1,
		F, TC_P_BUTTON, 0, F);
	if (st.ntouch == n + 12)
		CHECK(st.touch[n + 4].x == x0 + 62 && st.touch[n + 6].x == x0 + 62);

	/* Samma svep som bara står still en kort stund: inget klick. Och ett svep som står still
	 * men tar för lång tid: inget klick heller. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 3800000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 60, y0, 3880000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 3880000 + PK_WL_STILL_MS * 1000 - 50000;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 3950000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 60, y0, 3950000 + 250000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 3950000 + PK_WL_TAP_MS * 1000 + 10000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);

	/* Långt tryck (enligt händelsernas tid): högerklick, knappen upp innan pekaren följer
	 * fingret. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 4000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 3, y0, 4000000 + PK_WL_LONG_PRESS_MS * 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us += 100000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 3, F, TC_P_BUTTON, 2, F, TC_P_MOTION, -1,
		F);

	/* Tryck med två fingrar: högerklick när det första lyfts, inget vänsterklick. Ett tredje
	 * finger är skalets. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 5000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	struct pk_touch_event ev2 = { PK_TOUCH_DOWN, 1, x0 + 100, y0, 5020000 };
	CHECK(pk_wl_touch(S.wl, &ev2));
	struct pk_touch_event ev3 = { PK_TOUCH_DOWN, 2, x0 + 200, y0, 5030000 };
	CHECK(!pk_wl_touch(S.wl, &ev3));
	ev3.type = PK_TOUCH_UP;
	CHECK(!pk_wl_touch(S.wl, &ev3));
	ev2.type = PK_TOUCH_UP;
	ev2.t_us = 5100000;
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 5110000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 3, F, TC_P_BUTTON, 2, F);

	/* Svep med två fingrar: vänster ned när ett av dem rört sig, pekaren efter det första,
	 * vänster upp när ett lyfts; det andra fingret gör sedan ingenting. Långt, men inget
	 * högerklick. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 6000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev2 = (struct pk_touch_event){ PK_TOUCH_DOWN, 1, x0 + 100, y0, 6010000 };
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev2 = (struct pk_touch_event){ PK_TOUCH_MOTION, 1, x0 + 140, y0, 6050000 };
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 40, y0, 6900000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev2.x += 20;
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev2.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev2));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_BUTTON, 1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 0, F);
	if (st.ntouch == n + 8)
		CHECK(st.touch[n + 4].x == 140 && st.touch[n + 4].y == 100);

	/* Höjd: nytt läge, pekaren som stod kvar lämnar. Sedan står pekaren lift_mm ovanför
	 * fingret (10 mm på 107 mm och 800 bildpunkter: 74), och trycket klickar där (klart direkt
	 * när nästa finger går ned). Nära överkanten stannar den vid 0. */
	n = st.ntouch = 0;
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_HOVER, 10);
	const int lift = 10 * SCREEN_W / 107;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0 + 200, 7000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 7100000;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, app_rect.y + 20, 8000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 8000000 + (PK_WL_TAP_MS + 10) * 1000; /* inget klick, inget högerklick */
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_LEAVE, -1, F, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 1,
		F, TC_P_BUTTON, 0, F, TC_P_MOTION, -1, F);
	pump_click(c); /* inget klick väntar */
	CHECK_EQ(st.ntouch, n + 14);
	if (st.ntouch == n + 14) {
		CHECK(st.touch[n + 4].x == 100 && st.touch[n + 4].y == 300 - lift);
		CHECK(st.touch[n + 6].x == 100 && st.touch[n + 6].y == 300 - lift);
		CHECK(st.touch[n + 12].y == 0);
	}

	/* Med '|skala=2' också: höjden räknas i appytans bildpunkter, sedan delas pekaren med 2. */
	pk_wl_set_scale(S.wl, wc, 2);
	pump(c, NULL);
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0 + 200, 9000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 9100000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	int m = -1, b = -1;
	for (int i = 0; i < st.ntouch; i++) {
		if (st.touch[i].type == TC_P_MOTION && m < 0)
			m = i;
		if (st.touch[i].type == TC_P_BUTTON && b < 0)
			b = i;
	}
	CHECK(m >= 0 && b > m);
	if (m >= 0)
		CHECK(st.touch[m].x == 50 && st.touch[m].y == (300 - lift) / 2.0);

	/* Ett klick vars knapp är nere när appen döljs: knappen upp före leave. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0 + 200, 9500000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 9600000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pk_wl_show(S.wl, NULL);
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 1, F, TC_P_BUTTON, 0, F, TC_P_LEAVE, -1, F);
	pk_wl_set_scale(S.wl, wc, 1);

	/* En rad per gest med tid, mm och beslut. */
	pk_wl_set_mouse_log(S.wl, NULL);
	fclose(log);
	int lines = 0;
	for (const char *p = logbuf; *p; p++)
		lines += *p == '\n';
	CHECK_EQ(lines, 14);
	CHECK(strstr(logbuf, "mus hover: 400 ms, 0.5 mm (längst 4.1 mm), still 400 ms: klick\n"));
	CHECK(strstr(logbuf, ": svep, still sedan: klick\n"));
	CHECK(strstr(logbuf, "still 100 ms: svep\n"));
	CHECK(strstr(logbuf, "475 ms, 0.0 mm (längst 0.0 mm), still 475 ms: för långt för klick\n"));
	CHECK(strstr(logbuf, ": högerklick\n"));
	CHECK(strstr(logbuf, "mus hover: 100 ms: två fingrar, högerklick\n"));
	CHECK(strstr(logbuf, ": två fingrar, drag\n"));
	free(logbuf);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/* PK_MOUSE_PAD: faktorn för en förflyttning (dx, dy) bildpunkter på dt µs med faktorn f, som i
 * servern (107 mm på 800 bildpunkter). */
static double pad_gain(int dx, int dy, uint64_t dt, double f)
{
	double v = sqrt((double)dx * dx + (double)dy * dy) * 107 / SCREEN_W * 1e6 / dt;
	return f * fmin(1 + v / PK_WL_PAD_ACCEL_MMS, PK_WL_PAD_ACCEL_MAX);
}

static bool near(double a, double b)
{
	return fabs(a - b) < 0.05;
}

/* Finger slot från (x, y) (där det står vid tiden t) dx, dy i steps lika steg, ett per dt µs, som
 * pekskärmen skickar ett svep. */
static void swipe(int slot, int x, int y, int dx, int dy, uint64_t t, uint64_t dt, int steps)
{
	for (int i = 1; i <= steps; i++) {
		struct pk_touch_event ev = { PK_TOUCH_MOTION, slot, x + dx * i / steps, y + dy * i / steps, t + dt * i };
		CHECK(pk_wl_touch(S.wl, &ev));
	}
}

/* Index för den sista händelsen av typen type i st, -1 = ingen. */
static int last_of(const struct tc_state *st, int type)
{
	int m = -1;
	for (int i = 0; i < st->ntouch; i++)
		if (st->touch[i].type == type)
			m = i;
	return m;
}

/* Styrplatta ('|mus=styr', PK_MOUSE_PAD): pekaren hoppar aldrig till fingret. Den börjar mitt i
 * appytan, ett svep flyttar den relativt (snabbare svep längre, högst dubbelt) inom appytan, ett
 * tryck klickar där pekaren stod (darret räknas inte), ett svep klickar aldrig; långt tryck och
 * två fingrar som i PK_MOUSE_HOVER, men draget med två fingrar flyttar pekaren relativt. Faktorn
 * (arg i tiondelar) och skalan. Varje gest blir en rad i loggen. */
static void test_mouse_pad(void)
{
	struct tc_state st;
	struct tc *c = connect_client_flags(&st, TC_POINTER);
	CHECK(c != NULL);
	if (!c)
		return;
	char *logbuf = NULL;
	size_t loglen = 0;
	FILE *log = open_memstream(&logbuf, &loglen);
	pk_wl_set_mouse_log(S.wl, log);
	struct wl_client *wc = last_client;
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_PAD, 0);
	pump(c, NULL);
	CHECK(st.seat_caps & WL_SEAT_CAPABILITY_POINTER);
	CHECK(!(st.seat_caps & WL_SEAT_CAPABILITY_TOUCH));
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	const int x0 = 100, y0 = app_rect.y + 100, mm4 = 4 * SCREEN_W / 107;
	const double cx = app_rect.w / 2, cy = app_rect.h / 2;

	/* Långsamt svep (20 mm/s): enter mitt i appytan, inte där fingret är, och ingen motion förrän
	 * fingret rör sig; sedan fingrets förflyttning, nästan 1:1. Ingen knapp, ingen leave. */
	int n = st.ntouch = 0;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, x0, y0, 1000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	swipe(0, x0, y0, 60, 18, 1000000, 70000, 6);
	ev = (struct pk_touch_event){ PK_TOUCH_UP, 0, x0 + 60, y0 + 18, 1420000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1,
		F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);
	double g = pad_gain(10, 3, 70000, 1), px = cx + 60 * g, py = cy + 18 * g;
	CHECK(g > 0.99 && g < 1.01); /* ingen acceleration: 1:1 */
	if (st.ntouch == n + 14) {
		CHECK(st.touch[n].x == cx && st.touch[n].y == cy);
		CHECK(near(st.touch[n + 12].x, px) && near(st.touch[n + 12].y, py));
		px = st.touch[n + 12].x;
		py = st.touch[n + 12].y;
	}

	/* Tryck någon helt annanstans som darrar 4 mm: ingen enter, darret flyttar pekaren lite,
	 * men klicket (motion, ned en bildruta senare, upp) går där pekaren stod. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0 + 300, y0 + 400, 3000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 300 + mm4, y0 + 400, 3050000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 3000000 + (PK_WL_TAP_MS - 50) * 1000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);
	bool motion_first;
	int frames = sample_click(c, &st, n, &motion_first);
	CHECK(motion_first);
	CHECK(frames >= PK_WL_CLICK_HOLD_MS / 16 - 1);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 1, F, TC_P_BUTTON, 0, F);
	CHECK(st.touch[n].x >= px + mm4 - 1 && st.touch[n].y == py);
	CHECK(st.touch[n + 2].x == px && st.touch[n + 2].y == py);

	/* Kort svep som står still på slutet: inget klick (som en styrplatta). Snabbare svep tar
	 * pekaren lika långt som långsamt: ingen acceleration, 1:1. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 3500000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 - 60, y0, 3580000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 3580000 + PK_WL_STILL_MS * 1000 + 10000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F);
	g = pad_gain(60, 0, 80000, 1);
	CHECK(g > 0.99 && g < 1.01);
	CHECK(near(st.touch[n].x, px - 60 * g) && st.touch[n].y == py);
	px = st.touch[n].x;

	/* Mycket snabbt: fortfarande 1:1. Och pekaren stannar vid appytans kanter. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 4000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 30, y0, 4005000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 + 700, y0 - 900, 4100000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);
	if (st.ntouch == n + 4) {
		CHECK(near(st.touch[n].x, px + 30));
		CHECK(st.touch[n + 2].x == app_rect.w - 1 && st.touch[n + 2].y == 0);
	}
	px = app_rect.w - 1;
	py = 0;

	/* Långt tryck: högerklick där pekaren står. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0 + 300, 5000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0, y0 + 300, 5000000 + PK_WL_LONG_PRESS_MS * 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	ev.t_us += 100000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_BUTTON, 3, F, TC_P_BUTTON, 2, F, TC_P_MOTION, -1, F);
	CHECK(st.touch[n].x == px && st.touch[n].y == py);

	/* Tryck med två fingrar: högerklick där pekaren står. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 6000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	struct pk_touch_event ev2 = { PK_TOUCH_DOWN, 1, x0 + 100, y0, 6020000 };
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev2.type = PK_TOUCH_UP;
	ev2.t_us = 6100000;
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev.type = PK_TOUCH_UP;
	ev.t_us = 6110000;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump_click(c);
	PTR_SEQ(st, n, TC_P_MOTION, -1, F, TC_P_BUTTON, 3, F, TC_P_BUTTON, 2, F);
	CHECK(st.touch[n].x == px && st.touch[n].y == py);

	/* Svep med två fingrar: vänster ned när det andra rört sig, pekaren flyttas relativt efter
	 * det första, vänster upp när det lyfts. */
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 7000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev2 = (struct pk_touch_event){ PK_TOUCH_DOWN, 1, x0 + 100, y0, 7010000 };
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev2 = (struct pk_touch_event){ PK_TOUCH_MOTION, 1, x0 + 140, y0 + 40, 7050000 };
	CHECK(pk_wl_touch(S.wl, &ev2));
	ev = (struct pk_touch_event){ PK_TOUCH_MOTION, 0, x0 - 40, y0 + 40, 7900000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev2.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev2));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_BUTTON, 1, F, TC_P_MOTION, -1, F, TC_P_BUTTON, 0, F);
	g = pad_gain(40, 40, 900000, 1);
	if (st.ntouch == n + 6) {
		CHECK(near(st.touch[n + 2].x, px - 40 * g) && near(st.touch[n + 2].y, 40 * g));
		px = st.touch[n + 2].x;
		py = st.touch[n + 2].y;
	}

	/* Faktorn 1,5 ('|mus=styr:1.5'): nytt läge, pekaren lämnar och kommer tillbaka där den
	 * stod. */
	pk_wl_set_mouse(S.wl, wc, PK_MOUSE_PAD, 15);
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 8000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	swipe(0, x0, y0, -120, 0, 8000000, 50000, 6);
	ev = (struct pk_touch_event){ PK_TOUCH_UP, 0, x0 - 120, y0, 8300000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	PTR_SEQ(st, n, TC_P_LEAVE, -1, F, TC_P_ENTER, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1,
		F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F, TC_P_MOTION, -1, F);
	if (st.ntouch == n + 16) {
		CHECK(st.touch[n + 2].x == px && st.touch[n + 2].y == py);
		CHECK(near(st.touch[n + 14].x, px - 120 * pad_gain(20, 0, 50000, 1.5)));
	}

	/* '|skala=2': pekaren hålls inom den halva appytan och rör sig hälften så långt i
	 * klientens bildpunkter. */
	pk_wl_set_scale(S.wl, wc, 2);
	pump(c, NULL);
	n = st.ntouch = 0;
	ev = (struct pk_touch_event){ PK_TOUCH_DOWN, 0, x0, y0, 10000000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	swipe(0, x0, y0, -40, 0, 10000000, 50000, 4);
	ev = (struct pk_touch_event){ PK_TOUCH_UP, 0, x0 - 40, y0, 10200000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	int m = last_of(&st, TC_P_ENTER), k = last_of(&st, TC_P_MOTION);
	CHECK(m >= 0 && k > m);
	if (m >= 0 && k > m) {
		CHECK(st.touch[m].x == app_rect.w / 2 - 1);
		CHECK(near(st.touch[k].x, app_rect.w / 2 - 1 - 40 * pad_gain(10, 0, 50000, 1.5) / 2));
	}
	pk_wl_set_scale(S.wl, wc, 1);

	/* En rad per gest, utan "still" (ett svep klickar aldrig). */
	pk_wl_set_mouse_log(S.wl, NULL);
	fclose(log);
	int lines = 0;
	for (const char *p = logbuf; *p; p++)
		lines += *p == '\n';
	CHECK_EQ(lines, 9);
	CHECK(strstr(logbuf, "mus styr: 420 ms, 8.4 mm (längst 8.4 mm): svep\n"));
	CHECK(strstr(logbuf, "mus styr: 400 ms, 3.9 mm (längst 3.9 mm): klick\n"));
	CHECK(strstr(logbuf, "mus styr: 240 ms, 8.0 mm (längst 8.0 mm): svep\n"));
	CHECK(strstr(logbuf, ": högerklick\n"));
	CHECK(strstr(logbuf, "mus styr: 100 ms: två fingrar, högerklick\n"));
	CHECK(strstr(logbuf, ": två fingrar, drag\n"));
	CHECK(!strstr(logbuf, "still"));
	free(logbuf);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

#undef F

/* Appytan i en ny storlek: som wl_app gör när skärmen vrids eller en annan app visas. */
static void set_area(struct pk_rect r)
{
	bool vis = S.comp.surf[PK_SURF_APP].visible;
	pk_surface_alloc(&S.comp, PK_SURF_APP, r.x, r.y, r.w, r.h);
	pk_wl_configure(S.wl);
	pk_surface_set_visible(&S.comp, PK_SURF_APP, vis);
}

/*
 * Vriden skärm (läge 1, liggande 1280x800): den visade klienten får configure och wl_output i
 * appytans nya storlek, bilden syns vriden medurs på panelen och pek kommer i skärmens
 * (vridna) koordinater. En dold klient behåller sin storlek tills den visas.
 */
static void test_landscape(void)
{
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	struct tc_state sa, sb;
	struct tc *a = connect_client(&sa);
	CHECK(a != NULL);
	if (!a)
		return;
	struct wl_client *wa = last_client;
	pump(a, NULL);
	CHECK_EQ(sa.mode_w, app_rect.w);
	int done0 = sa.out_done;
	pk_comp_set_rot(&S.comp, 1);
	const struct pk_rect land = { 0, 0, SCREEN_H, SCREEN_W };
	set_area(land);
	pump(a, NULL);
	/* wl_output följer med: liggande appyta, millimetrarna vridna, ny done. */
	CHECK_EQ(sa.mode_w, SCREEN_H);
	CHECK_EQ(sa.mode_h, SCREEN_W);
	CHECK_EQ(sa.out_w_mm, 172);
	CHECK_EQ(sa.out_h_mm, 107);
	CHECK_EQ(sa.out_done, done0 + 1);
	tc_make_toplevel(a);
	pump(a, NULL);
	CHECK_EQ(sa.cfg_w, SCREEN_H);
	CHECK_EQ(sa.cfg_h, SCREEN_W);
	/* Allt rött, sedan ett grönt hörn uppe till vänster i appen (100 x 50). */
	tc_draw(a, land.w, land.h, 0xffff0000, 0, 0, land.w, land.h);
	pump(a, NULL);
	tc_draw(a, land.w, land.h, 0xff00ff00, 0, 0, 100, 50);
	pump(a, NULL);
	CHECK(app->visible);
	/* Appens (x, y) syns på panelen i (SCREEN_W - 1 - y, x). */
	CHECK_EQ(screen_px(SCREEN_W - 1, 0), 0x00ff00);
	CHECK_EQ(screen_px(SCREEN_W - 50, 99), 0x00ff00);
	CHECK_EQ(screen_px(SCREEN_W - 51, 0), 0xff0000);
	CHECK_EQ(screen_px(SCREEN_W - 1, 100), 0xff0000);
	CHECK_EQ(screen_px(0, SCREEN_H - 1), 0xff0000); /* nere till vänster: appens nedre högra hörn */

	/* Pek i skärmens koordinater (main vrider panelens): appens egna. */
	int n0 = sa.ntouch;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 5, 9, 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_MOTION;
	ev.x += 20;
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(a, NULL);
	CHECK_EQ(sa.ntouch, n0 + 6);
	CHECK(sa.touch[n0].type == TC_DOWN && sa.touch[n0].x == 5 && sa.touch[n0].y == 9);
	CHECK(sa.touch[n0 + 2].type == TC_MOTION && sa.touch[n0 + 2].x == 25 && sa.touch[n0 + 2].y == 9);

	/* Skärmen stående igen medan en annan klient visas: den visade får den stående appytan, den
	 * dolda liggande behåller sin storlek. */
	struct tc *b = connect_client(&sb);
	CHECK(b != NULL);
	if (!b)
		return;
	pump(a, b);
	pk_comp_set_rot(&S.comp, 0);
	set_area(app_rect);
	tc_make_toplevel(b);
	pump(a, b);
	CHECK_EQ(sb.cfg_w, app_rect.w);
	CHECK_EQ(sb.cfg_h, app_rect.h);
	CHECK_EQ(sb.mode_w, app_rect.w);
	CHECK_EQ(sa.mode_w, SCREEN_H); /* den dolda liggande har kvar sin */
	CHECK_EQ(sa.out_done, done0 + 1);
	CHECK(!sa.activated);
	CHECK_EQ(sa.cfg_w, SCREEN_H);
	CHECK_EQ(sa.cfg_h, SCREEN_W);
	tc_draw(b, app_rect.w, app_rect.h, 0xff0000ff, 0, 0, app_rect.w, app_rect.h);
	pump(a, b);
	CHECK_EQ(screen_px(10, app_rect.y + 10), 0x0000ff);

	/* Den liggande visas på den stående skärmen: den får den stående appytans storlek. */
	pk_wl_show(S.wl, wa);
	pump(a, b);
	CHECK(sa.activated);
	CHECK_EQ(sa.cfg_w, app_rect.w);
	CHECK_EQ(sa.cfg_h, app_rect.h);
	CHECK_EQ(sa.mode_w, app_rect.w);
	CHECK_EQ(sa.mode_h, app_rect.h);
	CHECK_EQ(sa.out_done, done0 + 2);
	CHECK_EQ(sb.cfg_w, app_rect.w);

	tc_disconnect(b);
	close_window(a);
}

/* foot: underytor, urklippshanteraren och server-side dekoration finns; en underyta på (10,10)
 * syns i appytan ovanför föräldern, flyttas vid förälderns commit och försvinner med sig själv. */
static void test_subsurface(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	CHECK(st.subcompositor);
	CHECK(st.data_device_manager);
	CHECK(st.decoration_manager);
	tc_decorate(c);
	tc_use_clipboard(c);
	pump(c, NULL);
	CHECK_EQ(st.deco_mode, 2); /* ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE */

	int y = app_rect.y;
	tc_sub_create(c);
	tc_sub_position(c, 10, 10);
	tc_commit(c);
	tc_sub_draw(c, 50, 40, 0xffff0000);
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y + 10), 0xff0000);
	CHECK_EQ(screen_px(59, y + 49), 0xff0000);
	CHECK_EQ(screen_px(60, y + 10), 0x0000ff);
	CHECK_EQ(screen_px(9, y + 9), 0x0000ff);
	CHECK_EQ(screen_px(10, y + 50), 0x0000ff);

	/* Ny position gäller först när föräldern committar. */
	tc_sub_position(c, 100, 100);
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y + 10), 0xff0000);
	tc_commit(c);
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y + 10), 0x0000ff);
	CHECK_EQ(screen_px(100, y + 100), 0xff0000);

	/* Föräldern ritar om: underytan ligger kvar ovanpå. */
	tc_draw(c, app_rect.w, app_rect.h, 0xff00ff00, 0, 0, app_rect.w, app_rect.h);
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y + 10), 0x00ff00);
	CHECK_EQ(screen_px(100, y + 100), 0xff0000);
	/* Under föräldern syns den inte; ovanför igen syns den. */
	tc_sub_place(c, false);
	pump(c, NULL);
	CHECK_EQ(screen_px(100, y + 100), 0x00ff00);
	tc_sub_place(c, true);
	pump(c, NULL);
	CHECK_EQ(screen_px(100, y + 100), 0xff0000);

	/* Underytan förstörs: borta. */
	tc_sub_destroy(c);
	pump(c, NULL);
	CHECK_EQ(screen_px(100, y + 100), 0x00ff00);
	CHECK_EQ(screen_px(149, y + 139), 0x00ff00);
	CHECK_EQ(tc_error(c), 0);

	/* Föräldern förstörs med en underyta kvar: inget krasch, appen avkartas. */
	tc_sub_create(c);
	tc_sub_draw(c, 20, 20, 0xffff0000);
	pump(c, NULL);
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK(!pk_wl_mapped(S.wl));
	tc_sub_draw(c, 20, 20, 0xffffffff); /* föräldralös: syns inte */
	pump(c, NULL);
	CHECK_EQ(screen_px(5, y + 5), 0);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

static long damage_area(void)
{
	long n = 0;
	for (int i = 0; i < S.comp.cur.n; i++)
		n += (long)S.comp.cur.r[i].w * S.comp.cur.r[i].h;
	return n;
}

/* Fyller fönstret appytan ensamt visas dess bild direkt (ingen kopia till appytans egen bild); med en
 * underyta, en annan storlek, dolt eller borta ritas appytan ur trädet igen, hel. */
static void test_direct(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff112233);
	CHECK(c != NULL);
	if (!c)
		return;
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	const int y = app_rect.y, w = app_rect.w, h = app_rect.h;
	CHECK(app->src != NULL);
	CHECK_EQ(screen_px(100, y + 100), 0x112233);
	/* Bara skadan kopieras: resten står kvar från förra bilden. */
	tc_draw(c, w, h, 0xff445566, 20, 20, 10, 10);
	pump(c, NULL);
	CHECK(app->src != NULL);
	CHECK_EQ(screen_px(25, y + 25), 0x445566);
	CHECK_EQ(screen_px(100, y + 100), 0x112233);

	/* En underyta: appytans egen bild ritas hel ur trädet, också det som ändrades i direktläget. */
	tc_sub_create(c);
	tc_sub_position(c, 0, 0);
	tc_commit(c);
	tc_sub_draw(c, 10, 10, 0xffff0000);
	pump(c, NULL);
	CHECK(app->src == NULL);
	CHECK_EQ(*pk_fb_at(&app->fb, 5, 5) & 0xffffff, 0xff0000);
	CHECK_EQ(*pk_fb_at(&app->fb, 25, 25) & 0xffffff, 0x445566);
	CHECK_EQ(*pk_fb_at(&app->fb, 100, 100) & 0xffffff, 0x112233);
	CHECK_EQ(screen_px(5, y + 5), 0xff0000);
	CHECK_EQ(screen_px(25, y + 25), 0x445566);
	CHECK_EQ(*pk_fb_at(&app->fb, w - 1, h - 1) & 0xffffff, 0x112233);
	CHECK_EQ(screen_px(w - 1, kbd_rect.y - 1), 0x112233); /* tangentbordet täcker appens nederkant */
	tc_sub_destroy(c);
	pump(c, NULL);
	CHECK(app->src != NULL);
	CHECK_EQ(screen_px(5, y + 5), 0x112233);

	/* En mindre bild: inte direkt, svart där den inte når. Full storlek igen: direkt. */
	tc_draw(c, w - 100, h, 0xff778899, 0, 0, w - 100, h);
	pump(c, NULL);
	CHECK(app->src == NULL);
	CHECK_EQ(screen_px(10, y + 10), 0x778899);
	CHECK_EQ(screen_px(w - 50, y + 10), 0);
	tc_draw(c, w, h, 0xff0000ff, 0, 0, w, h);
	pump(c, NULL);
	CHECK(app->src != NULL);
	CHECK_EQ(screen_px(w - 50, y + 10), 0x0000ff);

	/* Dold: ingen direkt bild; visad igen: direkt, med samma bild. */
	pk_wl_show(S.wl, NULL);
	pump(c, NULL);
	CHECK(app->src == NULL);
	pk_wl_show(S.wl, last_client);
	pump(c, NULL);
	CHECK(app->src != NULL);
	CHECK_EQ(screen_px(10, y + 10), 0x0000ff);

	/* Fönstret förstörs medan det visas direkt: appytan släpper bilden. */
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK(app->src == NULL);
	CHECK_EQ(*pk_fb_at(&app->fb, 10, 10) & 0xffffff, 0);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/*
 * wp_viewporter: en liggande app i helskärm skickar en buffert hälften så stor som appytan med
 * målet = appytan. Bilden visas direkt och skalas upp 2x i vridningen; skadan i bufferten blir
 * dubbelt så stor på skärmen; wl_surface.damage med viewport skadar allt; en källa (4x) och en
 * kvot som inte är ett heltal; utan viewport är ytan buffertens storlek igen.
 */
static int vp_bad(int w, int h, uint32_t base, int sx, int sy, int sw, int sh, int x0, int y0, int x1, int y1)
{
	if (y1 > kbd_rect.y) /* tangentbordsytan (synlig i riggen) ligger över appens vänstra nederdel */
		y1 = kbd_rect.y;
	int bad = 0;
	for (int y = y0; y < y1; y += 7)
		for (int x = x0; x < x1; x += 5)
			bad += rot_px(x, y) != TC_PATTERN(base, sx + (2 * x + 1) * sw / (2 * w), sy + (2 * y + 1) * sh / (2 * h));
	return bad;
}

static void test_viewport(void)
{
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	struct tc_state st;
	struct tc *c = connect_client(&st);
	CHECK(c != NULL);
	if (!c)
		return;
	pump(c, NULL);
	CHECK(st.viewporter);
	pk_comp_set_rot(&S.comp, 1);
	const struct pk_rect land = { 0, 0, SCREEN_H, SCREEN_W };
	const int W = land.w, H = land.h;
	set_area(land);
	tc_make_toplevel(c);
	pump(c, NULL);
	CHECK(st.cfg_w == W && st.cfg_h == H);
	tc_viewport(c, -1, -1, -1, -1, W, H);
	tc_draw_pattern(c, W / 2, H / 2, 0x100000, 0, 0, W / 2, H / 2, false);
	pump(c, NULL);
	CHECK(app->visible);
	CHECK(app->src != NULL && app->src->w == W / 2 && app->src->h == H / 2); /* direkt, skalas vid målningen */
	CHECK_EQ(vp_bad(W, H, 0x100000, 0, 0, W / 2, H / 2, 0, 0, W, H), 0);
	CHECK_EQ(rot_px(W - 1, H - 1), TC_PATTERN(0x100000, W / 2 - 1, H / 2 - 1));

	/* Bara skadan (10, 10, 5, 5) i bufferten kopieras, och syns som (20, 20, 10, 10). */
	tc_draw_pattern(c, W / 2, H / 2, 0x200000, 10, 10, 5, 5, false);
	pump(c, NULL);
	CHECK_EQ(vp_bad(W, H, 0x200000, 0, 0, W / 2, H / 2, 20, 20, 30, 30), 0);
	CHECK_EQ(rot_px(30, 30), TC_PATTERN(0x100000, 15, 15));
	CHECK_EQ(rot_px(19, 25), TC_PATTERN(0x100000, 9, 12));
	/* wl_surface.damage (ytans koordinater) med viewport: hela bufferten. */
	tc_draw_pattern(c, W / 2, H / 2, 0x300000, 0, 0, 2, 2, true);
	pump(c, NULL);
	CHECK_EQ(vp_bad(W, H, 0x300000, 0, 0, W / 2, H / 2, 0, 0, W, H), 0);

	/* Pek är i ytans koordinater: appytans, oskalade. */
	int n0 = st.ntouch;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 100, 60, 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	CHECK(st.ntouch > n0 && st.touch[n0].type == TC_DOWN && st.touch[n0].x == 100 && st.touch[n0].y == 60);

	/* En källa (10, 20) W/8 x H/8 till hela appytan (4x), utan ny buffert: gäller vid commit. */
	tc_viewport(c, 10, 20, W / 8, H / 8, W, H);
	pump(c, NULL);
	CHECK_EQ(rot_px(0, 0), TC_PATTERN(0x300000, 0, 0)); /* inte förrän commit */
	tc_commit(c);
	pump(c, NULL);
	CHECK(app->src != NULL && app->src->w == W / 8);
	CHECK_EQ(vp_bad(W, H, 0x300000, 10, 20, W / 8, H / 8, 0, 0, W, H), 0);
	/* Ingen heltalskvot: 3/5 av appytan. */
	tc_viewport(c, -1, -1, -1, -1, W, H);
	tc_draw_pattern(c, W * 3 / 5, H * 3 / 5, 0x400000, 0, 0, W, H, false);
	pump(c, NULL);
	CHECK_EQ(vp_bad(W, H, 0x400000, 0, 0, W * 3 / 5, H * 3 / 5, 0, 0, W, H), 0);

	/* Utan viewport: ytan är bufferten (3/5), inte direkt, svart utanför. */
	tc_viewport_destroy(c);
	tc_commit(c);
	pump(c, NULL);
	CHECK(app->src == NULL);
	CHECK_EQ(rot_px(3, 5), TC_PATTERN(0x400000, 3, 5));
	CHECK_EQ(rot_px(W - 10, 10), 0);
	CHECK_EQ(tc_error(c), 0);

	/* Två viewports för samma yta: protokollfel. */
	tc_viewport_twice(c);
	pump(c, NULL);
	const char *iface = NULL;
	CHECK_EQ(tc_protocol_error(c, &iface), 0); /* VIEWPORT_EXISTS */
	CHECK(iface && !strcmp(iface, "wp_viewporter"));
	close_window(c);
	pk_comp_set_rot(&S.comp, 0);
	set_area(app_rect);
}

/*
 * Klientskala (pk_wl_set_scale, '|skala=N'): klienten får appytan delad med N, dess bild skalas
 * upp N gånger (direkt i vridningen när den fyller appytan), en underyta också, och pek kommer
 * delat med N. Ändrad skala gäller direkt.
 */
static void test_client_scale(void)
{
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	struct tc_state st;
	struct tc *c = connect_client(&st);
	CHECK(c != NULL);
	if (!c)
		return;
	pk_wl_set_scale(S.wl, last_client, 2);
	pump(c, NULL);
	pk_comp_set_rot(&S.comp, 1);
	const struct pk_rect land = { 0, 0, SCREEN_H, SCREEN_W };
	const int W = land.w, H = land.h;
	set_area(land);
	tc_make_toplevel(c);
	pump(c, NULL);
	CHECK(st.cfg_w == W / 2 && st.cfg_h == H / 2);
	CHECK(st.mode_w == W / 2 && st.mode_h == H / 2);
	CHECK(st.out_w_mm == 172 && st.out_h_mm == 107); /* samma panel */
	tc_draw_pattern(c, W / 2, H / 2, 0x500000, 0, 0, W / 2, H / 2, false);
	pump(c, NULL);
	CHECK(app->src != NULL && app->src->w == W / 2);
	CHECK_EQ(vp_bad(W, H, 0x500000, 0, 0, W / 2, H / 2, 0, 0, W, H), 0);
	/* Skadan (10, 10, 5, 5) syns som (20, 20, 10, 10). */
	tc_draw_pattern(c, W / 2, H / 2, 0x600000, 10, 10, 5, 5, false);
	pump(c, NULL);
	CHECK_EQ(vp_bad(W, H, 0x600000, 0, 0, W / 2, H / 2, 20, 20, 30, 30), 0);
	CHECK_EQ(rot_px(30, 30), TC_PATTERN(0x500000, 15, 15));

	/* Pek delat med 2, med halva bildpunkter. */
	int n0 = st.ntouch;
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, 101, 60, 1000 };
	CHECK(pk_wl_touch(S.wl, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wl_touch(S.wl, &ev));
	pump(c, NULL);
	CHECK(st.ntouch > n0 && st.touch[n0].type == TC_DOWN && st.touch[n0].x == 50.5 && st.touch[n0].y == 30);

	/* En underyta på (10, 10), 20 x 20: på skärmen (20, 20), 40 x 40; appytan ritas ur trädet. */
	tc_sub_create(c);
	tc_sub_position(c, 10, 10);
	tc_commit(c);
	tc_sub_draw(c, 20, 20, 0xffff0000);
	pump(c, NULL);
	CHECK(app->src == NULL);
	CHECK_EQ(rot_px(20, 20), 0xff0000);
	CHECK_EQ(rot_px(59, 59), 0xff0000);
	CHECK_EQ(rot_px(60, 60), TC_PATTERN(0x500000, 30, 30)); /* utanför skadan: förra bilden */
	CHECK_EQ(rot_px(19, 19), TC_PATTERN(0x500000, 9, 9));
	tc_sub_destroy(c);
	pump(c, NULL);
	CHECK(app->src != NULL);

	/* Skala 3: 426 x 266, ingen jämn kvot mot appytan: ritas ur trädet, svart i kanten. */
	pk_wl_set_scale(S.wl, last_client, 3);
	pump(c, NULL);
	CHECK(st.cfg_w == W / 3 && st.cfg_h == H / 3);
	tc_draw_pattern(c, W / 3, H / 3, 0x700000, 0, 0, W / 3, H / 3, false);
	pump(c, NULL);
	CHECK(app->src == NULL);
	CHECK_EQ(rot_px(3 * 100 + 2, 3 * 50 + 1), TC_PATTERN(0x700000, 100, 50));
	CHECK_EQ(rot_px(W - 1, 10), 0);
	/* Tillbaka till 1: hela appytan igen. */
	pk_wl_set_scale(S.wl, last_client, 1);
	pump(c, NULL);
	CHECK(st.cfg_w == W && st.cfg_h == H);
	CHECK(st.mode_w == W);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
	pk_comp_set_rot(&S.comp, 0);
	set_area(app_rect);
}

/* Granskning av underytorna (261216-1101-3dk), ett test per punkt. */
static void test_subsurface_review(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	int y = app_rect.y;

	/* 1: barn till en avkartad underyta syns inte. */
	tc_sub_create(c);
	tc_sub_position(c, 10, 10);
	tc_commit(c);
	tc_sub_draw(c, 50, 50, 0xffff0000);
	pump(c, NULL);
	tc_sub2_create(c, 100, 0, 20, 20, 0xff00ff00); /* på (110, 10), utanför föräldern */
	tc_sub_draw(c, 50, 50, 0xffff0000);              /* positionen gäller vid förälderns commit */
	pump(c, NULL);
	CHECK_EQ(screen_px(115, y + 15), 0x00ff00);
	tc_sub_attach_null(c);
	pump(c, NULL);
	CHECK_EQ(screen_px(20, y + 20), 0x0000ff);
	CHECK_EQ(screen_px(115, y + 15), 0x0000ff);

	/* 5: en commit med liten skada på en underyta vars barn ligger utanför den ritar bara om
	 * det skadade, inte hela trädet två gånger. */
	tc_sub_draw(c, 50, 50, 0xffff0000);
	pump(c, NULL);
	CHECK_EQ(screen_px(115, y + 15), 0x00ff00);
	tc_sub_draw_part(c, 50, 50, 0xffff0000, 20, 20, 4, 4);
	tc_flush(c);
	for (int i = 0; i < 3 && !pk_comp_has_damage(&S.comp); i++) {
		usleep(1000);
		pk_wl_dispatch(S.wl);
	}
	CHECK(pk_comp_has_damage(&S.comp));
	CHECK(damage_area() <= 16);
	pump(c, NULL);

	/* 4: position nära INT32_MAX/MIN: klampas (UBSan tyst), underytan syns inte i appytan. */
	tc_sub_position(c, 2147483647, -2147483647 - 1);
	tc_commit(c);
	pump(c, NULL);
	CHECK_EQ(screen_px(20, y + 20), 0x0000ff);
	CHECK_EQ(tc_error(c), 0);

	/* 2: dekoration som begärs efter första configure följs av en xdg_surface.configure. */
	int cfg = st.configures;
	tc_decorate_mode(c, false);
	pump(c, NULL);
	CHECK_EQ(st.deco_mode, 2);
	CHECK(st.configures >= cfg + 1);
	CHECK_EQ(tc_error(c), 0);

	/* 3: en underyta kan inte också bli xdg_surface. */
	tc_sub_get_xdg_surface(c);
	pump(c, NULL);
	CHECK(tc_error(c) != 0);
	close_window(c);
}


/* Globalen, feedback (v4) och modifier-händelserna (v3); bilder via create_immed och create
 * hamnar i appytan med release och frame; delskador, ABGR, offset/stride, dold klient och
 * underyta fungerar som för shm. */
static void test_dmabuf(void)
{
	CHECK(S.dma != NULL);
	struct tc_state st;
	struct tc *c = S.dma ? open_window(&st, 0, 0xff0000ff) : NULL;
	CHECK(c != NULL);
	if (!c)
		return;
	int y0 = app_rect.y, W = app_rect.w, H = app_rect.h;
	CHECK_EQ(st.dmabuf_version, 4);
	CHECK_EQ(st.dmabuf_modifiers, 0);
	tc_dmabuf_feedback(c, false);
	pump(c, NULL);
	CHECK_EQ(st.fb_done, 1);
	CHECK_EQ(st.fb_main_dev, TEST_RENDER_DEV);
	CHECK_EQ(st.fb_formats, 4);
	CHECK_EQ(st.fb_table_linear, 4);
	CHECK(st.fb_table_xrgb);
	tc_dmabuf_feedback(c, true);
	pump(c, NULL);
	CHECK_EQ(st.fb_done, 2);
	CHECK_EQ(st.fb_formats, 4);

	/* create_immed: hela bilden, synk runt kopian, release och frame som shm. */
	memset(&SY, 0, sizeof(SY));
	int rel = st.releases, fr = st.frames_done;
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff112233, .immed = true });
	pump(c, NULL);
	CHECK_EQ(tc_error(c), 0);
	CHECK_EQ(screen_px(10, y0 + 10), 0x112233);
	CHECK_EQ(screen_px(W - 1, kbd_rect.y - 1), 0x112233); /* tangentbordet ligger över resten */
	CHECK_EQ(st.releases, rel + 1);
	CHECK_EQ(st.frames_done, fr + 1);
	CHECK_EQ(SY.starts, 1);
	CHECK_EQ(SY.ends, 1);
	CHECK(!SY.bad_order && !SY.open);

	/* create (created-händelsen), bara det skadade kopieras. */
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff445566, .dx = 100, .dy = 100, .dw = 20, .dh = 10 });
	pump(c, NULL);
	CHECK_EQ(st.dmabuf_created, 1);
	CHECK_EQ(st.dmabuf_failed, 0);
	CHECK_EQ(screen_px(100, y0 + 100), 0x445566);
	CHECK_EQ(screen_px(119, y0 + 109), 0x445566);
	CHECK_EQ(screen_px(120, y0 + 100), 0x112233);
	CHECK_EQ(st.releases, rel + 2);
	/* Skada som inte börjar eller slutar på 16 byte (kopian läser 64 byte åt gången i mitten). */
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff0a0b0c, .dx = 3, .dy = 1, .dw = 45, .dh = 2 });
	pump(c, NULL);
	CHECK_EQ(screen_px(2, y0 + 1), 0x112233);
	CHECK_EQ(screen_px(3, y0 + 1), 0x0a0b0c);
	CHECK_EQ(screen_px(20, y0 + 2), 0x0a0b0c);
	CHECK_EQ(screen_px(47, y0 + 2), 0x0a0b0c);
	CHECK_EQ(screen_px(48, y0 + 2), 0x112233);
	CHECK_EQ(screen_px(3, y0 + 3), 0x112233);
	CHECK_EQ(st.releases, rel + 3);

	/* ABGR: R och B byter plats; offset och stride med utfyllnad. */
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff332211, .format = DRM_FORMAT_ABGR8888,
					       .immed = true });
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y0 + 10), 0x112233);
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff778899, .stride = W * 4 + 64,
					       .offset = 4096, .immed = true });
	pump(c, NULL);
	CHECK_EQ(screen_px(0, y0), 0x778899);
	CHECK_EQ(screen_px(W - 1, kbd_rect.y - 1), 0x778899);
	/* En stor fd med bilden en bit in (offset utanför sidgräns): bara bilden mappas, inte fd:n. */
	long vm = status_kb("VmSize");
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff13579b, .offset = 3 * 4096 + 4,
					       .size = 512L << 20, .immed = true });
	pump(c, NULL);
	CHECK_EQ(screen_px(0, y0), 0x13579b);
	CHECK_EQ(screen_px(W - 1, kbd_rect.y - 1), 0x13579b);
	CHECK(SY.vm_kb - vm < 64 << 10); /* hela fd:n hade varit 512 MB */

	/* Läsningen sker efter START: det synken skrev syns, inte det klienten skrev. */
	SY.fill = 0xffabcdef;
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff000000, .immed = true });
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y0 + 10), 0xabcdef);
	SY.fill = 0;

	/* Flaggor vi inte kan (y_invert) via create: failed, klienten lever. */
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .flags = 1 });
	pump(c, NULL);
	CHECK_EQ(st.dmabuf_failed, 1);
	CHECK_EQ(tc_error(c), 0);

	/* Underyta med dmabuf. */
	tc_sub_create(c);
	tc_sub_position(c, 10, 10);
	tc_commit(c);
	tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = 50, .h = 40, .argb = 0xffff0000, .immed = true, .sub = true });
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y0 + 10), 0xff0000);
	CHECK_EQ(screen_px(59, y0 + 49), 0xff0000);
	CHECK_EQ(screen_px(60, y0 + 10), 0xabcdef);
	tc_sub_destroy(c);
	pump(c, NULL);
	CHECK_EQ(screen_px(10, y0 + 10), 0xabcdef);

	/* Dold klient: bufferten hålls osläppt och läses inte förrän klienten visas. */
	struct wl_client *wa = last_client;
	struct tc_state sb;
	struct tc *b = open_window(&sb, 0, 0xff00ff00);
	CHECK(b != NULL);
	if (b) {
		pump(c, b);
		CHECK_EQ(APP_PX(), 0x00ff00);
		rel = st.releases;
		int starts = SY.starts;
		tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff123456, .immed = true });
		pump(c, b);
		CHECK_EQ(APP_PX(), 0x00ff00);
		CHECK_EQ(st.releases, rel);
		CHECK_EQ(SY.starts, starts);
		pk_wl_show(S.wl, wa);
		pump(c, b);
		CHECK_EQ(APP_PX(), 0x123456);
		CHECK_EQ(st.releases, rel + 1);
		CHECK_EQ(SY.starts, starts + 1);
		close_window(b);
	}
	CHECK_EQ(tc_error(c), 0);
	close_window(c);

	/* Version 3: formaten som modifier-händelser, ingen feedback. */
	c = open_window(&st, TC_DMABUF_V3, 0xff0000ff);
	CHECK(c != NULL);
	if (c) {
		CHECK_EQ(st.dmabuf_version, 3);
		CHECK_EQ(st.dmabuf_modifiers, 4);
		tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = W, .h = H, .argb = 0xff010203, .immed = true });
		pump(c, NULL);
		CHECK_EQ(screen_px(10, y0 + 10), 0x010203);
		CHECK_EQ(tc_error(c), 0);
		close_window(c);
	}
}

/* En ny klient med fönster ritar d och ska få protokollfelet code på buffer_params. */
static void expect_dmabuf_error(int line, int flags, struct tc_dmabuf d, uint32_t code)
{
	struct tc_state st;
	struct tc *c = open_window(&st, flags, 0xff0000ff);
	checks++;
	if (!c) {
		failed++;
		return;
	}
	tc_dmabuf_draw(c, &d);
	pump(c, NULL);
	const char *iface;
	uint32_t got = tc_protocol_error(c, &iface);
	/* Efter create_immed har klienten (som Mesa) redan förstört sin params: felet kommer på ett
	 * förstört objekt och gränssnittet syns inte. */
	bool iface_ok = iface ? !strcmp(iface, "zwp_linux_buffer_params_v1") : d.immed;
	if (!iface_ok || got != code || !tc_error(c)) {
		failed++;
		fprintf(stderr, "%s:%d: FEL: dmabuf-fel %s %u, väntade %u\n", __FILE__, line, iface ? iface : "inget",
			got, code);
	}
	close_window(c);
}

#define EXPECT_DMABUF_ERROR(flags, code, ...) \
	expect_dmabuf_error(__LINE__, flags, (struct tc_dmabuf){ .w = 64, .h = 32, __VA_ARGS__ }, code)

static void test_dmabuf_errors(void)
{
	/* Fel stride, fel format, fel modifier (v4 vid add, v3 vid create), för liten fd. */
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS, .stride = 63 * 4, .immed = true);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS, .stride = 64 * 4 + 2);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT, .format = DRM_FORMAT_RGB565);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT, .format = DRM_FORMAT_NV12,
			    .immed = true);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT, .modifier = I915_FORMAT_MOD_X_TILED);
	EXPECT_DMABUF_ERROR(TC_DMABUF_V3, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
			    .modifier = I915_FORMAT_MOD_X_TILED);
	EXPECT_DMABUF_ERROR(TC_DMABUF_V3, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
			    .modifier = DRM_FORMAT_MOD_INVALID, .immed = true);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS, .size = 64 * 4 * 31, .immed = true);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS, .offset = 4096, .size = 64 * 4 * 32);
	/* Storlek och plan. */
	expect_dmabuf_error(__LINE__, 0, (struct tc_dmabuf){ .w = 0, .h = 32, .size = 4096 },
			    ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS);
	expect_dmabuf_error(__LINE__, 0, (struct tc_dmabuf){ .w = 64, .h = -1, .size = 4096, .immed = true },
			    ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX, .plane = 4);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET, .extra_plane = 1);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE, .extra_plane = 2);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE, .plane = 1);
	/* Import som inte går (y_invert) via create_immed: invalid_wl_buffer. */
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER, .flags = 1, .immed = true);
	/* Med den riktiga kontrollen avvisas en memfd (som klienten kunde krympa efter kontrollen):
	 * failed via create, invalid_wl_buffer via create_immed. */
	pk_dmabuf_set_check(S.dma, NULL);
	EXPECT_DMABUF_ERROR(0, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER, .immed = true);
	struct tc_state sm;
	struct tc *m = open_window(&sm, 0, 0xff0000ff);
	CHECK(m != NULL);
	if (m) {
		tc_dmabuf_draw(m, &(struct tc_dmabuf){ .w = 64, .h = 32 });
		pump(m, NULL);
		CHECK_EQ(sm.dmabuf_failed, 1);
		CHECK_EQ(sm.dmabuf_created, 0);
		CHECK_EQ(tc_error(m), 0);
		close_window(m);
	}
	pk_dmabuf_set_check(S.dma, accept_memfd);
	/* Servern lever och tar nya klienter efter alla fel. */
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (c) {
		CHECK_EQ(APP_PX(), 0x0000ff);
		close_window(c);
	}
}

/* Kopieringstiden per 800x893-bild (på värden: vanligt minne, inte WC som på plattan) och
 * mätraden som --verbose ger. */
static void test_dmabuf_copy_time(void)
{
	struct tc_state st;
	struct tc *c = open_window(&st, 0, 0xff0000ff);
	CHECK(c != NULL);
	if (!c)
		return;
	char *log = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&log, &len);
	pk_dmabuf_set_log(S.dma, f);
	for (int i = 0; i < PK_DMABUF_STATS; i++) {
		tc_dmabuf_draw(c, &(struct tc_dmabuf){ .w = 800, .h = 893, .argb = 0xff000000 | i, .immed = true });
		pump(c, NULL);
	}
	pk_dmabuf_set_log(S.dma, NULL);
	fclose(f);
	CHECK(log && strstr(log, "dmabuf: kopia snitt"));
	CHECK(log && strstr(log, "snitt 714400 px"));
	if (log)
		printf("värden, 800x893: %s", log);
	free(log);
	CHECK_EQ(tc_error(c), 0);
	close_window(c);
}

/* Utan XDG_RUNTIME_DIR och utan begärd socket: ingen socket, inget fel; med begärd socket: fel. */
static void test_listen_default(void)
{
	char *saved = getenv("XDG_RUNTIME_DIR") ? strdup(getenv("XDG_RUNTIME_DIR")) : NULL;
	unsetenv("XDG_RUNTIME_DIR");
	struct pk_display *d = pk_display_open_headless(SCREEN_W, SCREEN_H);
	struct pk_comp comp;
	pk_comp_init(&comp, SCREEN_W, SCREEN_H);
	pk_surface_alloc(&comp, PK_SURF_APP, 0, 0, 100, 100);
	struct pk_wl *wl = pk_wl_create(&comp, d, 107, 172);
	CHECK(wl != NULL);
	if (wl) {
		CHECK_EQ(pk_wl_listen_default(wl, NULL), 1);
		CHECK(!strcmp(pk_wl_socket(wl), ""));
		CHECK_EQ(pk_wl_listen_default(wl, "pekskal-utan-runtime"), -1);
		/* Klienter kommer ändå in som via app-rutan. */
		int sv[2];
		CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
		CHECK(pk_wl_add_client_fd(wl, sv[0]) != NULL);
		close(sv[1]);
		pk_wl_destroy(wl);
	}
	pk_comp_finish(&comp);
	pk_display_close(d);
	if (saved)
		setenv("XDG_RUNTIME_DIR", saved, 1);
	free(saved);
}

/* WAYLAND_DISPLAY-vägen: en riktig socket i XDG_RUNTIME_DIR, om miljön tillåter det. */
static void test_socket(void)
{
	if (pk_wl_listen(S.wl, "pekskal-test")) {
		printf("socket: gick inte att skapa i %s, hoppade över (sandlåda?)\n", rundir);
		return;
	}
	CHECK(!strcmp(pk_wl_socket(S.wl), "pekskal-test"));
	struct tc_state st;
	struct tc *c = tc_connect("pekskal-test", &st);
	CHECK(c != NULL);
	if (!c)
		return;
	pump(c, NULL);
	CHECK(st.globals);
	CHECK_EQ(tc_error(c), 0);
	tc_disconnect(c);
	pump(NULL, NULL);
}

/* Hela vägen som i main: hem, tangentbord, app-yta mellan dem, loggning. */
static void tap_at(int x, int y)
{
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, x, y, pk_now_us() };
	pk_app_touch(&S.app, &ev);
	ev.type = PK_TOUCH_UP;
	pk_app_touch(&S.app, &ev);
}

static void tap_key(const char *utf8)
{
	int k = pk_kbd_find(&S.ui.kbd, utf8);
	CHECK(k >= 0);
	if (k < 0)
		return;
	struct pk_rect z = S.ui.kbd.zones.z[k].px;
	tap_at(z.x + z.w / 2, z.y + z.h / 2);
}

/* Mitten av zonen r i raden över appen, på skärmen. */
static void tap_bar(struct pk_rect r)
{
	const struct pk_surface *s = &S.comp.surf[PK_SURF_BAR];
	tap_at(s->rect.x + r.x + r.w / 2, s->rect.y + r.y + r.h / 2);
}

/* Hem: för en app Windows-knappen och '< Hem' i raden, annars textraden (laddaren). */
static void tap_home(void)
{
	if (S.app.cur >= 0) {
		CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
		tap_bar(S.app.bar.home);
		return;
	}
	tap_at(10, S.ui.home.line.y + 5);
}

/* ×: för en app Windows-knappen och × i raden, annars textraden (laddaren). */
static void tap_close(void)
{
	if (S.app.cur >= 0) {
		CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
		tap_bar(S.app.bar.close);
		return;
	}
	struct pk_rect x = S.ui.home.close;
	tap_at(x.x + x.w / 2, x.y + x.h / 2);
}

static void test_integration(void)
{
	memset(&S, 0, sizeof(S));
	struct pk_metrics m = { SCREEN_W, SCREEN_H, 107, 172 };
	char *logbuf = NULL;
	size_t loglen = 0;
	FILE *lf = open_memstream(&logbuf, &loglen);
	pk_timelog_init(&S.log, lf);
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, srv_flip, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	CHECK_EQ(pk_ui_init(&S.ui, &S.comp, &m, FONT), 0);
	S.ui.log = &S.log;
	S.wl = pk_wl_create(&S.comp, S.disp, m.w_mm, m.h_mm);
	CHECK(S.wl != NULL);
	if (!S.wl)
		return;
	CHECK_EQ(pk_app_init(&S.app, &S.ui, S.wl, &S.log), 0);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, srv_prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), srv_wl, NULL);
	struct pk_rect area = pk_ui_app_area(&S.ui);
	CHECK(pk_rect_contains(S.comp.surf[PK_SURF_APP].rect, area) &&
	      pk_rect_contains(area, S.comp.surf[PK_SURF_APP].rect));
	/* Stående app: från skärmens överkant (över textraden) till tangentbordet. */
	CHECK_EQ(area.y, 0);
	CHECK_EQ(area.y + area.h, S.ui.kbd.rect.y);

	/* Utan klient: hemmet visas utan tangentbord, dashboarden till skärmens kant; en tangent (som
	 * från kontrollsocketen) skriver i hemmets textrad. */
	CHECK(!S.comp.surf[PK_SURF_KBD].visible);
	CHECK_EQ(S.ui.home.view.y + S.ui.home.view.h, SCREEN_H);
	pk_kbd_send(&S.ui.kbd, "å");
	pump(NULL, NULL);
	CHECK(!strcmp(S.ui.home.text, "å"));

	/* Klienten får app-ytans storlek och visas när den mappar. */
	struct tc_state st;
	struct tc *c = connect_client(&st);
	CHECK(c != NULL);
	if (!c)
		return;
	pump(c, NULL);
	tc_make_toplevel(c);
	pump(c, NULL);
	CHECK_EQ(st.cfg_w, area.w);
	CHECK_EQ(st.cfg_h, area.h);
	CHECK(st.mode_w == area.w && st.mode_h == area.h); /* wl_output: appytan, ned från överkanten */
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK(S.app.cur >= 0);
	CHECK(S.ui.home.app_shown);
	CHECK_EQ(screen_px(10, area.y + 10), 0x336699);
	CHECK(S.comp.surf[PK_SURF_KBD].visible); /* tangentbordet syns under appen */

	/* Med appen synlig: 'å' går till klienten som KEY_LEFTBRACE, inte till hemmet. */
	fflush(lf);
	size_t log0 = loglen;
	tap_key("å");
	pump(c, NULL);
	CHECK_EQ(st.nkey, 2);
	CHECK_EQ(st.key[0].key, KEY_LEFTBRACE);
	CHECK_EQ(st.key[0].pressed, 1);
	CHECK_EQ(st.key[1].pressed, 0);
	CHECK(!strcmp(S.ui.home.text, "å"));
	/* Trycket väntar på klientens bild; tangentens egen ritning räknas inte. */
	fflush(lf);
	CHECK_EQ(loglen, log0);
	tc_draw(c, area.w, area.h, 0xff00ff00, 0, 0, 10, 10);
	pump(c, NULL);
	fflush(lf);
	CHECK(loglen > log0 && strstr(logbuf + log0, "(klient: commit="));

	/* Tryck i appen: koordinater i appens yta, loggat input → commit → flip. */
	log0 = loglen;
	tap_at(100, area.y + 50);
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 4);
	CHECK_EQ(st.touch[0].type, TC_DOWN);
	CHECK_EQ(st.touch[0].x, 100);
	CHECK_EQ(st.touch[0].y, 50);
	fflush(lf);
	CHECK_EQ(loglen, log0);
	tc_draw(c, area.w, area.h, 0xff0000ff, 0, 0, 10, 10);
	pump(c, NULL);
	fflush(lf);
	CHECK(loglen > log0 && strstr(logbuf + log0, "touch x=100") && strstr(logbuf + log0, "(klient: commit="));

	/* Textraden ligger under appen: ett tryck där '< Hem' står går till appen. */
	struct pk_rect line = S.ui.home.line;
	tap_at(line.x + 10, line.y + line.h / 2);
	pump(c, NULL);
	CHECK(S.app.cur >= 0);
	CHECK_EQ(st.ntouch, 8);
	CHECK_EQ(st.touch[4].y, line.y + line.h / 2);
	CHECK(!S.comp.surf[PK_SURF_BAR].visible);

	/* Windows-knappen: raden överst (rak, hela bredden, minst 8 mm hög) i 4 s; ett tryck på den
	 * går inte till appen. Tiden går ut: raden göms, appen står kvar. */
	const struct pk_surface *bar = &S.comp.surf[PK_SURF_BAR];
	uint64_t tm = pk_now_us();
	CHECK_EQ(pk_app_meta(&S.app, tm), PK_APP_META_BAR);
	CHECK(bar->visible && S.comp.rot == 0);
	CHECK(bar->rect.x == 0 && bar->rect.y == 0 && bar->rect.w == SCREEN_W);
	CHECK(bar->rect.h >= pk_mm_to_px_y(&m, 8));
	CHECK(!strcmp(S.app.bar.app_name, "test"));
	pump(c, NULL);
	CHECK_EQ(screen_px(SCREEN_W / 2, 2), 0xf4f4f0); /* radens bakgrund över appen */
	tap_bar(S.app.bar.name);
	pump(c, NULL);
	CHECK_EQ(st.ntouch, 8);
	CHECK(S.app.cur >= 0);
	CHECK_EQ(pk_app_deadline(&S.app), tm + PK_BAR_SHOW_US);
	pk_app_tick(&S.app, tm + PK_BAR_SHOW_US);
	CHECK(!bar->visible && S.app.cur >= 0);
	pump(c, NULL);
	CHECK_EQ(screen_px(SCREEN_W / 2, 2), 0x336699);

	/* Windows-knappen två gånger: raden, sedan Hem; då skriver tangenterna i hemmet. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_HOME);
	CHECK(!bar->visible);
	pump(c, NULL);
	CHECK(S.app.cur < 0);
	CHECK(!S.comp.surf[PK_SURF_APP].visible);
	CHECK(!pk_wl_mapped(S.wl)); /* ingen visad */
	CHECK(pk_wl_client_mapped(S.wl, last_client));
	CHECK(!st.activated);
	CHECK_EQ(st.leaves, 1);
	CHECK_EQ(st.ntouch, 8);
	CHECK(!S.comp.surf[PK_SURF_KBD].visible);
	pk_kbd_send(&S.ui.kbd, "ä");
	pump(c, NULL);
	CHECK(!strcmp(S.ui.home.text, "åä"));
	CHECK_EQ(st.nkey, 2);

	/* App-rutan visar den igen. */
	struct pk_rect t = S.ui.home.tile[0].r;
	int cfg = st.configures;
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
	pump(c, NULL);
	CHECK(S.app.cur >= 0);
	CHECK(S.ui.home.app_shown);
	CHECK(!strcmp(S.ui.home.app_name, "test")); /* klientens titel */
	CHECK(st.activated && st.configures > cfg);
	CHECK_EQ(st.enters, 2);
	/* Bilden sparades inte medan den var dold: klienten ritar efter configure, och hela
	 * bufferten kopieras fast bara ett hörn är skadat. */
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, 2, 2);
	pump(c, NULL);
	CHECK_EQ(screen_px(10, area.y + 20), 0x336699);

	/* Repaint-fönster: ett tryck på en tangent (skalet ritar markeringen) och klientens commit
	 * 5 ms senare hamnar i EN flip. Falsk klocka: vblank vid t0, period 16,667 ms, R = 6 ms. */
	pump(c, NULL); /* inget kvar att måla */
	CHECK(!pk_comp_has_damage(&S.comp));
	S.use_rp = true;
	pk_repaint_init(&S.rp, 6, NULL);
	const uint64_t t0 = 50000000;
	S.now = t0;
	pk_repaint_flip(&S.rp, t0);
	int k = pk_kbd_find(&S.ui.kbd, "e");
	struct pk_rect kz = S.ui.kbd.zones.z[k].px;
	int kx = kz.x + kz.w / 5, ky = kz.y + kz.h - kz.h / 5; /* på tangenten, utanför glappet och texten */
	uint32_t key_up = screen_px(kx, ky);
	int flips = S.flips, nkey = st.nkey;
	S.now = t0 + 1000;
	struct pk_touch_event down = { PK_TOUCH_DOWN, 0, kz.x + kz.w / 2, kz.y + kz.h / 2, S.now };
	pk_app_touch(&S.app, &down);
	pump(c, NULL);
	CHECK(pk_comp_has_damage(&S.comp)); /* markeringen väntar på fönstret */
	CHECK_EQ(S.flips, flips);
	CHECK_EQ(st.nkey, nkey + 2); /* klienten fick tangenten direkt */
	S.now = t0 + 6000;
	int frames = st.frames_done;
	tc_draw(c, area.w, area.h, 0xff123456, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK_EQ(S.flips, flips);
	CHECK_EQ(st.frames_done, frames);
	S.now = t0 + PK_REPAINT_PERIOD_US - 6000; /* fönstret öppnar */
	pump(c, NULL);
	CHECK_EQ(S.flips, flips + 1);
	CHECK(!pk_comp_has_damage(&S.comp));
	CHECK_EQ(screen_px(10, area.y + 10), 0x123456); /* klientens bild */
	CHECK(screen_px(kx, ky) != key_up);              /* tangentmarkeringen */
	CHECK_EQ(st.frames_done, frames + 1);
	/* Utan klient: skalets tryck siktar på samma vblank som om det målats direkt. */
	S.now = t0 + PK_REPAINT_PERIOD_US + 1000;
	down.type = PK_TOUCH_UP;
	pk_app_touch(&S.app, &down);
	pump(c, NULL);
	CHECK_EQ(S.flips, flips + 1);
	S.now = t0 + 2 * PK_REPAINT_PERIOD_US - 6000;
	pump(c, NULL);
	CHECK_EQ(S.flips, flips + 2);
	CHECK_EQ(screen_px(kx, ky), key_up);
	S.use_rp = false;

	/* Klienten går: appen döljs, app-rutan gör inget. */
	tc_disconnect(c);
	pump(NULL, NULL);
	CHECK(S.app.cur < 0);
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
	CHECK(S.app.cur < 0);

	pk_wl_destroy(S.wl);
	pk_ui_finish(&S.ui);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	fclose(lf);
	free(logbuf);
}

/* Kör skalets loop (som main, utan falsk klocka) tills cond eller ms gått. */
#define RUN_UNTIL(cond, ms)                                           \
	do {                                                          \
		uint64_t _end = pk_now_us() + (ms) * 1000;            \
		while (!(cond) && pk_now_us() < _end) {               \
			pk_loop_once(&S.loop, 10);                    \
			pk_app_reap(&S.app);                          \
		}                                                     \
	} while (0)

static char *slurp(const char *path)
{
	static char buf[1024];
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
	buf[n] = 0;
	if (f)
		fclose(f);
	return buf;
}

/* Finns needle i filen (de första 64 kB)? */
static bool file_has(const char *path, const char *needle)
{
	static char buf[65536];
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
	buf[n] = 0;
	if (f)
		fclose(f);
	return strstr(buf, needle) != NULL;
}

/* App-rutan startar appen när ingen klient finns: WAYLAND_SOCKET, inga ärvda fd:er, tom
 * signalmask, rätt användare; den visas när den mappar och skördas när den avslutas. */
static void test_launch(void)
{
	memset(&S, 0, sizeof(S));
	struct pk_metrics m = { SCREEN_W, SCREEN_H, 107, 172 };
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, srv_flip, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	CHECK_EQ(pk_ui_init(&S.ui, &S.comp, &m, FONT), 0);
	S.wl = pk_wl_create(&S.comp, S.disp, m.w_mm, m.h_mm);
	CHECK(S.wl != NULL);
	if (!S.wl)
		return;
	CHECK_EQ(pk_app_init(&S.app, &S.ui, S.wl, NULL), 0);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, srv_prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), srv_wl, NULL);
	/* Som main: SIGCHLD blockerad (signalfd); barnet ska ändå få en tom mask. */
	sigset_t chld, old;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, &old);

	/* Som root testas bytet till en vanlig användare (nobody); annars kör appen som vi. */
	bool root = geteuid() == 0;
	struct passwd *pw = root ? getpwnam("nobody") : NULL;
	uid_t want_uid = root ? (pw ? pw->pw_uid : 65534) : getuid();
	if (root)
		chmod(rundir, 0777);
	else
		printf("launch: inte root, byte av användare hoppas över\n");
	char out[128], cmd[512], cwd[256];
	snprintf(out, sizeof(out), "%s/launch.txt", rundir);
	/* Barnet går till HOME: absolut sökväg. */
	snprintf(cmd, sizeof(cmd), "exec %s/launch_client %s", getcwd(cwd, sizeof(cwd)) ? cwd : ".", out);
	CHECK_EQ(pk_app_set_command(&S.app, cmd, root ? "nobody" : "phablet"), 0);
	pump(NULL, NULL);

	/* Som skalet: nice -10 (kräver CAP_SYS_NICE) och ioprio best-effort 0; appen får vanliga. */
	int nice0 = getpriority(PRIO_PROCESS, 0);
	FILE *quiet = fopen("/dev/null", "w");
	pk_prio_raise(PK_PRIO_DEFAULT_NICE, quiet);
	fclose(quiet);
	CHECK_EQ(pk_prio_io(), IOPRIO_PRIO_VALUE(IOPRIO_CLASS_BE, 0));
	bool uclamp = pk_prio_uclamp_get() == PK_PRIO_UCLAMP_MIN;
	if (!uclamp)
		printf("launch: uclamp_min %d gick inte, prövas inte\n", PK_PRIO_UCLAMP_MIN);
	if (getpriority(PRIO_PROCESS, 0) != PK_PRIO_DEFAULT_NICE)
		printf("launch: nice %d gick inte (ingen CAP_SYS_NICE), bara ioprio prövas\n", PK_PRIO_DEFAULT_NICE);

	struct pk_rect t = S.ui.home.tile[0].r, area = pk_ui_app_area(&S.ui);
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
	setpriority(PRIO_PROCESS, 0, nice0);
	pk_prio_reset();
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	CHECK(S.app.e[0].launching); /* startar tills appen visar något */
	RUN_UNTIL(pk_wl_mapped(S.wl), 3000);
	CHECK(pk_wl_mapped(S.wl));
	CHECK(S.app.cur >= 0);
	CHECK(!S.app.e[0].launching);
	pump(NULL, NULL);
	CHECK_EQ(screen_px(10, area.y + 10), 0x2468ac);

	char *rep = slurp(out), want[64];
	snprintf(want, sizeof(want), "uid=%u\n", (unsigned)want_uid);
	CHECK(strstr(rep, want));
	CHECK(strstr(rep, "fds= 0 1 2 3\n")); /* bara stdio och socketen */
	CHECK(strstr(rep, "blocked=0\n"));
	CHECK(strstr(rep, "wayland_socket=3\n"));
	CHECK(!strstr(rep, "xdg_runtime_dir=\n"));
	if (nice0 <= 0) /* annars får barnet inte gå ner till 0 */
		CHECK(strstr(rep, "nice=0\n"));
	CHECK(strstr(rep, "ioprio=0\n"));
	if (uclamp) /* appen ärver inte skalets full frekvens */
		CHECK(strstr(rep, "uclamp_min=0\n"));
	if (!strstr(rep, "fds= 0 1 2 3\n"))
		fprintf(stderr, "launch_client såg: %s", rep);

	/* Ett andra tryck på rutan startar inget nytt, det visar appen. */
	tap_home(); /* Hem */
	CHECK(S.app.cur < 0);
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
	CHECK(S.app.cur >= 0);
	CHECK_EQ(S.app.e[0].pid, pid);

	/* Appen avslutas (tangent): skördas, ingen zombie, appen döljs. */
	CHECK_EQ(pk_wl_send_utf8(S.wl, "q"), 0);
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(waitpid(pid, NULL, WNOHANG) == -1 && errno == ECHILD);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	CHECK(!pk_wl_mapped(S.wl));
	CHECK(S.app.cur < 0);

	/* En app som dör direkt: startar inte längre när den skördas. */
	pk_app_set_command(&S.app, "exit 3", "phablet");
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
	CHECK(S.app.e[0].launching);
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(!S.app.e[0].launching);
	tap_at(area.x + 10, S.ui.home.line.y + 5); /* Hem (laddaren visar felet) */

	/* En app som aldrig visar något: efter launch_ms (här kort) bara en rad; den startar
	 * fortfarande och laddaren står kvar. */
	S.app.launch_ms = 100;
	pk_app_set_command(&S.app, "exec sleep 5", "phablet");
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
	pid = S.app.e[0].pid;
	CHECK(pid > 0 && S.app.e[0].launching);
	RUN_UNTIL(false, 300);
	CHECK(S.app.e[0].launching && S.app.loading == 0);
	if (pid > 0)
		kill(pid, SIGTERM);
	RUN_UNTIL(!S.app.e[0].pid, 1000);
	CHECK_EQ(S.app.e[0].pid, 0);

	pk_app_finish(&S.app);
	pk_wl_destroy(S.wl);
	pk_ui_finish(&S.ui);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	sigprocmask(SIG_SETMASK, &old, NULL);
	unlink(out);
}

/* Antal rader som är exakt word i filen. */
static int count_lines(const char *path, const char *word)
{
	FILE *f = fopen(path, "r");
	char line[128];
	int n = 0;
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		n += !strcmp(line, word);
	}
	if (f)
		fclose(f);
	return n;
}

static void tap_tile(int i)
{
	struct pk_rect t = S.ui.home.tile[i].r;
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
}

/*
 * Tre appar ur en applista, samtidigt: rutorna startar dem, byte mellan dem visar rätt bild och
 * flyttar tangentbordet (leave/enter), × stänger: en som lyder close avslutar, en som struntar i
 * close får SIGTERM, en som också struntar i SIGTERM får SIGKILL. Inga zombier efteråt.
 */
/* Hela skalet utan loggning, med SIGCHLD blockerad som i main. -1 om servern inte startade. */
static sigset_t rig_oldmask;

static int app_rig_open(void)
{
	memset(&S, 0, sizeof(S));
	struct pk_metrics m = { SCREEN_W, SCREEN_H, 107, 172 };
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, srv_flip, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	CHECK_EQ(pk_ui_init(&S.ui, &S.comp, &m, FONT), 0);
	S.wl = pk_wl_create(&S.comp, S.disp, m.w_mm, m.h_mm);
	CHECK(S.wl != NULL);
	if (!S.wl)
		return -1;
	CHECK_EQ(pk_app_init(&S.app, &S.ui, S.wl, NULL), 0);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, srv_prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), srv_wl, NULL);
	sigset_t chld;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, &rig_oldmask);
	return 0;
}

static void app_rig_close(void)
{
	pk_app_finish(&S.app);
	pk_wl_destroy(S.wl);
	pk_ui_finish(&S.ui);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	sigprocmask(SIG_SETMASK, &rig_oldmask, NULL);
}

static void test_apps(void)
{
	if (app_rig_open())
		return;

	char cwd[256], rep[3][128], conf[2048] = "";
	const char *names[3] = { "Röd", "Grön", "Blå" }, *flags[3] = { "-c ff0000", "-c 00ff00 -i", "-c 0000ff -i -t" };
	const uint32_t colors[3] = { 0xff0000, 0x00ff00, 0x0000ff };
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	for (int i = 0; i < 3; i++) {
		snprintf(rep[i], sizeof(rep[i]), "%s/app%d.txt", rundir, i);
		snprintf(conf + strlen(conf), sizeof(conf) - strlen(conf), "%s|exec %s/launch_client %s %s\n", names[i],
			 cwd, flags[i], rep[i]);
	}
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 3);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	CHECK(S.ui.home.tile[2].used && !S.ui.home.tile[3].used);
	pump(NULL, NULL);
	struct pk_rect area = pk_ui_app_area(&S.ui);
	long rss0 = rss_kb(), anon0 = status_kb("RssAnon"), shm0 = status_kb("RssShmem");

	/* Starta alla tre via sina rutor, med Hem emellan; varje app visas när den mappar. */
	pid_t pid[3];
	for (int i = 0; i < 3; i++) {
		tap_tile(i);
		pid[i] = S.app.e[i].pid;
		CHECK(pid[i] > 0);
		CHECK(S.app.e[i].launching);
		RUN_UNTIL(S.app.cur == i, 3000);
		CHECK_EQ(S.app.cur, i);
		CHECK(!S.app.e[i].launching && S.ui.home.tile[i].running);
		CHECK(!strcmp(S.ui.home.app_name, names[i]));
		pump(NULL, NULL);
		CHECK_EQ(screen_px(10, area.y + 10), colors[i]);
		tap_home(); /* Hem */
		CHECK_EQ(S.app.cur, -1);
		CHECK(!S.comp.surf[PK_SURF_APP].visible);
	}
	pump(NULL, NULL);
	/* Shmem är klienternas wl_shm-buffertar som servern läst (delat minne, mappat i båda);
	 * anon är skalets eget. */
	printf("rss: 3 samtidiga testklienter (alla dolda) +%ld kB (anon +%ld, shmem +%ld)\n", rss_kb() - rss0,
	       status_kb("RssAnon") - anon0, status_kb("RssShmem") - shm0);

	/* Byt: Grön visas igen utan ny start, med sin bild; Röd och Blå är dolda. */
	tap_tile(1);
	CHECK_EQ(S.app.cur, 1);
	CHECK_EQ(S.app.e[1].pid, pid[1]);
	RUN_UNTIL(screen_px(10, area.y + 10) == colors[1], 1000);
	CHECK_EQ(screen_px(10, area.y + 10), colors[1]);
	printf("rss: 3 samtidiga testklienter, en visad +%ld kB (anon +%ld, shmem +%ld)\n", rss_kb() - rss0,
	       status_kb("RssAnon") - anon0, status_kb("RssShmem") - shm0);
	/* Tangenten går bara till den visade. */
	CHECK_EQ(pk_wl_send_utf8(S.wl, "x"), 0);
	RUN_UNTIL(count_lines(rep[1], "key") == 1, 1000);
	CHECK_EQ(count_lines(rep[1], "key"), 1);
	CHECK_EQ(count_lines(rep[0], "key"), 0);
	CHECK_EQ(count_lines(rep[2], "key"), 0);
	/* Röd direkt från Grön via Hem: Grön får leave, Röd enter. */
	tap_home();
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	RUN_UNTIL(screen_px(10, area.y + 10) == colors[0] && count_lines(rep[0], "enter") == 2, 1000);
	CHECK_EQ(screen_px(10, area.y + 10), colors[0]);
	CHECK_EQ(count_lines(rep[0], "enter"), 2);
	CHECK_EQ(count_lines(rep[0], "leave"), 1);
	CHECK_EQ(count_lines(rep[1], "enter"), 2);
	CHECK_EQ(count_lines(rep[1], "leave"), 2);
	CHECK_EQ(count_lines(rep[2], "enter"), 1);
	CHECK_EQ(count_lines(rep[2], "leave"), 1);

	/* × på Röd (lyder close): hemmet visas, appen avslutar själv, ingen signal behövs. */
	S.app.close_ms = 5000;
	CHECK(S.ui.home.app_shown);
	tap_close();
	CHECK_EQ(S.app.cur, -1);
	CHECK(!S.ui.home.app_shown);
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK_EQ(count_lines(rep[0], "close"), 1);
	RUN_UNTIL(!S.app.e[0].client, 1000);
	CHECK(!S.ui.home.tile[0].running);
	CHECK(S.ui.home.tile[0].used); /* rutan finns kvar och startar appen igen */

	/* × på Grön och sedan ett tryck på rutan innan close_ms gått: den visas igen och dödas inte
	 * medan den syns. */
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	tap_tile(1);
	CHECK_EQ(S.app.cur, 1);
	tap_close();
	CHECK_EQ(S.app.cur, -1);
	CHECK(S.app.e[1].closing);
	tap_tile(1);
	CHECK_EQ(S.app.cur, 1);
	CHECK(!S.app.e[1].closing);
	RUN_UNTIL(!S.app.e[1].pid, 600);
	CHECK_EQ(S.app.e[1].pid, pid[1]);
	CHECK_EQ(S.app.cur, 1);

	/* × på Grön (struntar i close): SIGTERM efter close_ms. */
	uint64_t t0 = pk_now_us();
	tap_close();
	RUN_UNTIL(!S.app.e[1].pid, 2000);
	CHECK_EQ(S.app.e[1].pid, 0);
	CHECK(pk_now_us() - t0 >= 200000);
	CHECK_EQ(count_lines(rep[1], "close"), 2);

	/* × på Blå (struntar i close och SIGTERM): SIGKILL efter ytterligare term_ms. */
	tap_tile(2);
	CHECK_EQ(S.app.cur, 2);
	t0 = pk_now_us();
	tap_close();
	RUN_UNTIL(!S.app.e[2].pid, 3000);
	CHECK_EQ(S.app.e[2].pid, 0);
	CHECK(pk_now_us() - t0 >= 400000);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	CHECK(!pk_wl_has_client(S.wl));
	for (int i = 0; i < 3; i++)
		CHECK(!S.ui.home.tile[i].running);

	/* Inga zombier: alla barn är skördade. */
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);

	app_rig_close();
	for (int i = 0; i < 3; i++)
		unlink(rep[i]);
}

/* Panelens punkt (som pekskärmen ger den) genom samma vridning som main gör. */
static void tap_panel(int px, int py)
{
	int x, y;
	pk_comp_from_phys(&S.comp, px, py, &x, &y);
	tap_at(x, y);
}

/*
 * Plattan vrids (pk_app_set_device_rot): hemmet följer; en app utan krav följer i alla fyra lägen
 * (configure i appytans storlek, tangentbordet längs nederkanten, bilden vriden på panelen, pek
 * från panelen i appens koordinater); en '|landscape' stannar liggande och vänder bara inom
 * liggande, en '|stående' stannar stående. Står plattan i fel läge för appen gäller det senaste
 * läget av rätt slag.
 */
static void test_apps_rotate(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[3][128], conf[2048] = "", want[64];
	const char *names[3] = { "Följ", "Ligg", "Stå" }, *opts[3] = { "", "|landscape", "|stående" };
	const char *hex[3] = { "ff0000", "00ff00", "0000ff" };
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	for (int i = 0; i < 3; i++) {
		snprintf(rep[i], sizeof(rep[i]), "%s/rot%d.txt", rundir, i);
		unlink(rep[i]);
		snprintf(conf + strlen(conf), sizeof(conf) - strlen(conf), "%s|exec %s/launch_client -m -i -r -c %s %s%s\n",
			 names[i], cwd, hex[i], rep[i], opts[i]);
	}
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 3);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	CHECK(!S.app.e[0].landscape && !S.app.e[0].portrait && S.app.e[1].landscape && S.app.e[2].portrait);
	pump(NULL, NULL);
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP], *kbd = &S.comp.surf[PK_SURF_KBD];

	/* Hemmet följer plattan: textraden och dashboarden i skärmens bredd, inget tangentbord. */
	for (int q = 0; q < 4; q++) {
		pk_app_set_device_rot(&S.app, q);
		CHECK_EQ(S.comp.rot, q);
		CHECK_EQ(S.ui.home.m.w_px, q & 1 ? SCREEN_H : SCREEN_W);
		CHECK(S.ui.home.line.w == S.comp.w && S.ui.home.view.y + S.ui.home.view.h == S.comp.h);
		CHECK(S.ui.kbd.rect.w == S.comp.w && !kbd->visible);
		CHECK(S.comp.surf[PK_SURF_BG].visible && S.comp.surf[PK_SURF_BG].rect.w == S.comp.w);
		CHECK(S.ui.home.tile[2].r.x + S.ui.home.tile[2].r.w <= S.comp.w);
	}

	/* Följ: ny configure och bild i varje läge, pek från panelen hamnar i (20, 30). */
	pk_app_set_device_rot(&S.app, 0);
	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	const int cx[4] = { 1, SCREEN_W - 2, SCREEN_W - 2, 1 }, cy[4] = { 1, 1, SCREEN_H - 2, SCREEN_H - 2 };
	const int tx[4] = { 20, SCREEN_W - 1 - 30, SCREEN_W - 1 - 20, 30 }, ty[4] = { 30, 20, SCREEN_H - 1 - 30, SCREEN_H - 1 - 20 };
	for (int q = 0; q < 4; q++) {
		pk_app_set_device_rot(&S.app, q);
		struct pk_rect area = pk_ui_app_area(&S.ui);
		CHECK_EQ(S.comp.rot, q);
		CHECK(kbd->visible && S.ui.kbd.rect.w == S.comp.w && S.ui.kbd.rect.y + S.ui.kbd.rect.h == S.comp.h);
		CHECK(app->visible && app->rect.x == 0 && app->rect.y == 0 && app->rect.w == S.comp.w && app->rect.h == S.ui.kbd.rect.y);
		snprintf(want, sizeof(want), "configure %d %d", area.w, area.h);
		RUN_UNTIL(count_lines(rep[0], want) > 0, 1000);
		CHECK(count_lines(rep[0], want) > 0);
		RUN_UNTIL(screen_px(cx[q], cy[q]) == 0xffffff && rot_px(area.w - 2, area.h - 2) == 0xff0000, 1000);
		CHECK_EQ(screen_px(cx[q], cy[q]), 0xffffff); /* appens övre vänstra hörn i panelens hörn */
		CHECK_EQ(rot_px(1, 1), 0xffffff);
		CHECK_EQ(rot_px(area.w - 2, area.h - 2), 0xff0000);
		CHECK(rot_px(area.w / 2, area.h + 5) != 0xff0000); /* tangentbordet under */
		int n = count_lines(rep[0], "touch 20 30");
		tap_panel(tx[q], ty[q]);
		RUN_UNTIL(count_lines(rep[0], "touch 20 30") == n + 1, 1000);
		CHECK_EQ(count_lines(rep[0], "touch 20 30"), n + 1);
	}
	CHECK_EQ(S.app.last_land, 3);
	pk_app_set_device_rot(&S.app, 0);
	tap_home();
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.comp.rot, 0);

	/* Ligg medan plattan står: det senaste liggande läget (3), hela skärmen, inget tangentbord.
	 * Plattan liggande åt andra hållet: vänder; upp och ned: står kvar. */
	tap_tile(1);
	CHECK_EQ(S.comp.rot, 3); /* redan laddaren */
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(S.comp.rot == 3 && !kbd->visible && app->rect.w == SCREEN_H && app->rect.h == SCREEN_W);
	RUN_UNTIL(count_lines(rep[1], "configure 1280 800") > 0, 1000);
	RUN_UNTIL(screen_px(1, SCREEN_H - 2) == 0xffffff, 1000);
	CHECK_EQ(screen_px(1, SCREEN_H - 2), 0xffffff);
	pk_app_set_device_rot(&S.app, 1);
	CHECK_EQ(S.comp.rot, 1);
	RUN_UNTIL(screen_px(SCREEN_W - 2, 1) == 0xffffff, 1000);
	CHECK_EQ(screen_px(SCREEN_W - 2, 1), 0xffffff);
	int n = count_lines(rep[1], "touch 20 30");
	tap_panel(SCREEN_W - 1 - 30, 20);
	RUN_UNTIL(count_lines(rep[1], "touch 20 30") == n + 1, 1000);
	CHECK_EQ(count_lines(rep[1], "touch 20 30"), n + 1);
	pk_app_set_device_rot(&S.app, 2);
	CHECK_EQ(S.comp.rot, 1);
	CHECK_EQ(count_lines(rep[1], "configure 800 1280"), 0); /* aldrig stående */
	CHECK_EQ(count_lines(rep[1], "configure 800 880"), 0);
	tap_home(); /* raden och '< Hem', på den liggande skärmen */
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.comp.rot, 2); /* hemmet: plattans läge */

	/* Stå medan plattan ligger: det senaste stående läget (2). */
	pk_app_set_device_rot(&S.app, 3);
	CHECK_EQ(S.comp.rot, 3);
	tap_tile(2);
	CHECK_EQ(S.comp.rot, 2);
	RUN_UNTIL(S.app.cur == 2, 3000);
	CHECK_EQ(S.app.cur, 2);
	CHECK(S.comp.rot == 2 && kbd->visible && app->rect.w == SCREEN_W);
	RUN_UNTIL(screen_px(SCREEN_W - 2, SCREEN_H - 2) == 0xffffff, 1000);
	CHECK_EQ(screen_px(SCREEN_W - 2, SCREEN_H - 2), 0xffffff);
	pk_app_set_device_rot(&S.app, 0);
	CHECK_EQ(S.comp.rot, 0);
	pk_app_set_device_rot(&S.app, 1);
	CHECK_EQ(S.comp.rot, 0);
	snprintf(want, sizeof(want), "configure %d %d", SCREEN_H, S.ui.kbd.rect.y);
	CHECK_EQ(count_lines(rep[2], want), 0); /* aldrig liggande */

	/* Den dolda Följ behåller sin storlek tills den visas: då den liggande skärmens. */
	tap_home();
	CHECK_EQ(S.comp.rot, 1);
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	RUN_UNTIL(screen_px(SCREEN_W - 2, 1) == 0xffffff, 1000);
	CHECK_EQ(screen_px(SCREEN_W - 2, 1), 0xffffff);

	for (int i = 0; i < 3; i++)
		pk_app_close(&S.app, i);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid && !S.app.e[2].pid, 3000);
	CHECK(!S.app.e[0].pid && !S.app.e[1].pid && !S.app.e[2].pid);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	for (int i = 0; i < 3; i++)
		unlink(rep[i]);
}

/*
 * En app med '|landscape' i listan: liggande över hela skärmen (configure 1280x800), utan textrad
 * och tangentbord. Windows-knappen visar raden i 4 s (falsk klocka via pk_app_tick); Esc och Meny
 * i raden blir Esc och Ctrl+F5 i appen, pek på raden går inte till appen, ett andra tryck medan
 * raden syns = Hem. En stående app: Windows-knappen = Hem direkt; på hemmet: inget. Själva
 * tangenten når aldrig appen.
 */
static void test_apps_landscape(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[128], rep2[128], conf[1024];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/app-land.txt", rundir);
	snprintf(rep2, sizeof(rep2), "%s/app-stand.txt", rundir);
	snprintf(conf, sizeof(conf), "Spel|exec %s/launch_client -i -c 00ff00 %s|landscape\nStå|exec %s/launch_client -i -c 0000ff %s\n",
		 cwd, rep, cwd, rep2);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	CHECK(S.app.e[0].landscape && !S.app.e[1].landscape);
	pump(NULL, NULL);
	struct pk_rect area = pk_ui_app_area(&S.ui), kbd = S.ui.kbd.rect;
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP], *bar = &S.comp.surf[PK_SURF_BAR];

	/* På hemmet gör Windows-knappen inget. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_NONE);
	CHECK_EQ(S.app.cur, -1);
	CHECK(!bar->visible);

	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	RUN_UNTIL(screen_px(10, SCREEN_H - 1) == 0x00ff00 && screen_px(10, 1) == 0x00ff00, 1000);
	/* Plattan står: skärmen vriden till läge 1 (bilden medurs), hela den liggande skärmen. */
	CHECK(S.comp.rot == 1 && app->visible);
	CHECK(app->rect.x == 0 && app->rect.y == 0 && app->rect.w == SCREEN_H && app->rect.h == SCREEN_W);
	CHECK_EQ(app->fb.w, SCREEN_H);
	CHECK_EQ(app->fb.h, SCREEN_W);
	RUN_UNTIL(count_lines(rep, "configure 1280 800") > 0, 1000);
	CHECK(count_lines(rep, "configure 1280 800") > 0);
	CHECK(!S.comp.surf[PK_SURF_KBD].visible);
	CHECK(!bar->visible);
	/* Där textraden och tangentbordet låg syns appen, och tryck där går till appen. */
	CHECK_EQ(screen_px(10, SCREEN_H - 1), 0x00ff00);
	CHECK_EQ(screen_px(10, area.y + 5), 0x00ff00);
	CHECK_EQ(screen_px(SCREEN_W - 10, area.y + 5), 0x00ff00);
	char text0[sizeof(S.ui.home.text)];
	memcpy(text0, S.ui.home.text, sizeof(text0));
	int k = pk_kbd_find(&S.ui.kbd, "a");
	CHECK(k >= 0);
	if (k >= 0) {
		struct pk_rect z = S.ui.kbd.zones.z[k].px;
		CHECK(pk_rect_contains(S.ui.kbd.rect, z));
		tap_at(z.x + z.w / 2, z.y + z.h / 2);
	}
	CHECK(!memcmp(text0, S.ui.home.text, sizeof(text0)));
	(void)kbd;
	char want[64];
	snprintf(want, sizeof(want), "touch %d %d", 10, S.ui.home.line.y + 5);
	tap_at(10, S.ui.home.line.y + 5); /* där '< Hem' står på hemmet: appens */
	RUN_UNTIL(count_lines(rep, want) == 1, 1000);
	CHECK_EQ(count_lines(rep, want), 1);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(count_lines(rep, "key"), 0);

	/* Windows-knappen: raden syns överst (panelens högra långsida), appen visas fortfarande. */
	uint64_t t0 = pk_now_us();
	CHECK_EQ(pk_app_meta(&S.app, t0), PK_APP_META_BAR);
	CHECK(bar->visible && bar->rect.w == SCREEN_H && bar->rect.y == 0);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(pk_app_deadline(&S.app), t0 + PK_BAR_SHOW_US);
	pump(NULL, NULL);
	CHECK_EQ(screen_px(SCREEN_W - 2, SCREEN_H / 2), 0xf4f4f0);
	CHECK_EQ(screen_px(SCREEN_W - bar->rect.h - 2, SCREEN_H / 2), 0x00ff00);
	/* Tiden går ut: gömd, appen syns där raden låg. */
	pk_app_tick(&S.app, t0 + PK_BAR_SHOW_US - 1);
	CHECK(bar->visible);
	pk_app_tick(&S.app, t0 + PK_BAR_SHOW_US);
	CHECK(!bar->visible);
	CHECK_EQ(pk_app_deadline(&S.app), 0);
	CHECK_EQ(S.app.cur, 0);
	RUN_UNTIL(screen_px(SCREEN_W - 2, SCREEN_H / 2) == 0x00ff00, 1000);
	CHECK_EQ(screen_px(SCREEN_W - 2, SCREEN_H / 2), 0x00ff00);

	/* Raden igen: Esc och Meny blir tangenter i appen, raden står kvar; pek på raden (namnet)
	 * går inte till appen. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.esc);
	RUN_UNTIL(count_lines(rep, "keycode 1 mods 0") == 1, 1000);
	CHECK_EQ(count_lines(rep, "keycode 1 mods 0"), 1); /* KEY_ESC */
	tap_bar(S.app.bar.menu);
	snprintf(want, sizeof(want), "keycode %d mods %u", KEY_F5, PK_MOD_CTRL);
	RUN_UNTIL(count_lines(rep, want) == 1, 1000);
	CHECK_EQ(count_lines(rep, want), 1);
	snprintf(want, sizeof(want), "keycode %d mods 0", KEY_LEFTCTRL); /* Ctrl som riktig tangent */
	CHECK_EQ(count_lines(rep, want), 1);
	CHECK(bar->visible);
	CHECK_EQ(S.app.cur, 0);
	int before = count_lines(rep, "key");
	FILE *f = fopen(rep, "r");
	long size0 = 0;
	if (f) {
		fseek(f, 0, SEEK_END);
		size0 = ftell(f);
		fclose(f);
	}
	tap_bar(S.app.bar.name);
	pump(NULL, NULL);
	pump(NULL, NULL);
	f = fopen(rep, "r");
	long size1 = -1;
	if (f) {
		fseek(f, 0, SEEK_END);
		size1 = ftell(f);
		fclose(f);
	}
	CHECK_EQ(size1, size0); /* inget nytt i appen */
	CHECK_EQ(count_lines(rep, "key"), before);
	CHECK(bar->visible);

	/* Andra trycket medan raden syns: Hem. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_HOME);
	CHECK_EQ(S.app.cur, -1);
	CHECK(!bar->visible);
	CHECK(!S.comp.surf[PK_SURF_KBD].visible);
	CHECK(S.comp.rot == 0 && !app->visible); /* hemmet följer plattan: stående */
	CHECK(S.ui.home.m.w_px == SCREEN_W && S.ui.kbd.rect.w == SCREEN_W);
	pump(NULL, NULL);
	CHECK(screen_px(10, SCREEN_H - 1) != 0x00ff00);

	/* Rutan visar den liggande igen, utan rad; '< Hem' i raden går också Hem. */
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	CHECK(S.comp.rot == 1 && !S.comp.surf[PK_SURF_KBD].visible && !bar->visible);
	RUN_UNTIL(screen_px(10, SCREEN_H - 1) == 0x00ff00, 1000);
	CHECK_EQ(screen_px(10, SCREEN_H - 1), 0x00ff00);
	tap_home();
	CHECK_EQ(S.app.cur, -1);
	CHECK(!bar->visible);

	/* En stående app: Windows-knappen visar raden rak överst, andra trycket = Hem. */
	tap_tile(1);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(S.comp.rot == 0 && pk_rect_contains(app->rect, area) && pk_rect_contains(area, app->rect));
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	CHECK(bar->visible && bar->rect.y == 0 && bar->rect.w == SCREEN_W);
	CHECK_EQ(S.app.cur, 1);
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_HOME);
	CHECK_EQ(S.app.cur, -1);
	CHECK(!bar->visible);
	CHECK_EQ(count_lines(rep2, "key"), 0);

	/* × i raden stänger den liggande. */
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	CHECK(bar->visible && S.comp.rot == 1 && bar->rect.w == SCREEN_H); /* liggande igen */
	tap_bar(S.app.bar.close);
	CHECK_EQ(S.app.cur, -1);
	CHECK(!bar->visible);
	RUN_UNTIL(count_lines(rep, "close") == 1, 1000);
	CHECK_EQ(count_lines(rep, "close"), 1);
	/* Själva Windows-tangenten kom aldrig till appen: bara Esc och Ctrl+F5 (Ctrl och F5). */
	CHECK_EQ(count_lines(rep, "key"), 3);
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid, 2000);
	CHECK(!S.app.e[0].pid && !S.app.e[1].pid);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	unlink(rep);
	unlink(rep2);
}

/* '|skala=2' i applistan: den liggande appen får 640 x 400 och fyller ändå skärmen, pek kommer
 * halverat; flaggan bort ur listan: hela appytan igen. */
static void test_apps_scale(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[128], conf[512];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/app-skala.txt", rundir);
	snprintf(conf, sizeof(conf), "Retro|exec %s/launch_client -i -c 00ff00 %s|landscape|skala=2\n", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	CHECK_EQ(S.app.e[0].scale, 2);
	pump(NULL, NULL);
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0 && count_lines(rep, "configure 640 400") > 0 && screen_px(10, SCREEN_H - 1) == 0x00ff00 &&
			  screen_px(SCREEN_W - 1, 1) == 0x00ff00,
		  3000);
	CHECK(S.comp.rot == 1 && app->rect.w == SCREEN_H && app->rect.h == SCREEN_W);
	CHECK(count_lines(rep, "configure 640 400") > 0);
	CHECK_EQ(count_lines(rep, "configure 1280 800"), 0);
	CHECK_EQ(screen_px(10, SCREEN_H - 1), 0x00ff00); /* hela skärmen */
	CHECK_EQ(screen_px(SCREEN_W - 1, 1), 0x00ff00);
	/* Skärmens (101, 61) i den liggande appytan är appens (50, 30). */
	tap_at(101, 61);
	RUN_UNTIL(count_lines(rep, "touch 50 30") == 1, 1000);
	CHECK_EQ(count_lines(rep, "touch 50 30"), 1);
	/* Flaggan tas bort medan appen kör: hela appytan. */
	snprintf(conf, sizeof(conf), "Retro|exec %s/launch_client -i -c 00ff00 %s|landscape\n", cwd, rep);
	l.n = 0;
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	pk_app_update_apps(&S.app, &l);
	CHECK_EQ(S.app.cur, 0);
	RUN_UNTIL(count_lines(rep, "configure 1280 800") > 0, 1000);
	CHECK(count_lines(rep, "configure 1280 800") > 0);
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	pk_app_close(&S.app, 0);
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	unlink(rep);
}

/*
 * Tgb i raden över en liggande app: tangentbordet läggs över appytans nederkant, utan ny yta eller
 * configure. Tangenterna går till appen som tangenter, pek på tangentbordet når inte appen, pek
 * ovanför gör det. Tgb igen gömmer det; Hem och att visa appen igen likaså. I en stående app döljer
 * Tgb det (test_apps_portrait_kbd).
 */
static void test_apps_landscape_kbd(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[128], rep2[128], conf[1024], want[64];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/app-land-kbd.txt", rundir);
	snprintf(rep2, sizeof(rep2), "%s/app-stand-kbd.txt", rundir);
	snprintf(conf, sizeof(conf), "Spel|exec %s/launch_client -i -c 00ff00 %s|landscape\nStå|exec %s/launch_client -i -c 0000ff %s\n",
		 cwd, rep, cwd, rep2);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	pump(NULL, NULL);
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP], *kbd = &S.comp.surf[PK_SURF_KBD];

	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0 && count_lines(rep, "configure 1280 800") > 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	CHECK(S.comp.rot == 1 && !kbd->visible);
	struct pk_rect r0 = app->rect;
	pump(NULL, NULL);
	int conf0 = count_lines(rep, "configure 1280 800");

	/* Tgb: tangentbordet längst ned på den liggande skärmen, appytan som förut. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd);
	CHECK(kbd->visible && S.app.bar.hide_at);
	CHECK(kbd->rect.w == SCREEN_H && kbd->rect.y + kbd->rect.h == SCREEN_W);
	CHECK(app->visible && app->rect.x == r0.x && app->rect.y == r0.y && app->rect.w == r0.w && app->rect.h == r0.h);
	pump(NULL, NULL);
	pump(NULL, NULL);
	CHECK_EQ(count_lines(rep, "configure 1280 800"), conf0);

	/* 'a' blir en tangent i appen, och inget pek. */
	int k = pk_kbd_find(&S.ui.kbd, "a");
	char ktouch[64] = "";
	CHECK(k >= 0);
	if (k >= 0) {
		struct pk_rect z = S.ui.kbd.zones.z[k].px;
		CHECK(pk_rect_contains(kbd->rect, z));
		tap_at(z.x + z.w / 2, z.y + z.h / 2);
		snprintf(ktouch, sizeof(ktouch), "touch %d %d", z.x + z.w / 2, z.y + z.h / 2);
	}
	snprintf(want, sizeof(want), "keycode %d mods 0", KEY_A);
	RUN_UNTIL(count_lines(rep, want) == 1, 1000);
	CHECK_EQ(count_lines(rep, want), 1);
	/* Ovanför tangentbordet: appens. */
	int y = kbd->rect.y - 10;
	snprintf(want, sizeof(want), "touch %d %d", 10, y);
	tap_at(10, y);
	RUN_UNTIL(count_lines(rep, want) == 1, 1000);
	CHECK_EQ(count_lines(rep, want), 1);
	CHECK_EQ(count_lines(rep, ktouch), 0); /* trycket på 'a' kom aldrig till appen */
	CHECK_EQ(count_lines(rep, "configure 1280 800"), conf0);

	/* Tgb igen: borta. */
	CHECK(pk_bar_visible(&S.app.bar));
	tap_bar(S.app.bar.kbd);
	CHECK(!kbd->visible);

	/* På igen, sedan Hem: borta, och borta när appen visas igen. */
	tap_bar(S.app.bar.kbd);
	CHECK(kbd->visible);
	tap_bar(S.app.bar.home);
	CHECK_EQ(S.app.cur, -1);
	CHECK(!kbd->visible);
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	CHECK(S.comp.rot == 1 && !kbd->visible);

	/* Appbyte: på, sedan den stående appen; tillbaka till den liggande utan tangentbord. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd);
	CHECK(kbd->visible);
	pk_app_show(&S.app, -1);
	tap_tile(1);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(S.comp.rot == 0 && kbd->visible); /* under den stående appen */
	/* Tgb i den stående döljer det; den liggande är fortfarande utan. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd);
	CHECK(!kbd->visible && S.app.cur == 1);
	pk_app_show(&S.app, 0);
	CHECK(S.comp.rot == 1 && !kbd->visible);
	CHECK(app->rect.w == r0.w && app->rect.h == r0.h);

	S.app.close_ms = 200;
	S.app.term_ms = 200;
	pk_app_close(&S.app, 0);
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid, 2000);
	CHECK(!S.app.e[0].pid && !S.app.e[1].pid);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	unlink(rep);
	unlink(rep2);
}

/*
 * Tgb i en stående app: tangentbordet döljs och appytan går till skärmens nederkant (ny yta och
 * configure), pek där går till appen; Tgb igen ger samma yta som förut. Läget hör till appen: kvar
 * efter appbyte och Hem, och i en vriden skärm. En app med '|utantgb' startar dold, en ny start
 * börjar om från listans läge.
 */
static void test_apps_portrait_kbd(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[128], rep2[128], conf[1024], want[64], full[32], part[32];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/app-webb-kbd.txt", rundir);
	snprintf(rep2, sizeof(rep2), "%s/app-karta-kbd.txt", rundir);
	snprintf(conf, sizeof(conf), "Webb|exec %s/launch_client -i -c 00ff00 %s\nKarta|exec %s/launch_client -i -c 0000ff %s|utantgb\n",
		 cwd, rep, cwd, rep2);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	pump(NULL, NULL);
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP], *kbd = &S.comp.surf[PK_SURF_KBD];
	snprintf(full, sizeof(full), "configure %d %d", SCREEN_W, SCREEN_H);
	snprintf(part, sizeof(part), "configure %d %d", SCREEN_W, S.ui.kbd.rect.y);

	/* Webb: som förut, tangentbordet under. */
	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0 && count_lines(rep, part) > 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	CHECK(kbd->visible && app->rect.y == 0 && app->rect.h == S.ui.kbd.rect.y);
	CHECK_EQ(count_lines(rep, full), 0);

	/* Tgb: dolt, appytan hela höjden, configure i den storleken. Pek längst ned är appens. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd);
	CHECK(!kbd->visible && S.app.bar.hide_at);
	CHECK(app->visible && app->rect.x == 0 && app->rect.y == 0 && app->rect.w == SCREEN_W && app->rect.h == SCREEN_H);
	RUN_UNTIL(count_lines(rep, full) == 1, 1000);
	CHECK_EQ(count_lines(rep, full), 1);
	tap_at(10, SCREEN_H - 10);
	snprintf(want, sizeof(want), "touch %d %d", 10, SCREEN_H - 10);
	RUN_UNTIL(count_lines(rep, want) == 1, 1000);
	CHECK_EQ(count_lines(rep, want), 1);

	/* Hem och tillbaka: fortfarande dolt, ingen ny configure. */
	tap_bar(S.app.bar.home);
	CHECK(S.app.cur == -1 && !kbd->visible);
	tap_tile(0);
	CHECK(S.app.cur == 0 && !kbd->visible && app->rect.h == SCREEN_H);

	/* Karta (|utantgb) startar dold; byte till Webb och tillbaka behåller båda lägena. */
	pk_app_show(&S.app, -1);
	tap_tile(1);
	RUN_UNTIL(S.app.cur == 1 && count_lines(rep2, full) > 0, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(!kbd->visible && app->rect.h == SCREEN_H);
	CHECK_EQ(count_lines(rep2, part), 0);
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd); /* Karta: visat */
	CHECK(kbd->visible && app->rect.h == S.ui.kbd.rect.y);
	RUN_UNTIL(count_lines(rep2, part) == 1, 1000);
	CHECK_EQ(count_lines(rep2, part), 1);
	pk_app_show(&S.app, 0);
	CHECK(!kbd->visible && app->rect.h == SCREEN_H);
	pk_app_show(&S.app, 1);
	CHECK(kbd->visible && app->rect.h == S.ui.kbd.rect.y);

	/* Tgb igen i Webb: samma yta som förut. */
	pk_app_show(&S.app, 0);
	int part0 = count_lines(rep, part);
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd);
	CHECK(kbd->visible && app->rect.y == 0 && app->rect.h == S.ui.kbd.rect.y);
	RUN_UNTIL(count_lines(rep, part) > part0, 1000);
	CHECK(count_lines(rep, part) > part0);

	/* Vriden skärm: Webb dold får hela den liggande skärmen, utan tangentbord. */
	tap_bar(S.app.bar.kbd);
	CHECK(!kbd->visible);
	pk_app_set_device_rot(&S.app, 1);
	CHECK(S.comp.rot == 1 && !kbd->visible && app->rect.w == SCREEN_H && app->rect.h == SCREEN_W);
	snprintf(want, sizeof(want), "configure %d %d", SCREEN_H, SCREEN_W);
	RUN_UNTIL(count_lines(rep, want) == 1, 1000);
	CHECK_EQ(count_lines(rep, want), 1);
	pk_app_set_device_rot(&S.app, 0);
	CHECK(S.comp.rot == 0 && !kbd->visible && app->rect.h == SCREEN_H);

	/* Karta stängd och startad igen: dold, som listan säger. */
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].pid && !S.app.e[1].client, 2000);
	CHECK(!S.app.e[1].pid && !S.app.e[1].client);
	pk_app_show(&S.app, -1);
	tap_tile(1);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK(S.app.cur == 1 && !kbd->visible && app->rect.h == SCREEN_H);

	pk_app_close(&S.app, 0);
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid, 2000);
	CHECK(!S.app.e[0].pid && !S.app.e[1].pid);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	unlink(rep);
	unlink(rep2);
}

/* En app med '|ljud' får pkspelare att släppa ljudet när den startas: 'release' på audio_sock (här en
 * falsk pkspelare). En app utan '|ljud' skickar inget, och utan pkspelare startar appen ändå. */
static int fake_spelare(const char *path)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(sa.sun_path))
		return -1;
	memcpy(sa.sun_path, path, strlen(path));
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd >= 0 && (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) || listen(fd, 4))) {
		close(fd);
		fd = -1;
	}
	return fd;
}

/* Det som kommit till den falska pkspelaren: "" = ingen anslutning, "-" = anslutning utan rad. */
static void fake_spelare_got(int lfd, char *buf, size_t n)
{
	buf[0] = 0;
	int c = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
	if (c < 0)
		return;
	char line[64];
	ssize_t r = recv(c, line, sizeof(line), MSG_DONTWAIT);
	snprintf(buf, n, "%.*s", r > 0 ? (int)r : 1, r > 0 ? line : "-");
	close(c);
}

static void test_apps_audio(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[2][128], conf[1024], sock[128], got[64];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep[0], sizeof(rep[0]), "%s/app-tyst.txt", rundir);
	snprintf(rep[1], sizeof(rep[1]), "%s/app-ljud.txt", rundir);
	snprintf(sock, sizeof(sock), "%s/pkspelare", rundir);
	snprintf(conf, sizeof(conf), "Tyst|exec %s/launch_client -c ff0000 %s\nFilm|exec %s/launch_client -c 00ff00 %s|ljud\n",
		 cwd, rep[0], cwd, rep[1]);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	CHECK(!S.app.e[0].audio && S.app.e[1].audio);
	S.app.audio_sock = sock;
	int lfd = fake_spelare(sock);
	if (lfd < 0)
		printf("apps_audio: unix-socket gick inte att skapa i %s (sandlåda?): bara att appen startar ändå\n", rundir);
	pump(NULL, NULL);

	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	if (lfd >= 0) {
		fake_spelare_got(lfd, got, sizeof(got));
		CHECK(!strcmp(got, "")); /* ingen '|ljud': pkspelare får inget */
	}
	tap_home(); /* Hem */
	tap_tile(1);
	if (lfd >= 0) {
		fake_spelare_got(lfd, got, sizeof(got));
		CHECK(!strcmp(got, "release")); /* direkt vid starten, innan appen visat något */
	}
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	/* Visas igen när den redan kör: ingen ny release. */
	tap_home();
	tap_tile(1);
	CHECK_EQ(S.app.cur, 1);
	if (lfd >= 0) {
		fake_spelare_got(lfd, got, sizeof(got));
		CHECK(!strcmp(got, ""));
		close(lfd);
		unlink(sock);
	}

	/* Ingen pkspelare: en rad på stderr, appen startar ändå. */
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].pid && !S.app.e[1].client, 2000);
	tap_tile(1);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);

	for (int i = 0; i < 2; i++)
		pk_app_close(&S.app, i);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid, 2000);
	CHECK(!S.app.e[0].pid && !S.app.e[1].pid);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	for (int i = 0; i < 2; i++)
		unlink(rep[i]);
}

/* Rutan eller 'pkctl show': samma väg som ett tryck på rutan, också medan en app visas. */
static void show_app(int i)
{
	S.ui.home.on_app(S.ui.home.app_data, i);
}

/*
 * Den visade appen gör om sitt fönster (ScummVM: ny toplevel efter den gamla): den står kvar i
 * remap_ms, och tryck under tiden går inte till hemmet under. Mappar den inte igen: Hem efter
 * remap_ms. Går klienten: Hem direkt.
 */
static void test_app_remap(void)
{
	if (app_rig_open())
		return;
	CHECK_EQ(pk_app_set_command(&S.app, NULL, NULL), 0);
	S.app.remap_ms = 300;
	struct pk_rect area = pk_ui_app_area(&S.ui);
	struct tc_state st;
	struct tc *c = connect_client(&st);
	pump(c, NULL);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, area.w, area.h, 0xff00ff00, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, 0);

	/* Nytt fönster direkt efter det gamla: appen visas hela tiden, också efter remap_ms. */
	tc_destroy_window(c);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, 0);
	CHECK(S.comp.surf[PK_SURF_APP].visible && S.ui.home.app_shown);
	tap_tile(0); /* under appytan: hemmets ruta får det inte */
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(S.app.e[0].closing, 0);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, area.w, area.h, 0xff0000ff, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK(pk_wl_mapped(S.wl));
	uint64_t t0 = pk_now_us();
	RUN_UNTIL(S.app.cur != 0, 2 * S.app.remap_ms);
	CHECK(pk_now_us() - t0 >= 2000ull * S.app.remap_ms);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(screen_px(area.x + 20, area.y + 20), 0x0000ff);

	/* Inget nytt fönster: Hem efter remap_ms, inte förr. */
	tc_destroy_window(c);
	t0 = pk_now_us();
	pump(c, NULL);
	CHECK_EQ(S.app.cur, 0);
	RUN_UNTIL(S.app.cur != 0, 3 * S.app.remap_ms);
	CHECK_EQ(S.app.cur, -1);
	CHECK(pk_now_us() - t0 >= 1000ull * S.app.remap_ms);
	CHECK(!S.ui.home.app_shown);

	/* Fönstret kommer senare (ScummVM på plattan, mer än remap_ms): appen visas igen av sig själv. */
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, area.w, area.h, 0xffff0000, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, 0);
	CHECK(S.ui.home.app_shown);
	CHECK_EQ(screen_px(area.x + 20, area.y + 20), 0xff0000);

	/* Igen, men Hem väljs under tiden: då visas den inte av sig själv. Ett tryck på rutan
	 * (pkctl show) medan klienten lever utan fönster stänger den inte: laddaren tills den mappar. */
	tc_destroy_window(c);
	pump(c, NULL);
	RUN_UNTIL(S.app.cur != 0, 3 * S.app.remap_ms);
	CHECK_EQ(S.app.cur, -1);
	S.ui.home.on_app(S.ui.home.app_data, PK_HOME_HOME);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, area.w, area.h, 0xff00ff00, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, -1);
	CHECK(pk_wl_client_mapped(S.wl, S.app.e[0].client));
	show_app(0);
	CHECK_EQ(S.app.cur, 0);
	tc_destroy_window(c);
	pump(c, NULL);
	RUN_UNTIL(S.app.cur != 0, 3 * S.app.remap_ms);
	S.ui.home.on_app(S.ui.home.app_data, PK_HOME_HOME);
	CHECK_EQ(S.app.pending, -1);
	show_app(0);
	CHECK_EQ(S.app.e[0].closing, 0);
	CHECK_EQ(S.app.loading, 0);
	CHECK(S.app.e[0].client != NULL);
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, area.w, area.h, 0xff0000ff, 0, 0, area.w, area.h);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(S.app.loading, -1);
	CHECK_EQ(screen_px(area.x + 20, area.y + 20), 0x0000ff);

	/* Laddaren för en som gör om sitt fönster, och klienten går: Hem, ingen laddare kvar. */
	tc_destroy_window(c);
	pump(c, NULL);
	RUN_UNTIL(S.app.cur != 0, 3 * S.app.remap_ms);
	show_app(0);
	CHECK_EQ(S.app.loading, 0);
	tc_disconnect(c);
	pump(NULL, NULL);
	CHECK_EQ(S.app.loading, -1);
	CHECK_EQ(S.app.cur, -1);
	CHECK(!S.ui.home.app_shown);
	c = connect_client(&st);
	pump(c, NULL);

	/* Klienten går medan den visas: Hem direkt. */
	tc_make_toplevel(c);
	pump(c, NULL);
	tc_draw(c, area.w, area.h, 0xff00ff00, 0, 0, area.w, area.h);
	pump(c, NULL);
	show_app(0);
	CHECK_EQ(S.app.cur, 0);
	tc_disconnect(c);
	pump(NULL, NULL);
	CHECK_EQ(S.app.cur, -1);
	app_rig_close();
}

/*
 * App i visas, helt: cur, textraden, läget (liggande: vriden appyta över hela skärmen, inget
 * tangentbord), bilden (det vita hörnet uppe till vänster i appens bild) och pek (vridet tillbaka
 * till appens koordinater).
 */
static void check_shown(int i, const char *name, bool land, uint32_t color, const char *rep)
{
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	CHECK_EQ(S.comp.rot, land ? 1 : 0);
	struct pk_rect area = land ? (struct pk_rect){ 0, 0, S.comp.w, S.comp.h } : pk_ui_app_area(&S.ui);
	CHECK_EQ(S.app.cur, i);
	CHECK(S.ui.home.app_shown && !strcmp(S.ui.home.app_name, name));
	CHECK(app->visible);
	CHECK_EQ(S.comp.surf[PK_SURF_KBD].visible, !land);
	CHECK(pk_rect_contains(app->rect, area) && pk_rect_contains(area, app->rect));
	/* Hörnet uppe till vänster i appens bild; på panelen uppe till höger när skärmen ligger. */
	RUN_UNTIL(rot_px(area.x + 1, area.y + 1) == 0xffffff && rot_px(area.x + 20, area.y + 20) == color, 1000);
	CHECK_EQ(rot_px(area.x + 1, area.y + 1), 0xffffff);
	CHECK_EQ(rot_px(area.x + area.w - 2, area.y + 1), color);
	CHECK_EQ(rot_px(area.x + 20, area.y + 20), color);
	CHECK_EQ(screen_px(land ? SCREEN_W - 2 : 1, 1), 0xffffff);
	if (land)
		CHECK_EQ(screen_px(10, SCREEN_H - 1), color);
	else
		CHECK(screen_px(10, SCREEN_H - 1) != color);
	char want[64];
	snprintf(want, sizeof(want), "touch %d %d", 20, 30);
	int n = count_lines(rep, want);
	tap_at(area.x + 20, area.y + 30);
	RUN_UNTIL(count_lines(rep, want) == n + 1, 1000);
	CHECK_EQ(count_lines(rep, want), n + 1);
}

/* Hemmet visas: ingen app, inget tangentbord, stående appyta (dold). */
/* Laddaren för app i visas i dess läge, i stället för appen som visades; tangentbordet syns inte. */
static void check_loading(int i, const char *name, bool land)
{
	const struct pk_surface *ld = &S.comp.surf[PK_SURF_LOAD];
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.loading, i);
	CHECK(S.app.e[i].launching);
	CHECK(S.ui.home.app_shown && !strcmp(S.ui.home.app_name, name));
	CHECK(ld->visible && S.comp.rot == (land ? 1 : 0));
	CHECK(!S.comp.surf[PK_SURF_APP].visible && !S.comp.surf[PK_SURF_KBD].visible);
	if (land)
		CHECK(ld->rect.x == 0 && ld->rect.y == 0 && ld->rect.w == SCREEN_H && ld->rect.h == SCREEN_W);
	else
		CHECK(ld->rect.y == S.ui.home.line.y + S.ui.home.line.h && ld->rect.y + ld->rect.h == SCREEN_H);
}

static void check_home(void)
{
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP];
	CHECK_EQ(S.app.cur, -1);
	CHECK(!S.ui.home.app_shown);
	CHECK(!app->visible && S.comp.rot == 0);
	CHECK(!S.comp.surf[PK_SURF_KBD].visible);
}

/*
 * Byte mellan stående och liggande appar åt alla håll, både till en app som kör och till en som
 * startas medan en annan visas (pkctl show): den nyas laddare tar platsen direkt, i den nyas läge,
 * tills den mappar, och sedan gäller den nya helt. En start som någon valt bort (en annan app) tar
 * inte platsen.
 */
static void test_apps_switch(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[3][128], conf[2048] = "";
	const char *names[3] = { "Stå", "Ligg", "Ligg2" }, *opts[3] = { "", "|landscape", "|landscape" };
	const char *hex[3] = { "ff0000", "00ff00", "0000ff" };
	const uint32_t colors[3] = { 0xff0000, 0x00ff00, 0x0000ff };
	const bool land[3] = { false, true, true };
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	for (int i = 0; i < 3; i++) {
		snprintf(rep[i], sizeof(rep[i]), "%s/switch%d.txt", rundir, i);
		snprintf(conf + strlen(conf), sizeof(conf) - strlen(conf), "%s|exec %s/launch_client -m -i -c %s %s%s\n",
			 names[i], cwd, hex[i], rep[i], opts[i]);
	}
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 3);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	pump(NULL, NULL);
	S.app.close_ms = 200;
	S.app.term_ms = 200;
#define SHOWN(i) check_shown(i, names[i], land[i], colors[i], rep[i])
#define AWAIT(i)                                     \
	do {                                         \
		RUN_UNTIL(S.app.cur == (i), 3000);   \
		SHOWN(i);                            \
	} while (0)

	/* Hem → stående (startas). */
	tap_tile(0);
	AWAIT(0);
	/* Stående → liggande som startas: Liggs laddare, liggande, tills Ligg mappar. */
	show_app(1);
	check_loading(1, names[1], true);
	AWAIT(1);
	CHECK(!S.comp.surf[PK_SURF_LOAD].visible && S.app.loading < 0);
	/* Liggande → liggande som startas. */
	show_app(2);
	check_loading(2, names[2], true);
	AWAIT(2);
	/* Mellan appar som kör: liggande → stående → liggande → liggande. */
	show_app(0);
	SHOWN(0);
	show_app(1);
	SHOWN(1);
	show_app(2);
	SHOWN(2);
	show_app(1);
	SHOWN(1);
	/* Hem → liggande och Hem → stående via rutorna. */
	tap_home();
	check_home();
	tap_tile(2);
	SHOWN(2);
	tap_home();
	check_home();
	tap_tile(0);
	SHOWN(0);

	/* Liggande → stående som startas (Toca visad, pkctl show Musik). */
	pk_app_close(&S.app, 0);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[0].client, 2000);
	CHECK(!S.app.e[0].pid && !S.app.e[0].client);
	check_home();
	show_app(1);
	SHOWN(1);
	show_app(0);
	check_loading(0, names[0], false);
	AWAIT(0);
	CHECK(!S.comp.surf[PK_SURF_LOAD].visible);

	/* Startad men bortvald: Ligg2 startas från Stå, Ligg väljs innan Ligg2 mappar (laddaren
	 * göms); Ligg står kvar när Ligg2 mappar. */
	pk_app_close(&S.app, 2);
	RUN_UNTIL(!S.app.e[2].pid && !S.app.e[2].client, 2000);
	CHECK(!S.app.e[2].pid && !S.app.e[2].client);
	show_app(0);
	show_app(2);
	CHECK(S.app.e[2].launching);
	show_app(1);
	CHECK(!S.comp.surf[PK_SURF_LOAD].visible && S.app.loading < 0);
	RUN_UNTIL(S.app.e[2].client && pk_wl_client_mapped(S.wl, S.app.e[2].client), 3000);
	CHECK(S.app.e[2].client && pk_wl_client_mapped(S.wl, S.app.e[2].client));
	pump(NULL, NULL);
	SHOWN(1);
	show_app(2);
	SHOWN(2);
#undef AWAIT
#undef SHOWN

	pid_t pid[3];
	for (int i = 0; i < 3; i++) {
		pid[i] = S.app.e[i].pid;
		pk_app_close(&S.app, i);
	}
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid && !S.app.e[2].pid, 3000);
	for (int i = 0; i < 3; i++) {
		CHECK_EQ(S.app.e[i].pid, 0);
		if (pid[i] > 0) /* faller testet får inget leva kvar */
			kill(-pid[i], SIGKILL);
	}
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	for (int i = 0; i < 3; i++)
		unlink(rep[i]);
}

/* Okända klienter får bara rutor som finns; när alla är tagna kopplas nästa bort med ett fel. */
static void test_unknown_full(void)
{
	if (app_rig_open())
		return;
	struct pk_applist l = { .n = 0 };
	for (int i = 0; i < S.ui.home.ntiles - 1; i++) {
		char line[32];
		snprintf(line, sizeof(line), "App%d|true", i);
		pk_applist_parse(&l, line, "test", stderr);
	}
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	int last = S.ui.home.ntiles - 1;
	struct tc_state s1, s2;
	struct tc *c1 = connect_client(&s1);
	pump(c1, NULL);
	CHECK(S.app.e[last].used && S.app.e[last].unknown);
	CHECK(S.ui.home.tile[last].used);
	CHECK_EQ(tc_error(c1), 0);
	struct tc *c2 = connect_client(&s2);
	pump(c1, c2);
	CHECK(tc_error(c2) != 0);
	CHECK_EQ(tc_error(c1), 0);
	for (int i = last + 1; i < PK_APP_MAX; i++)
		CHECK(!S.app.e[i].used);
	tc_disconnect(c2);
	tc_disconnect(c1);
	pump(NULL, NULL);
	CHECK(!S.app.e[last].used);
	app_rig_close();
}

/* En klient från socketen heter som sin titel, utan titel som appen i listan som dess app_id pekar
 * ut (namn eller program), annars som sitt app_id; rutan och raden följer med, och en ny lista gör
 * inte klienten till appen med samma namn. */
static void test_unknown_title(void)
{
	if (app_rig_open())
		return;
	struct pk_applist l = { .n = 0 };
	pk_applist_parse(&l, "Musik|env A=1 exec /usr/bin/pkmusik --radio", "test", stderr);
	pk_applist_parse(&l, "Kalkyl|true", "test", stderr);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	struct tc_state st;
	struct tc *c = connect_client(&st);
	pump(c, NULL);
	const int i = 2;
	CHECK(S.app.e[i].used && S.app.e[i].foreign);
	CHECK_STR(S.app.e[i].name, PK_APP_UNKNOWN_NAME);
	tc_make_toplevel(c); /* titeln "test" */
	pump(c, NULL);
	CHECK_STR(S.app.e[i].name, "test");
	CHECK_STR(S.ui.home.tile[i].name, "test");
	CHECK(S.ui.home.tile[i].running);

	/* Utan titel: app_id mot listans program, sedan dess namn (skiftläge spelar ingen roll), sedan
	 * app_id som det är. */
	tc_set_title(c, "");
	tc_set_app_id(c, "pkmusik");
	pump(c, NULL);
	CHECK_STR(S.ui.home.tile[i].name, "Musik");
	tc_set_app_id(c, "kalkyl");
	pump(c, NULL);
	CHECK_STR(S.ui.home.tile[i].name, "Kalkyl");
	tc_set_app_id(c, "org.ex.Spel");
	pump(c, NULL);
	CHECK_STR(S.ui.home.tile[i].name, "org.ex.Spel");
	tc_set_app_id(c, "");
	pump(c, NULL);
	CHECK_STR(S.ui.home.tile[i].name, PK_APP_UNKNOWN_NAME);

	/* En lång titel kapas mellan två tecken. */
	char lng[128] = "";
	for (int k = 0; k < 40; k++)
		strcat(lng, "å");
	tc_set_title(c, lng);
	pump(c, NULL);
	size_t n = strlen(S.app.e[i].name);
	CHECK(n > 0 && n < PK_APP_NAME_MAX && n % 2 == 0);
	CHECK(!strncmp(S.app.e[i].name, lng, n));

	/* Visad: raden överst följer titeln. */
	struct pk_rect area = pk_ui_app_area(&S.ui);
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, area.w, area.h);
	pump(c, NULL);
	pk_app_show(&S.app, i);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, i);
	tc_set_title(c, "Kalkyl");
	pump(c, NULL);
	CHECK_STR(S.ui.home.app_name, "Kalkyl");
	CHECK_STR(S.ui.home.tile[i].name, "Kalkyl");

	/* Listan läses om: klienten står kvar som sig själv, listans Kalkyl har sin egen ruta. */
	pk_app_update_apps(&S.app, &l);
	CHECK(S.app.e[i].foreign && S.app.e[i].unknown);
	CHECK(!S.app.e[1].unknown);
	CHECK_STR(S.app.e[1].name, "Kalkyl");

	tc_disconnect(c);
	pump(NULL, NULL);
	CHECK(!S.app.e[i].used);
	app_rig_close();
}

/*
 * zwp_text_input_v3: en app som skapar ett textfält får tangentbordet dolt; enable visar det (123
 * för siffror), disable döljer det, och Tgb gäller bara till nästa enable eller disable. Textfältet
 * får enter och leave med fokus, och en dold app styr inte tangentbordet. Liggande läggs
 * tangentbordet över appytan, utan ny storlek.
 */
static void test_apps_text_input(void)
{
	if (app_rig_open())
		return;
	struct pk_applist l = { .n = 0 };
	pk_applist_parse(&l, "Kalkyl|true", "test", stderr);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	struct tc_state st;
	struct tc *c = connect_client(&st);
	pump(c, NULL);
	const int i = 1;
	CHECK(S.app.e[i].used && S.app.e[i].foreign);
	CHECK(st.text_manager);
	const struct pk_surface *app = &S.comp.surf[PK_SURF_APP], *kbd = &S.comp.surf[PK_SURF_KBD];
	struct pk_rect area = pk_ui_app_area(&S.ui);
	tc_make_toplevel(c);
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, area.w, area.h);
	pump(c, NULL);
	pk_app_show(&S.app, i);
	pump(c, NULL);
	CHECK_EQ(S.app.cur, i);
	/* Utan textfält som förut: tangentbordet under appen. */
	CHECK(kbd->visible && app->rect.h == S.ui.kbd.rect.y);

	/* Ett textfält: dolt, appytan hela höjden, och enter till fältet. */
	tc_text_input(c);
	pump(c, NULL);
	CHECK_EQ(st.text_enters, 1);
	CHECK(!kbd->visible && app->rect.h == SCREEN_H);
	CHECK_EQ(st.cfg_h, SCREEN_H);

	/* Fokus i fältet: visat, bokstäver; tappat: dolt. */
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
	pump(c, NULL);
	CHECK(kbd->visible && app->rect.h == S.ui.kbd.rect.y && S.ui.kbd.layer == 0);
	CHECK_EQ(st.cfg_h, S.ui.kbd.rect.y);
	tc_text_disable(c);
	pump(c, NULL);
	CHECK(!kbd->visible && app->rect.h == SCREEN_H);

	/* Sifferfält: 123; ett vanligt fält efteråt: bokstäver igen. */
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DIGITS);
	pump(c, NULL);
	CHECK(kbd->visible && S.ui.kbd.layer == 1);
	CHECK(pk_kbd_find(&S.ui.kbd, "1") >= 0);
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PHONE);
	pump(c, NULL);
	CHECK(kbd->visible && S.ui.kbd.layer == 1);
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_EMAIL);
	pump(c, NULL);
	CHECK(kbd->visible && S.ui.kbd.layer == 0);

	/* Tgb döljer det tills nästa enable; Tgb visar det tills nästa disable. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.kbd);
	CHECK(!kbd->visible && app->rect.h == SCREEN_H);
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
	pump(c, NULL);
	CHECK(kbd->visible && app->rect.h == S.ui.kbd.rect.y);
	tc_text_disable(c);
	pump(c, NULL);
	CHECK(!kbd->visible);
	CHECK(pk_bar_visible(&S.app.bar));
	tap_bar(S.app.bar.kbd);
	CHECK(kbd->visible);
	tc_text_disable(c);
	pump(c, NULL);
	CHECK(!kbd->visible);

	/* Hem: leave. Den dolda appens disable rör inte dess läge; visad igen: enter, och visat. */
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
	pump(c, NULL);
	CHECK(kbd->visible);
	pk_app_show(&S.app, -1);
	pump(c, NULL);
	CHECK_EQ(st.text_leaves, 1);
	CHECK(!kbd->visible);
	tc_text_disable(c);
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DIGITS);
	tc_text_disable(c);
	pump(c, NULL);
	CHECK(!S.app.e[i].kbd_hidden && S.ui.kbd.layer == 0);
	pk_app_show(&S.app, i);
	pump(c, NULL);
	CHECK_EQ(st.text_enters, 2);
	CHECK(kbd->visible && app->rect.h == S.ui.kbd.rect.y);

	/* Liggande (som '|landscape'): enable lägger tangentbordet över appytan, disable tar bort det. */
	S.app.e[i].landscape = true;
	pk_app_show(&S.app, -1);
	pk_app_show(&S.app, i);
	pump(c, NULL);
	CHECK(S.comp.rot == 1 && !kbd->visible);
	struct pk_rect r0 = app->rect;
	CHECK(r0.w == SCREEN_H && r0.h == SCREEN_W);
	tc_text_enable(c, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
	pump(c, NULL);
	CHECK(kbd->visible && kbd->rect.y + kbd->rect.h == SCREEN_W);
	CHECK(app->rect.w == r0.w && app->rect.h == r0.h);
	tc_text_disable(c);
	pump(c, NULL);
	CHECK(!kbd->visible && app->rect.h == r0.h);
	CHECK_EQ(tc_error(c), 0);

	tc_disconnect(c);
	pump(NULL, NULL);
	CHECK(!S.app.e[i].used);
	app_rig_close();
}

/* Aktivering i skalet: wake.h:s regler, som main kopplar dem. */
static int act_thawed;

static void act_thaw(void *data, int app)
{
	(void)data, (void)app;
	act_thawed++;
}

static bool app_activate(void *data, struct wl_client *c, bool trusted, bool launch)
{
	return pk_wake_activate(data, c, trusted, launch, pk_now_us());
}

static int app_of(struct wl_client *c)
{
	for (int i = 0; i < PK_APP_MAX; i++)
		if (S.app.e[i].used && S.app.e[i].client == c)
			return i;
	return -1;
}

/*
 * Inkommande samtal: en dold app som aktiverar sig visas med en betrodd token (från den visade
 * appen), eller utan med '|väck'; annars inte. Är skärmen av tänds den. En som redan visas: inget
 * händer.
 */
static void test_apps_activation(void)
{
	if (app_rig_open())
		return;
	FILE *logf = fopen("/dev/null", "w");
	struct pk_power power;
	CHECK_EQ(pk_power_init(&power, &S.ui, S.disp, S.wl, &S.app, logf), 0);
	struct pk_wake w = { .app = &S.app, .power = &power, .thaw = act_thaw };
	act_thawed = 0;
	pk_wl_set_activate_cb(S.wl, app_activate, &w);
	struct pk_rect area = pk_ui_app_area(&S.ui);

	/* Telefonen (röd) och en annan app (grön), båda med fönster; den andra visas. */
	struct tc_state sp, so;
	struct tc *ph = connect_client(&sp);
	pump(ph, NULL);
	tc_make_toplevel(ph);
	pump(ph, NULL);
	tc_draw(ph, area.w, area.h, 0xffff0000, 0, 0, area.w, area.h);
	int ip = app_of(last_client);
	struct tc *ot = connect_client(&so);
	pump(ph, ot);
	tc_make_toplevel(ot);
	pump(ph, ot);
	tc_draw(ot, area.w, area.h, 0xff00ff00, 0, 0, area.w, area.h);
	int io = app_of(last_client);
	pump(ph, ot);
	CHECK(ip >= 0 && io >= 0 && ip != io);
	if (ip < 0 || io < 0) {
		app_rig_close();
		fclose(logf);
		return;
	}
	pk_app_show(&S.app, io);
	pump(ph, ot);
	CHECK_EQ(screen_px(10, area.y + 10), 0x00ff00);

	/* Telefonens egen token (den är dold) räcker inte utan '|väck'. */
	tc_get_token(ph, false);
	pump(ph, ot);
	tc_activate(ph, sp.token);
	pump(ph, ot);
	CHECK_EQ(S.app.cur, io);
	CHECK_EQ(act_thawed, 0);

	/* Med den visade appens token visas den. */
	tc_get_token(ot, false);
	pump(ph, ot);
	tc_activate(ph, so.token);
	pump(ph, ot);
	CHECK_EQ(S.app.cur, ip);
	CHECK_EQ(act_thawed, 1);
	CHECK_EQ(screen_px(10, area.y + 10), 0xff0000);
	/* Visas redan: inget händer. */
	tc_activate(ph, "finns-inte");
	pump(ph, ot);
	CHECK_EQ(S.app.cur, ip);
	CHECK_EQ(act_thawed, 1);

	/* '|väck' och skärmen av: den tänds och telefonen visas, utan giltig token. */
	S.app.e[ip].wake = true;
	pk_app_show(&S.app, -1);
	pk_power_action(&power, PK_POWER_SHORT, pk_now_us());
	pk_power_prepare(&power, pk_now_us());
	CHECK(!pk_power_screen_on(&power));
	tc_activate(ph, "finns-inte");
	pump(ph, ot);
	CHECK(pk_power_screen_on(&power));
	CHECK_EQ(S.app.cur, ip);
	CHECK_EQ(act_thawed, 2);
	CHECK_EQ(tc_error(ph), 0);
	CHECK_EQ(tc_error(ot), 0);

	tc_disconnect(ph);
	tc_disconnect(ot);
	pump(NULL, NULL);
	app_rig_close();
	fclose(logf);
}

static int key_acts, key_launch;

static bool key_activate(void *data, struct wl_client *c, bool trusted, bool launch)
{
	key_acts++;
	key_launch += launch;
	return pk_wake_activate(data, c, trusted, launch, pk_now_us());
}

/* Raden 'namn=värde' ur rapporten, "" om den saknas. */
static const char *rep_value(const char *path, const char *name, char *out, size_t size)
{
	char *rep = slurp(path), *p = rep ? strstr(rep, name) : NULL;
	out[0] = 0;
	if (p) {
		p += strlen(name);
		snprintf(out, size, "%.*s", (int)strcspn(p, "\n"), p);
	}
	return out;
}

/*
 * Startnyckeln: en startad app har XDG_ACTIVATION_TOKEN och DESKTOP_STARTUP_ID, en ny för varje
 * start, och aktiverar sig med den (som GTK) utan att skalet säger 'utan giltig token'. Valdes
 * appen bort med Hem under starten visar aktiveringen den inte.
 */
static void test_launch_token(void)
{
	if (app_rig_open())
		return;
	struct pk_wake w = { .app = &S.app };
	pk_wl_set_activate_cb(S.wl, key_activate, &w);
	key_acts = key_launch = 0;
	char cwd[256], conf[512], rep[128], tok[2][64], id[64];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/nyckel.txt", rundir);
	snprintf(conf, sizeof(conf), "Nyckel|exec %s/launch_client -a %s", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	S.app.close_ms = 200;

	tap_tile(0);
	RUN_UNTIL(key_acts == 1 && S.app.cur == 0, 3000);
	CHECK_EQ(key_acts, 1);
	CHECK_EQ(key_launch, 1);
	CHECK_EQ(S.app.cur, 0);
	rep_value(rep, "activation_token=", tok[0], sizeof(tok[0]));
	CHECK_EQ(strlen(tok[0]), PK_WL_TOKEN_LEN);
	CHECK(!strcmp(rep_value(rep, "startup_id=", id, sizeof(id)), tok[0]));
	tap_close();
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	CHECK_EQ(S.app.e[0].pid, 0);

	/* Hem direkt efter trycket: appen startar, aktiverar sig och visas ändå inte. */
	tap_tile(0);
	pk_app_show(&S.app, -1);
	RUN_UNTIL(key_acts == 2, 3000);
	CHECK_EQ(key_acts, 2);
	CHECK_EQ(key_launch, 2);
	RUN_UNTIL(false, 100);
	CHECK_EQ(S.app.cur, -1);
	CHECK(S.app.e[0].client && pk_wl_client_mapped(S.wl, S.app.e[0].client));
	rep_value(rep, "activation_token=", tok[1], sizeof(tok[1]));
	CHECK_EQ(strlen(tok[1]), PK_WL_TOKEN_LEN);
	CHECK(strcmp(tok[0], tok[1])); /* en ny nyckel för varje start */
	pk_app_close(&S.app, 0);
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	CHECK_EQ(S.app.e[0].pid, 0);
	pk_wl_set_activate_cb(S.wl, NULL, NULL);
	app_rig_close();
	unlink(rep);
}

/*
 * Appens första process avslutas men det den startat lever (en startare): appen räknas som igång
 * tills processgruppen är tom. Ett tryck under tiden startar inget nytt, × når hela gruppen, och en
 * klient från gruppen som ansluter via socketen blir appens.
 */
static void test_app_group(void)
{
	if (app_rig_open())
		return;
	S.app.group_ms = 50;
	char cwd[256], conf[1024], rep[128];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/grupp.txt", rundir);
	/* Startaren lämnar ingen klient efter sig; den andra lämnar över socketen till sitt barn. */
	snprintf(conf, sizeof(conf), "Startare|(exec 3>&-; exec sleep 1) & exit 0\n"
		 "Barn|(sleep 0.2; exec %s/launch_client -i %s) & exit 0\n", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);

	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	RUN_UNTIL(S.app.e[0].reaped && !S.app.e[0].client, 2000);
	CHECK(S.app.e[0].reaped && !S.app.e[0].client);
	CHECK(S.app.e[0].launching);
	CHECK(S.ui.home.tile[0].running);
	CHECK_EQ(S.app.pending, 0); /* fortfarande vald: visas om en klient från gruppen mappar */
	CHECK_EQ(S.app.loading, 0);
	/* Ett nytt tryck: laddaren, ingen andra process. */
	pk_app_show(&S.app, -1);
	tap_tile(0);
	CHECK_EQ(S.app.e[0].pid, pid);
	CHECK_EQ(S.app.loading, 0);
	CHECK_EQ(pk_app_start(&S.app, 0, true), 0); /* pkctl show, wake */
	CHECK_EQ(S.app.e[0].pid, pid);
	/* Gruppen tom: starten misslyckades, och rutan startar igen. */
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(!S.app.e[0].launching && !S.app.e[0].reaped);
	CHECK(S.app.load.failed);
	pk_app_show(&S.app, -1);

	/* Barnet ansluter med socketen som sh lämnat; × (close struntas i) ger SIGTERM till gruppen. */
	S.app.close_ms = 100;
	tap_tile(1);
	pid = S.app.e[1].pid;
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(S.app.e[1].reaped);
	tap_close();
	RUN_UNTIL(!S.app.e[1].pid, 3000);
	CHECK_EQ(S.app.e[1].pid, 0);
	CHECK(!S.app.e[1].client && !S.app.e[1].closing);
	CHECK(kill(-pid, 0) == -1 && errno == ESRCH);

	/* Barnet ansluter via socketen i stället (WAYLAND_DISPLAY): appens klient, ingen okänd ruta. */
	if (pk_wl_listen(S.wl, "pekskal-grupp")) {
		printf("app_group: socketen gick inte att skapa i %s, adoptionen hoppas över (sandlåda?)\n", rundir);
	} else {
		snprintf(conf, sizeof(conf), "Sock|(exec 3>&-; sleep 0.2; exec env -u WAYLAND_SOCKET "
			 "WAYLAND_DISPLAY=%s/pekskal-grupp %s/launch_client %s) & exit 0\n", rundir, cwd, rep);
		char sock[160];
		snprintf(sock, sizeof(sock), "%s/pekskal-grupp", rundir);
		if (geteuid() == 0)
			chmod(sock, 0777); /* appen kör som nobody */
		l.n = 0; /* parse lägger till: bara Sock */
		CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
		pk_app_update_apps(&S.app, &l);
		CHECK(!strcmp(S.app.e[0].name, "Sock"));
		tap_tile(0);
		pid = S.app.e[0].pid;
		RUN_UNTIL(S.app.cur == 0, 3000);
		CHECK_EQ(S.app.cur, 0);
		CHECK(S.app.e[0].client && S.app.e[0].reaped);
		CHECK(!S.app.e[1].used);
		tap_close();
		RUN_UNTIL(!S.app.e[0].pid, 3000);
		CHECK_EQ(S.app.e[0].pid, 0);
	}
	app_rig_close();
	unlink(rep);
}

/*
 * RetroArch: appen öppnar en ny anslutning (WAYLAND_DISPLAY) för spelet medan den första klienten
 * finns kvar. Ingen okänd ruta: den nya klientens fönster visas som appen, med appens '|landscape'
 * och '|mus', och den gamla får finnas kvar tills den går. Går den visade klienten innan den nya
 * mappat visas den nya när den mappar.
 */
static void test_app_group_new_client(void)
{
	if (app_rig_open())
		return;
	S.app.group_ms = 50;
	char cwd[256], conf[2048], rep[128], rep2[128], sock[160];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/meny.txt", rundir);
	snprintf(rep2, sizeof(rep2), "%s/spel.txt", rundir);
	snprintf(sock, sizeof(sock), "%s/pekskal-spel", rundir);
	if (pk_wl_listen(S.wl, "pekskal-spel")) {
		printf("app_group_new_client: socketen gick inte att skapa i %s, hoppas över (sandlåda?)\n", rundir);
		app_rig_close();
		return;
	}
	if (geteuid() == 0)
		chmod(sock, 0777); /* appen kör som nobody */
	/* Menyn (WAYLAND_SOCKET) lever kvar (-i); spelet ansluter via socketen efter en stund. Korts
	 * meny avslutas på en tangent. Kommandona ligger i skript: på raden blir de för långa
	 * (PK_APP_CMD_MAX). */
	char sh[2][160], body[1024];
	const char *menu_opt[2] = { "-i -c ff0000", "-c ff0000" }, *game_opt[2] = { "-c 00ff00", "-c 0000ff" },
		   *wait[2] = { "0.5", "1" };
	for (int k = 0; k < 2; k++) {
		snprintf(sh[k], sizeof(sh[k]), "%s/spel%d.sh", rundir, k);
		snprintf(body, sizeof(body),
			 "%s/launch_client %s %s & exec 3>&-; sleep %s; exec env -u WAYLAND_SOCKET "
			 "WAYLAND_DISPLAY=%s %s/launch_client -i %s %s\n",
			 cwd, menu_opt[k], rep, wait[k], sock, cwd, game_opt[k], rep2);
		FILE *f = fopen(sh[k], "w");
		CHECK(f != NULL);
		if (f) {
			fputs(body, f);
			fclose(f);
		}
	}
	snprintf(conf, sizeof(conf), "Retro|exec sh %s|landscape|mus\nKort|exec sh %s\n", sh[0], sh[1]);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);

	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	if (pid <= 0) { /* kill(-0) vore hela testets grupp, make också */
		app_rig_close();
		return;
	}
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	struct wl_client *menu = S.app.e[0].client;
	CHECK(menu != NULL);
	RUN_UNTIL(screen_px(10, 10) == 0xff0000, 1000);
	CHECK_EQ(screen_px(10, 10), 0xff0000);
	/* Spelet mappar: det är appen nu och visas, liggande och med mus. Menyn är kvar. */
	RUN_UNTIL(S.app.e[0].client != menu && pk_wl_shown(S.wl) == S.app.e[0].client, 3000);
	CHECK(S.app.e[0].client != menu);
	CHECK_EQ(S.app.cur, 0);
	CHECK(pk_wl_shown(S.wl) == S.app.e[0].client);
	RUN_UNTIL(screen_px(10, 10) == 0x00ff00, 1000);
	CHECK_EQ(screen_px(10, 10), 0x00ff00);
	CHECK_EQ(S.comp.rot, 1);
	RUN_UNTIL(count_lines(rep2, "configure 1280 800") > 0, 1000);
	CHECK(count_lines(rep2, "configure 1280 800") > 0);
	CHECK(file_has(rep2, "caps 3\n"));
	CHECK(pk_wl_client_mapped(S.wl, menu));
	for (int i = 1; i < PK_APP_MAX; i++)
		CHECK(!S.app.e[i].used || !S.app.e[i].unknown);
	CHECK(!S.app.e[2].used);
	/* Hem och tillbaka: spelet. */
	tap_home();
	CHECK_EQ(S.app.cur, -1);
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	CHECK(pk_wl_shown(S.wl) == S.app.e[0].client);
	/* × stänger gruppen: menyn och spelet. */
	S.app.close_ms = 100;
	tap_close();
	/* Processen kan gå före klientens bortkoppling: vänta på båda. */
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[0].client, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(!S.app.e[0].client);
	CHECK(kill(-pid, 0) == -1 && errno == ESRCH);
	pk_app_show(&S.app, -1);

	/* Den visade klienten går innan spelet mappat (tangenten avslutar menyn): spelet visas när det
	 * mappar, ingen okänd ruta. */
	unlink(rep2);
	tap_tile(1);
	pid = S.app.e[1].pid;
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	menu = S.app.e[1].client;
	CHECK_EQ(pk_wl_send_utf8(S.wl, "x"), 0);
	RUN_UNTIL(S.app.e[1].client != menu, 2000);
	CHECK(S.app.e[1].client != menu);
	RUN_UNTIL(S.app.cur == 1 && S.app.e[1].client && pk_wl_shown(S.wl) == S.app.e[1].client, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(S.app.e[1].client && pk_wl_shown(S.wl) == S.app.e[1].client);
	RUN_UNTIL(screen_px(10, 10) == 0x0000ff, 1000);
	CHECK_EQ(screen_px(10, 10), 0x0000ff);
	CHECK(!S.app.e[2].used);
	tap_close();
	RUN_UNTIL(!S.app.e[1].pid, 3000);
	CHECK_EQ(S.app.e[1].pid, 0);
	if (pid > 0)
		kill(-pid, SIGKILL);
	app_rig_close();
	unlink(rep);
	unlink(rep2);
	unlink(sh[0]);
	unlink(sh[1]);
}

/* En klient över socketpair som inte visas av sig själv (connect_client visar den). */
static struct tc *connect_hidden(struct tc_state *st, struct wl_client **wc)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) {
		perror("socketpair");
		return NULL;
	}
	if (!(*wc = pk_wl_add_client_fd(S.wl, sv[0]))) {
		close(sv[1]);
		return NULL;
	}
	return tc_connect_fd_flags(sv[1], st, 0);
}

/*
 * Samma sak som test_app_group_new_client utan socket i filsystemet (går i sandlådan): klienterna
 * är testets egna över socketpair, och appens processgrupp sätts till testets. En andra klient från
 * gruppen blir ingen okänd ruta; när den mappar är den appen och visas, liggande och med mus, och
 * den första finns kvar utan att vara appen.
 */
static void test_app_group_takeover(void)
{
	if (app_rig_open())
		return;
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, "Retro|true|landscape|mus", "test", stderr), 1);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	struct pk_app_entry *e = &S.app.e[0];
	e->pid = getpgrp(); /* som om skalet startat den; ingen signal går dit (stängs inte) */
	struct tc_state s1, s2;
	struct wl_client *w1 = NULL, *w2 = NULL;
	struct tc *c1 = connect_hidden(&s1, &w1);
	CHECK(c1 != NULL);
	if (!c1) {
		e->pid = 0;
		app_rig_close();
		return;
	}
	pump(c1, NULL);
	CHECK(e->client == w1); /* utan klient: den första blir appens direkt */
	tc_make_toplevel(c1);
	pump(c1, NULL);
	tc_draw(c1, s1.cfg_w, s1.cfg_h, 0xffff0000, 0, 0, s1.cfg_w, s1.cfg_h);
	pump(c1, NULL);
	pk_app_show(&S.app, 0);
	pump(c1, NULL);
	CHECK_EQ(S.app.cur, 0);
	CHECK(pk_wl_shown(S.wl) == w1);

	/* Den andra ansluter: ingen ruta, inte appen än, men musläge från början. */
	struct tc *c2 = connect_hidden(&s2, &w2);
	CHECK(c2 != NULL);
	if (c2) {
		pump(c1, c2);
		CHECK(e->client == w1);
		CHECK(!S.app.e[1].used);
		CHECK(s2.seat_caps & WL_SEAT_CAPABILITY_POINTER);
		CHECK(!(s2.seat_caps & WL_SEAT_CAPABILITY_TOUCH));
		CHECK(pk_wl_shown(S.wl) == w1);
		/* Den mappar: appen, och visas liggande i stället för den första. */
		tc_make_toplevel(c2);
		pump(c1, c2);
		tc_draw(c2, s2.cfg_w, s2.cfg_h, 0xff00ff00, 0, 0, s2.cfg_w, s2.cfg_h);
		pump(c1, c2);
		pump(c1, c2);
		CHECK(e->client == w2);
		CHECK_EQ(S.app.cur, 0);
		CHECK(pk_wl_shown(S.wl) == w2);
		CHECK_EQ(S.comp.rot, 1);
		CHECK(!S.app.e[1].used);
		CHECK(pk_wl_client_mapped(S.wl, w1));
		/* Den första går: appen visas fortfarande. */
		tc_disconnect(c1);
		c1 = NULL;
		pump(NULL, c2);
		CHECK(e->client == w2);
		CHECK_EQ(S.app.cur, 0);
		CHECK(pk_wl_shown(S.wl) == w2);
		/* Hem och tillbaka: den andra. */
		pk_app_show(&S.app, -1);
		pk_app_show(&S.app, 0);
		CHECK(pk_wl_shown(S.wl) == w2);
	}

	/* Den visade går innan nästa mappat: Hem, och den nya visas när den mappar. */
	struct tc_state s3;
	struct wl_client *w3 = NULL;
	struct tc *c3 = connect_hidden(&s3, &w3);
	CHECK(c3 != NULL);
	if (c2 && c3) {
		pump(c2, c3);
		CHECK(e->client == w2 && !S.app.e[1].used);
		tc_disconnect(c2);
		c2 = NULL;
		pump(NULL, c3);
		CHECK_EQ(S.app.cur, -1);
		CHECK(!e->client);
		CHECK_EQ(S.app.pending, 0);
		tc_make_toplevel(c3);
		pump(c3, NULL);
		tc_draw(c3, s3.cfg_w, s3.cfg_h, 0xff0000ff, 0, 0, s3.cfg_w, s3.cfg_h);
		pump(c3, NULL);
		pump(c3, NULL);
		CHECK(e->client == w3);
		CHECK_EQ(S.app.cur, 0);
		CHECK(pk_wl_shown(S.wl) == w3);
	}
	e->pid = 0;
	if (c1)
		tc_disconnect(c1);
	if (c2)
		tc_disconnect(c2);
	if (c3)
		tc_disconnect(c3);
	pump(NULL, NULL);
	app_rig_close();
}

/* En app vars klient försvunnit (protokollfel) men vars process lever: rutan stänger processen
 * (SIGTERM direkt, rutan markerad som 'stänger') och kan sedan starta den igen. */
static void test_orphan_process(void)
{
	if (app_rig_open())
		return;
	char cwd[256], conf[512], rep[128];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/fel.txt", rundir);
	snprintf(conf, sizeof(conf), "Fel|exec %s/launch_client -c 808080 -e %s", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	S.app.term_ms = 200;
	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	/* Tangenten ger protokollfel: klienten borta, processen kvar, appen dold. */
	CHECK_EQ(pk_wl_send_utf8(S.wl, "x"), 0);
	RUN_UNTIL(!S.app.e[0].client, 2000);
	CHECK(!S.app.e[0].client);
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.e[0].pid, pid);
	CHECK(S.ui.home.tile[0].running);
	/* Ett tryck på rutan stänger processen; under tiden är rutan markerad och gör inget. */
	tap_tile(0);
	CHECK(S.app.e[0].closing);
	CHECK(S.ui.home.tile[0].closing);
	tap_tile(0);
	CHECK_EQ(S.app.e[0].pid, pid);
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(!S.app.e[0].closing);
	CHECK(!S.ui.home.tile[0].closing && !S.ui.home.tile[0].running);
	/* Och nu startar rutan den igen. */
	tap_tile(0);
	pid_t pid2 = S.app.e[0].pid;
	CHECK(pid2 > 0 && pid2 != pid);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	/* Städa: × stänger den (struntar inte i close: -e avslutar på close). */
	S.app.close_ms = 200;
	tap_close();
	RUN_UNTIL(!S.app.e[0].pid, 2000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	/* Faller testet får inget leva kvar (-e pausar för evigt och håller make:s rör öppet). */
	kill(-pid, SIGKILL);
	if (pid2 > 0)
		kill(-pid2, SIGKILL);
	while (waitpid(-1, NULL, 0) > 0)
		;
	app_rig_close();
	unlink(rep);
}

/*
 * Appens första process dör (NeoChat, en assertion) men en annan i gruppen har ärvt dess socket och
 * läser den aldrig (en push-tjänst som startats med appen): klienten är kvar i servern med sin sista
 * bild men svarar inte. Ett tryck på rutan visar laddaren, inte den gamla bilden; utan pong kopplas
 * klienten bort och 'namn svarar inte' står kvar; × ger SIGTERM till gruppen direkt och SIGKILL
 * efter close_ms, och ett 'visas igen' avbryter inte det. En klient som lever och svarar (det en
 * startare lämnat kvar) visas som vanligt.
 */
static void test_app_dead_client(void)
{
	if (app_rig_open())
		return;
	S.app.group_ms = 20;
	S.app.ping_ms = 200;
	S.app.close_ms = 300;
	char cwd[256], conf[1024], rep[128];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/dod.txt", rundir);
	/* sleep ärver fd 3 (WAYLAND_SOCKET) och struntar i SIGTERM; launch_client är första processen.
	 * Levande: startaren avslutas efter att barnet visat sig, barnet lever och svarar. */
	snprintf(conf, sizeof(conf),
		 "Död|(trap '' TERM; exec sleep 30) & exec %s/launch_client -i %s\n"
		 "Levande|%s/launch_client -i %s & sleep 1; exit 0\n",
		 cwd, rep, cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);

	/* Visas, Hem, och första processen dör: gruppen och klienten finns kvar, pingen väntar. */
	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	tap_home();
	CHECK_EQ(S.app.cur, -1);
	S.app.ping_ms = 60000; /* tills trycket nedan är prövat */
	kill(pid, SIGKILL);
	RUN_UNTIL(S.app.e[0].reaped, 2000);
	CHECK(S.app.e[0].reaped && S.app.e[0].client && S.app.e[0].ping_us);
	CHECK(pk_wl_client_mapped(S.wl, S.app.e[0].client));
	/* Rutan: laddaren, inte den gamla bilden. */
	tap_tile(0);
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.loading, 0);
	CHECK(!S.comp.surf[PK_SURF_APP].visible);
	CHECK(!S.app.load.failed);
	/* Inget svar: klienten kopplas bort och felet står kvar (ingen timer tar det till Hem). */
	S.app.ping_ms = 200;
	RUN_UNTIL(!S.app.e[0].client, 2000);
	CHECK(!S.app.e[0].client);
	CHECK_EQ(S.app.e[0].pid, pid);
	CHECK_EQ(S.app.loading, 0);
	CHECK(S.app.load.failed);
	CHECK(!strcmp(S.app.load.fail, "Död svarar inte"));
	RUN_UNTIL(false, 300);
	CHECK_EQ(S.app.loading, 0);
	/* Hem, och rutan igen: felet, inte en stängning. */
	tap_home();
	CHECK_EQ(S.app.loading, -1);
	tap_tile(0);
	CHECK_EQ(S.app.loading, 0);
	CHECK(S.app.load.failed && !S.app.e[0].closing);
	/* × i raden: SIGTERM nu (sleep struntar i den), SIGKILL efter close_ms; ett 'visas igen'
	 * under tiden avbryter inget. */
	uint64_t t0 = pk_now_us();
	tap_close();
	CHECK_EQ(S.app.e[0].closing, 2);
	CHECK_EQ(S.app.loading, -1);
	tap_tile(0);
	pk_app_show(&S.app, 0);
	CHECK_EQ(S.app.e[0].closing, 2);
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(pk_now_us() - t0 >= 300000);
	CHECK(kill(-pid, 0) == -1 && errno == ESRCH);
	CHECK(!S.app.e[0].closing && !S.ui.home.tile[0].running);
	pk_app_show(&S.app, -1);

	/* Samma sak medan appen visas: × innan pingen löpt ut går direkt till signalerna. */
	S.app.ping_ms = 60000;
	tap_tile(0);
	pid = S.app.e[0].pid;
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	kill(pid, SIGKILL);
	RUN_UNTIL(S.app.e[0].reaped, 2000);
	CHECK(S.app.e[0].client && S.app.e[0].ping_us);
	CHECK_EQ(S.app.cur, 0); /* hann inte märkas */
	tap_close();
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.e[0].closing, 2);
	tap_tile(0); /* ett nytt tryck: stängs ändå, visas inte */
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.e[0].closing, 2);
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(kill(-pid, 0) == -1 && errno == ESRCH);
	RUN_UNTIL(!S.app.e[0].client, 1000);
	CHECK(!S.app.e[0].client);

	/* Visas den när första processen dör kopplas den bort efter ping_ms och felet visas. */
	S.app.ping_ms = 200;
	tap_tile(0);
	pid = S.app.e[0].pid;
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	kill(pid, SIGKILL);
	RUN_UNTIL(!S.app.e[0].client, 3000);
	CHECK(!S.app.e[0].client);
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.loading, 0);
	CHECK(S.app.load.failed);
	tap_close();
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	CHECK(kill(-pid, 0) == -1 && errno == ESRCH);

	/* Levande: startaren går efter att barnet visat sig, barnet svarar på pingen och visas. */
	tap_tile(1);
	pid = S.app.e[1].pid;
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	tap_home();
	RUN_UNTIL(S.app.e[1].reaped, 3000);
	CHECK(S.app.e[1].reaped);
	RUN_UNTIL(!S.app.e[1].ping_us, 1000);
	CHECK(!S.app.e[1].ping_us && S.app.e[1].client);
	RUN_UNTIL(false, 300); /* längre än ping_ms: kopplas inte bort */
	CHECK(S.app.e[1].client);
	tap_tile(1);
	CHECK_EQ(S.app.cur, 1);
	tap_close();
	RUN_UNTIL(!S.app.e[1].pid, 3000);
	CHECK_EQ(S.app.e[1].pid, 0);

	kill(-pid, SIGKILL);
	while (waitpid(-1, NULL, 0) > 0)
		;
	app_rig_close();
	unlink(rep);
}

/*
 * × och en visning i samma tryck (inget nytt tryck sedan dess): stängningen går vidare. Ett nytt
 * tryck på rutan, eller en visning efter 'pkctl close' (inget tryck), avbryter den som förut.
 */
static void test_close_same_tap(void)
{
	if (app_rig_open())
		return;
	char cwd[256], conf[512], rep[128];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/tryck.txt", rundir);
	snprintf(conf, sizeof(conf), "Tryck|exec %s/launch_client -i %s", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	S.app.close_ms = 5000;
	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	/* × och visningen från samma tryck: står kvar på hemmet och stängs. */
	tap_close();
	CHECK_EQ(S.app.e[0].closing, 1);
	pk_app_show(&S.app, 0);
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.e[0].closing, 1);
	/* Ett nytt tryck på rutan: visas igen, stängs inte. */
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(S.app.e[0].closing, 0);
	/* Stängd utan tryck (pkctl close): en visning avbryter. */
	pk_app_close(&S.app, 0);
	CHECK_EQ(S.app.e[0].closing, 1);
	pk_app_show(&S.app, 0);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(S.app.e[0].closing, 0);
	/* Städa: SIGTERM efter close_ms. */
	S.app.close_ms = 100;
	tap_close();
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK_EQ(S.app.e[0].pid, 0);
	kill(-pid, SIGKILL);
	while (waitpid(-1, NULL, 0) > 0)
		;
	app_rig_close();
	unlink(rep);
}

/*
 * Applistan ändras medan skalet kör, i en egen katalog med bevakningen som i main: nya appar får
 * rutor, en borttagen app som kör står kvar som okänd tills den stängts, ändrade flaggor och
 * kommandon gäller (kommandot vid nästa start), och en oförändrad lista ritar inget. '+' efter
 * en app i reload_write: färg och kommando 112233, landscape, ljud och mus.
 */
static char reload_conf[200], reload_cwd[256], reload_rep[3][160];

static void reload_write(const char *apps)
{
	char text[2048] = "";
	for (const char *p = apps; *p; p++) {
		int i = *p == 'R' ? 0 : *p == 'G' ? 1 : 2;
		const char *name[] = { "Röd", "Grön", "Blå" }, *col[] = { "ff0000", "00ff00", "0000ff" };
		const char *extra = p[1] == '+' ? "|#112233|landscape|ljud|mus" : "";
		snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s|exec %s/launch_client -c %s %s%s%s\n",
			 name[i], reload_cwd, p[1] == '+' ? "112233" : col[i], reload_rep[i], p[1] == '+' ? " " : "", extra);
		if (p[1] == '+')
			p++;
	}
	FILE *f = fopen(reload_conf, "w");
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

/* Som main: ändringen märks, väntar ut debounce och läses om. */
static void reload(struct pk_appwatch *w)
{
	uint64_t t = pk_now_us();
	CHECK_EQ(pk_appwatch_read(w, t), 1);
	CHECK(!pk_appwatch_due(w, t));
	CHECK(pk_appwatch_due(w, t + PK_APPWATCH_DEBOUNCE_MS * 1000ULL));
	struct pk_applist l = { .n = 0 };
	CHECK(pk_applist_load(&l, reload_conf, stderr) >= 0);
	pk_app_update_apps(&S.app, &l);
}

static void test_apps_reload(void)
{
	if (app_rig_open())
		return;
	if (!getcwd(reload_cwd, sizeof(reload_cwd)))
		strcpy(reload_cwd, ".");
	char dir[100];
	snprintf(dir, sizeof(dir), "%s/conf", rundir);
	CHECK_EQ(mkdir(dir, 0700), 0);
	snprintf(reload_conf, sizeof(reload_conf), "%s/apps.conf", dir);
	for (int i = 0; i < 3; i++)
		snprintf(reload_rep[i], sizeof(reload_rep[i]), "%s/reload%d.txt", rundir, i);
	reload_write("RG");
	struct pk_appwatch w;
	CHECK(pk_appwatch_init(&w, stderr) >= 0);
	CHECK_EQ(pk_appwatch_add(&w, reload_conf), 0);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_load(&l, reload_conf, stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	struct pk_home *h = &S.ui.home;
	struct pk_rect line = h->line, area = pk_ui_app_area(&S.ui);

	/* Grön startas och lämnas dold. */
	tap_tile(1);
	pid_t green = S.app.e[1].pid;
	CHECK(green > 0);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	tap_home();
	CHECK_EQ(S.app.cur, -1);

	/* Grön bort, Blå först: Grön står kvar på sin ruta som okänd, Blå och Röd på de lediga. */
	reload_write("BR");
	reload(&w);
	CHECK(S.app.e[1].used && S.app.e[1].unknown && !S.app.e[1].cmd[0]);
	CHECK_EQ(S.app.e[1].pid, green);
	CHECK(h->tile[1].used && h->tile[1].running && !strcmp(h->tile[1].name, "Grön"));
	CHECK(!strcmp(S.app.e[0].name, "Blå") && !strcmp(h->tile[0].name, "Blå"));
	CHECK(!strcmp(S.app.e[2].name, "Röd") && !strcmp(h->tile[2].name, "Röd"));
	CHECK(!h->tile[3].used && !S.app.e[3].used);
	/* Den går fortfarande att visa. */
	tap_tile(1);
	CHECK_EQ(S.app.cur, 1);
	tap_home();

	/* Flaggor ändras på Blå (som inte kör): färg, landscape, ljud, mus. */
	reload_write("B+R");
	reload(&w);
	CHECK_EQ(S.app.e[0].color, 0x112233);
	CHECK_EQ(h->tile[0].color, 0x112233);
	CHECK(S.app.e[0].landscape && S.app.e[0].audio && S.app.e[0].mouse);
	CHECK(!S.app.e[2].mouse);
	CHECK(S.app.e[1].unknown && S.app.e[1].pid == green);

	/* Samma lista igen: inget ritas om. */
	pump(NULL, NULL);
	CHECK(!pk_comp_has_damage(&S.comp));
	reload_write("B+R");
	reload(&w);
	CHECK(!pk_comp_has_damage(&S.comp));

	/* Grön stängs: rutan försvinner när den gått, och nästa omläsning lägger ut listan tätt. */
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].used, 2000);
	CHECK(!S.app.e[1].used && !h->tile[1].used);
	reload_write("B+R");
	reload(&w);
	CHECK(!strcmp(S.app.e[1].name, "Röd") && !h->tile[2].used);

	/* Röd kör och får nytt kommando och färg: står kvar (samma process), kommandot vid nästa start. */
	tap_tile(1);
	pid_t red = S.app.e[1].pid;
	CHECK(red > 0);
	RUN_UNTIL(S.app.cur == 1, 3000);
	tap_home();
	CHECK(file_has(reload_rep[0], "caps 7\n")); /* pekare, tangentbord, pek */
	reload_write("BR+");
	reload(&w);
	/* '|mus' gäller direkt för en app som kör: sätet utan wl_touch. */
	CHECK(S.app.e[1].mouse);
	RUN_UNTIL(file_has(reload_rep[0], "caps 3\n"), 2000);
	CHECK(file_has(reload_rep[0], "caps 3\n"));
	CHECK_EQ(S.app.e[1].pid, red);
	CHECK(!S.app.e[1].unknown);
	CHECK(strstr(S.app.e[1].cmd, "|") == NULL && strstr(S.app.e[1].cmd, "-c 112233"));
	CHECK_EQ(h->tile[1].color, 0x112233);
	CHECK(h->tile[1].running);
	/* Grön tillbaka medan Röd kör: Röd på sin ruta, Grön på första lediga efter Blå. */
	reload_write("BGR");
	reload(&w);
	CHECK(!strcmp(S.app.e[1].name, "Röd") && S.app.e[1].pid == red);
	CHECK(!strcmp(S.app.e[2].name, "Grön"));
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].pid, 2000);
	CHECK_EQ(S.app.e[1].pid, 0);
	CHECK(S.app.e[1].used && h->tile[1].used); /* i listan: rutan står kvar */

	kill(-green, SIGKILL);
	kill(-red, SIGKILL);
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	pk_appwatch_finish(&w);
	app_rig_close();
	unlink(reload_conf);
	rmdir(dir);
	for (int i = 0; i < 3; i++)
		unlink(reload_rep[i]);
}

static int home_head(const char *text)
{
	for (int i = 0; i < S.ui.home.nheads; i++)
		if (!strcmp(S.ui.home.head[i].text, text))
			return i;
	return -1;
}

static bool file_is(const char *path, const char *text)
{
	char buf[256] = "";
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
	if (f)
		fclose(f);
	buf[n] = 0;
	return f && !strcmp(buf, text);
}

static void recent_apps(struct pk_applist *l, const char *cwd, bool with_red)
{
	char conf[1024];
	snprintf(conf, sizeof(conf),
		 "%sGrön|exec %s/launch_client -c 00ff00 %s/senast1.txt|kat=verktyg\n"
		 "Blå|exec %s/launch_client -c 0000ff %s/senast2.txt\n",
		 with_red ? "" : "#", cwd, rundir, cwd, rundir);
	char red[512];
	snprintf(red, sizeof(red), "Röd|exec %s/launch_client -c ff0000 %s/senast0.txt|kat=spel\n", cwd, rundir);
	char all[1600];
	snprintf(all, sizeof(all), "%s%s", with_red ? red : "", conf + (with_red ? 0 : 1));
	l->n = 0;
	CHECK_EQ(pk_applist_parse(l, all, "test", stderr), with_red ? 3 : 2);
}

static void close_and_wait(int i)
{
	pid_t pid = S.app.e[i].pid;
	pk_app_close(&S.app, i);
	RUN_UNTIL(!S.app.e[i].pid && !S.app.e[i].client, 3000);
	CHECK(!S.app.e[i].pid && !S.app.e[i].client);
	if (pid > 0)
		kill(-pid, SIGKILL);
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
}

/* Senast använda genom hela skalet: kategorierna ur listan, en visad app först i listan, sparad
 * efter recent_ms och vid avslut, en borttagen app visas inte, och listan läses igen vid start. */
static void test_apps_recent(void)
{
	if (app_rig_open())
		return;
	char cwd[256], path[128], dir[100];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(dir, sizeof(dir), "%s/senast", rundir);
	snprintf(path, sizeof(path), "%s/lista", dir);
	struct pk_applist l;
	recent_apps(&l, cwd, true);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	pk_app_set_recent_path(&S.app, path); /* finns inte än: tom lista, ingen rad */
	S.app.recent_ms = 100;
	S.app.close_ms = 200;
	S.app.term_ms = 200;
	CHECK_EQ(S.ui.home.nheads, 3);
	CHECK(home_head("Spel") == 0 && home_head("Verktyg") == 1 && home_head("Övrigt") == 2);
	CHECK_EQ(home_head(PK_HOME_RECENT), -1);

	/* Röd startas och visas: först i listan, och under 'Spelas just nu' så länge den kör. */
	tap_tile(0);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(pk_recent_rank(&S.app.recent, "Röd"), 0);
	CHECK_EQ(home_head(PK_HOME_RUNNING), 0);
	CHECK_EQ(home_head(PK_HOME_RECENT), -1);
	/* Sparad efter recent_ms, inte direkt. */
	CHECK(access(path, F_OK) != 0);
	RUN_UNTIL(file_is(path, "Röd\n"), 1000);
	CHECK(file_is(path, "Röd\n"));
	CHECK(!S.app.recent.dirty);
	tap_home();
	close_and_wait(0);
	CHECK_EQ(home_head(PK_HOME_RUNNING), -1);
	CHECK_EQ(home_head(PK_HOME_RECENT), 0);
	CHECK(S.ui.home.item[0].tile == 0 && !S.ui.home.item[0].cat);

	/* Röd tas bort ur listan: inte under Senast använda, men kvar i filen. */
	recent_apps(&l, cwd, false);
	pk_app_update_apps(&S.app, &l);
	CHECK_EQ(home_head(PK_HOME_RECENT), -1);
	CHECK_EQ(home_head("Spel"), -1);
	CHECK_EQ(pk_recent_rank(&S.app.recent, "Röd"), 0);

	/* Grön visas; skalet avslutas innan timern gått: sparas i pk_app_finish. */
	S.app.recent_ms = 60000;
	int green = -1;
	for (int i = 0; i < PK_APP_MAX; i++)
		if (S.app.e[i].used && !strcmp(S.app.e[i].name, "Grön"))
			green = i;
	CHECK(green >= 0);
	if (green >= 0) {
		tap_tile(green);
		RUN_UNTIL(S.app.cur == green, 3000);
		CHECK_EQ(S.app.cur, green);
		tap_home();
		close_and_wait(green);
	}
	CHECK(S.app.recent.dirty);
	RUN_UNTIL(!pk_wl_has_client(S.wl), 1000);
	app_rig_close();
	CHECK(file_is(path, "Grön\nRöd\n"));

	/* Ny start: listan läses igen och Senast använda står där direkt. */
	if (app_rig_open())
		return;
	recent_apps(&l, cwd, true);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	pk_app_set_recent_path(&S.app, path);
	CHECK_EQ(home_head(PK_HOME_RECENT), 0);
	CHECK(S.ui.home.item[0].tile == 1 && S.ui.home.item[1].tile == 0 && S.ui.home.item[2].cat);
	CHECK(!S.app.recent.dirty);
	app_rig_close();
	CHECK(file_is(path, "Grön\nRöd\n"));
	unlink(path);
	rmdir(dir);
	for (int i = 0; i < 3; i++) {
		char rep[128];
		snprintf(rep, sizeof(rep), "%s/senast%d.txt", rundir, i);
		unlink(rep);
	}
}

/* Laddarens ljusa punkt (den första) på skärmen. */
static uint32_t loader_dot_px(void)
{
	const struct pk_surface *ld = &S.comp.surf[PK_SURF_LOAD];
	struct pk_rect d = S.app.load.dot[S.app.load.phase];
	return rot_px(ld->rect.x + d.x + d.w / 2, ld->rect.y + d.y + d.h / 2);
}

/*
 * Laddaren: syns i samma bild som trycket, i appens läge (liggande vriden), och ersätts när appen
 * mappar. Ett nytt tryck under starten startar inget. Hem döljer den, × avbryter starten och dödar
 * processen, en process som dör ger 'Kunde inte starta' och sedan Hem. Ringen går runt via
 * pk_app_deadline/pk_app_tick.
 */
static void test_loader(void)
{
	if (app_rig_open())
		return;
	char cwd[256], rep[2][128], conf[2048];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	for (int i = 0; i < 2; i++)
		snprintf(rep[i], sizeof(rep[i]), "%s/loader%d.txt", rundir, i);
	snprintf(conf, sizeof(conf),
		 "Stå|exec %s/launch_client -c ff0000 %s\n"
		 "Ligg|exec %s/launch_client -m -c 00ff00 %s|landscape\n"
		 "Död|exit 3\n"
		 "Sover|exec sleep 30\n"
		 "Ligger|exec sleep 30|landscape\n",
		 cwd, rep[0], cwd, rep[1]);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 5);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	pump(NULL, NULL);
	pump(NULL, NULL);
	S.app.term_ms = 200;
	S.app.fail_ms = 300;
	const struct pk_surface *ld = &S.comp.surf[PK_SURF_LOAD];
	struct pk_rect area = pk_ui_app_area(&S.ui), x = S.ui.home.close;
	const uint32_t dot_on = 0xf4f4f0;

	/* Stående: laddaren i samma flip som trycket. */
	int flips = S.flips;
	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	check_loading(0, "Stå", false);
	pk_loop_once(&S.loop, 0);
	CHECK_EQ(S.flips, flips + 1);
	CHECK_EQ(loader_dot_px(), dot_on);
	CHECK(screen_px(10, SCREEN_H - 1) == 0x203048); /* laddaren går ned till skärmens kant */
	/* Nya tryck (på laddaren där rutan låg, och via pkctl show) startar inget. */
	tap_at(S.ui.home.tile[0].r.x + 5, S.ui.home.tile[0].r.y + 5);
	show_app(0);
	CHECK_EQ(S.app.e[0].pid, pid);
	check_loading(0, "Stå", false);
	/* Appen mappar: laddaren bort (bufferten släppt), appen i dess ställe. */
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	CHECK(!ld->visible && !ld->fb.px && S.app.loading < 0);
	CHECK(S.comp.surf[PK_SURF_APP].visible && S.comp.surf[PK_SURF_KBD].visible);
	RUN_UNTIL(screen_px(area.x + 20, area.y + 20) == 0xff0000, 1000);
	CHECK_EQ(screen_px(area.x + 20, area.y + 20), 0xff0000);
	CHECK_EQ(S.app.e[0].pid, pid);

	/* Liggande, från en stående app: laddaren liggande över hela skärmen, vriden; Windows-
	 * knappen visar raden som för en app. */
	show_app(1);
	check_loading(1, "Ligg", true);
	pk_loop_once(&S.loop, 0);
	CHECK_EQ(loader_dot_px(), dot_on);
	{
		/* Ytans överkant ligger längs skärmens högra kant: där är det bara bakgrund. */
		int bad = 0;
		for (int y = 0; y < SCREEN_H; y += 7)
			bad += screen_px(SCREEN_W - 3, y) != 0x203048;
		CHECK_EQ(bad, 0);
	}
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	CHECK(pk_bar_visible(&S.app.bar));
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(!ld->visible && S.comp.rot == 1);
	pk_bar_hide(&S.app.bar);

	/* En app som aldrig visar något: laddaren står kvar, ringen går runt. Hem döljer den,
	 * rutan visar den igen utan ny process. */
	tap_home();
	check_home();
	tap_tile(3);
	pid = S.app.e[3].pid;
	CHECK(pid > 0);
	check_loading(3, "Sover", false);
	uint64_t d = pk_app_deadline(&S.app);
	CHECK(d > 0);
	pk_app_tick(&S.app, d);
	CHECK_EQ(S.app.load.phase, 1);
	pump(NULL, NULL);
	CHECK_EQ(loader_dot_px(), dot_on);
	/* Skärmen av: appen fryses som andra, laddaren står kvar med ringen stilla; skärmen på: den
	 * går vidare. */
	pk_app_freeze(&S.app, true);
	CHECK_EQ(pk_app_deadline(&S.app), 0);
	pk_app_tick(&S.app, d + 10 * PK_LOAD_STEP_US);
	CHECK_EQ(S.app.load.phase, 1);
	pk_app_freeze(&S.app, false);
	check_loading(3, "Sover", false);
	CHECK(pk_app_deadline(&S.app) > 0);
	pk_app_tick(&S.app, d + 10 * PK_LOAD_STEP_US);
	CHECK_EQ(S.app.load.phase, 2);
	pump(NULL, NULL);
	tap_at(area.x + 10, S.ui.home.line.y + 5); /* Hem */
	check_home();
	CHECK(!ld->visible && S.app.e[3].launching);
	CHECK_EQ(pk_app_deadline(&S.app), 0);
	tap_tile(3);
	check_loading(3, "Sover", false);
	CHECK_EQ(S.app.e[3].pid, pid);
	/* Windows-knappen på en stående laddare: Hem. */
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_HOME);
	check_home();
	tap_tile(3);
	/* × avbryter starten: Hem direkt och SIGTERM, inget fel att visa. */
	tap_at(x.x + x.w / 2, x.y + x.h / 2);
	check_home();
	CHECK(S.app.e[3].closing);
	RUN_UNTIL(!S.app.e[3].pid, 2000);
	CHECK_EQ(S.app.e[3].pid, 0);
	CHECK(waitpid(pid, NULL, WNOHANG) == -1 && errno == ECHILD);
	CHECK(!ld->visible && S.app.loading < 0);

	/* Liggande laddare: × i Windows-knappens rad. */
	tap_tile(4);
	pid = S.app.e[4].pid;
	check_loading(4, "Ligger", true);
	CHECK_EQ(pk_app_meta(&S.app, pk_now_us()), PK_APP_META_BAR);
	tap_bar(S.app.bar.close);
	check_home();
	RUN_UNTIL(!S.app.e[4].pid, 2000);
	CHECK_EQ(S.app.e[4].pid, 0);

	/* Processen dör innan den visat något: 'Kunde inte starta', sedan Hem efter fail_ms. */
	tap_tile(2);
	check_loading(2, "Död", false);
	RUN_UNTIL(S.app.load.failed, 2000);
	CHECK(S.app.load.failed && ld->visible && S.app.loading == 2);
	CHECK(!S.app.e[2].launching && !S.app.e[2].pid);
	CHECK_EQ(pk_app_deadline(&S.app), 0); /* ringen står still */
	RUN_UNTIL(S.app.loading < 0, 1000);
	check_home();
	CHECK(!ld->visible);

	for (int i = 0; i < 2; i++)
		pk_app_close(&S.app, i);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[1].pid, 3000);
	for (int i = 0; i < 5; i++) {
		CHECK_EQ(S.app.e[i].pid, 0);
		if (S.app.e[i].pid > 0)
			kill(-S.app.e[i].pid, SIGKILL);
	}
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	app_rig_close();
	for (int i = 0; i < 2; i++)
		unlink(rep[i]);
}

/*
 * '|autostart': appen startas dold när listan sätts (ingen laddare, inte visad när den mappar) och
 * räknas för '|vaken'; ett tryck på rutan visar den. Stängd med × eller dödad startas den dold igen,
 * tidigast autostart_ms efter förra starten. Utan flaggan (listan läst om) startas den inte igen.
 */
static void test_app_autostart(void)
{
	if (app_rig_open())
		return;
	S.app.autostart_ms = 300;
	S.app.close_ms = 200;
	char cwd[256], conf[1024], rep[128];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/auto.txt", rundir);
	snprintf(conf, sizeof(conf), "Tel|exec %s/launch_client -c 808080 %s|autostart|vaken\n"
		 "Annan|exec %s/launch_client %s\n", cwd, rep, cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	struct pk_app_entry *e = &S.app.e[0];
	pid_t pid = e->pid;
	CHECK(pid > 0);
	CHECK_EQ(S.app.e[1].pid, 0);
	CHECK(S.app.loading < 0 && S.app.cur < 0 && S.app.pending < 0);
	CHECK(pk_app_awake(&S.app) && !strcmp(pk_app_awake(&S.app), "Tel"));
	RUN_UNTIL(e->client && pk_wl_client_mapped(S.wl, e->client), 3000);
	CHECK(e->client && pk_wl_client_mapped(S.wl, e->client));
	CHECK(!e->launching);
	CHECK(S.app.cur < 0 && S.app.loading < 0);
	CHECK(S.ui.home.tile[0].running);

	/* Rutan visar den redan startade appen. */
	tap_tile(0);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(e->pid, pid);

	/* × stänger; den startas dold igen, inte förrän autostart_ms efter förra starten. */
	uint64_t t0 = e->started_us;
	tap_close();
	CHECK(S.app.cur < 0);
	RUN_UNTIL(!e->pid, 2000);
	CHECK_EQ(e->pid, 0);
	CHECK(!pk_app_awake(&S.app));
	RUN_UNTIL(e->pid, 2000);
	CHECK(e->pid > 0 && e->pid != pid);
	CHECK(e->started_us - t0 >= 300 * 1000);
	CHECK(S.app.cur < 0 && S.app.loading < 0);
	pid = e->pid;

	/* Dödad: samma sak. */
	RUN_UNTIL(e->client && pk_wl_client_mapped(S.wl, e->client), 3000);
	t0 = e->started_us;
	kill(-pid, SIGKILL);
	RUN_UNTIL(!e->pid, 2000);
	CHECK_EQ(e->pid, 0);
	RUN_UNTIL(e->pid, 2000);
	CHECK(e->pid > 0 && e->pid != pid);
	CHECK(e->started_us - t0 >= 300 * 1000);
	CHECK(S.app.cur < 0 && S.app.loading < 0);
	pid = e->pid;

	/* Flaggan borttagen: dödad stannar den död. */
	l.n = 0;
	snprintf(conf, sizeof(conf), "Tel|exec %s/launch_client -c 808080 %s\n", cwd, rep);
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	pk_app_update_apps(&S.app, &l);
	CHECK(!e->autostart);
	/* Nystartad: gruppen finns först när barnet kört setsid, annars når kill(-pid) ingen. */
	RUN_UNTIL(getpgid(pid) == pid, 2000);
	CHECK_EQ(getpgid(pid), pid);
	kill(-pid, SIGKILL);
	RUN_UNTIL(!e->pid, 2000);
	CHECK_EQ(e->pid, 0);
	RUN_UNTIL(e->pid, 700);
	CHECK_EQ(e->pid, 0);

	/* Flaggan tillbaka medan skalet kör: startas dold direkt (förra starten är gammal nog). */
	l.n = 0;
	snprintf(conf, sizeof(conf), "Tel|exec %s/launch_client -c 808080 %s|autostart\n", cwd, rep);
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 1);
	pk_app_update_apps(&S.app, &l);
	CHECK(e->pid > 0);
	CHECK(S.app.cur < 0 && S.app.loading < 0);
	pid = e->pid;
	l.n = 0;
	pk_app_update_apps(&S.app, &l); /* borttagen: okänd, startas inte igen */
	RUN_UNTIL(getpgid(pid) == pid, 2000);
	CHECK_EQ(getpgid(pid), pid);
	kill(-pid, SIGKILL);
	RUN_UNTIL(!e->used, 2000);
	CHECK(!e->used);
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	app_rig_close();
	unlink(rep);
}

int main(void)
{
	snprintf(rundir, sizeof(rundir), "/tmp/pekskal-test-XXXXXX");
	const char *tmp = getenv("TMPDIR");
	if (tmp && strlen(tmp) < 40)
		snprintf(rundir, sizeof(rundir), "%s/pekskal-test-XXXXXX", tmp);
	if (!mkdtemp(rundir)) {
		perror("mkdtemp");
		return 1;
	}
	setenv("XDG_RUNTIME_DIR", rundir, 1);

	test_keymap_lookup();
	srv_start();
	if (!S.wl) {
		fprintf(stderr, "FEL: servern startade inte\n");
		return 1;
	}
	test_client();
	test_socket();
	test_dialog();
	test_defunct_xdg_surface();
	test_frame_without_flip();
	test_asleep();
	test_popup();
	test_frames_on_destroyed_surface();
	test_no_touch();
	test_pointer();
	test_fullscreen();
	test_mouse();
	test_mouse_hover();
	test_mouse_pad();
	test_landscape();
	test_subsurface();
	test_subsurface_review();
	test_direct();
	test_viewport();
	test_client_scale();
	test_multi();
	test_activation();
	test_dmabuf();
	test_dmabuf_errors();
	test_dmabuf_copy_time();
	srv_stop();
	test_integration();
	test_launch();
	test_apps();
	test_apps_landscape();
	test_apps_scale();
	test_apps_landscape_kbd();
	test_apps_portrait_kbd();
	test_apps_rotate();
	test_apps_audio();
	test_apps_switch();
	test_loader();
	test_unknown_full();
	test_unknown_title();
	test_apps_text_input();
	test_apps_activation();
	test_app_remap();
	test_orphan_process();
	test_app_dead_client();
	test_close_same_tap();
	test_launch_token();
	test_app_group();
	test_app_group_new_client();
	test_app_group_takeover();
	test_app_autostart();
	test_apps_reload();
	test_apps_recent();
	test_listen_default();
	rmdir(rundir);

	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller (wayland)\n", checks);
	return 0;
}
