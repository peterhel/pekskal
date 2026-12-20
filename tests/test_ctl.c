/*
 * Värdtester för kontrollsocketen: protokolltolkningen, och kommandona genom ett headless-skal
 * (hem, tangentbord, wayland, appar) med en testklient som tar emot pek och tangenter. Klienten
 * till kontrollsocketen är en SOCK_SEQPACKET-socketpair; den riktiga socketen provas om
 * sandlådan låter oss binda en.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/input-event-codes.h>

#include "audio.h"
#include "chime.h"
#include "ctl.h"
#include "display.h"
#include "loop.h"
#include "orient.h"
#include "power.h"
#include "sleep.h"
#include "surface.h"
#include "timelog.h"
#include "ui_shell.h"
#include "ui_toast.h"
#include "wake.h"
#include "wifi.h"
#include "wl_app.h"
#include "wl_keymap.h"
#include "wl_client.h"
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

#define CHECK_STR(a, b)                                                                        \
	do {                                                                                   \
		const char *_a = (a), *_b = (b);                                               \
		checks++;                                                                      \
		if (strncmp(_a, _b, strlen(_b))) {                                             \
			failed++;                                                              \
			fprintf(stderr, "%s:%d: FEL: '%s' börjar inte med '%s'\n", __FILE__, \
				__LINE__, _a, _b);                                             \
		}                                                                              \
	} while (0)

#define SCREEN_W 800
#define SCREEN_H 1280
#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

static void test_parse(void)
{
	struct pk_ctl_cmd c;
	const char *err = NULL;
	CHECK_EQ(pk_ctl_parse("tap 10 20\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_TAP && c.n[0] == 10 && c.n[1] == 20 && !c.app);
	CHECK_EQ(pk_ctl_parse("tap -app 10 20", &c, &err), 0);
	CHECK(c.op == PK_CTL_TAP && c.n[0] == 10 && c.n[1] == 20 && c.app);
	CHECK_EQ(pk_ctl_parse("drag 1 2 3 4 500", &c, &err), 0);
	CHECK(c.op == PK_CTL_DRAG && c.n[0] == 1 && c.n[3] == 4 && c.n[4] == 500);
	CHECK_EQ(pk_ctl_parse("vol 40", &c, &err), 0);
	CHECK(c.op == PK_CTL_VOL && c.n[0] == 40);
	CHECK_EQ(pk_ctl_parse("shot", &c, &err), 0);
	CHECK(c.op == PK_CTL_SHOT && !c.ppm && !c.arg[0]);
	CHECK_EQ(pk_ctl_parse("shot -ppm /tmp/a.ppm", &c, &err), 0);
	CHECK(c.ppm && !strcmp(c.arg, "/tmp/a.ppm"));
	CHECK_EQ(pk_ctl_parse("shot /x.png", &c, &err), 0);
	CHECK(!c.ppm && !strcmp(c.arg, "/x.png"));
	CHECK_EQ(pk_ctl_parse("key hej på\\ndig\\b\\\\", &c, &err), 0);
	CHECK(c.op == PK_CTL_KEY && !strcmp(c.arg, "hej på\ndig\b\\"));
	CHECK_EQ(pk_ctl_parse("show Musik spelare", &c, &err), 0);
	CHECK(c.op == PK_CTL_SHOW && !strcmp(c.arg, "Musik spelare"));
	CHECK_EQ(pk_ctl_parse("back", &c, &err), 0);
	CHECK_EQ(pk_ctl_parse("apps", &c, &err), 0);
	CHECK_EQ(pk_ctl_parse("state\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_STATE);
	CHECK_EQ(pk_ctl_parse("power short", &c, &err), 0);
	CHECK(c.op == PK_CTL_POWER && c.n[0] == 0);
	CHECK_EQ(pk_ctl_parse("power long\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_POWER && c.n[0] == 1);
	CHECK_EQ(pk_ctl_parse("screen", &c, &err), 0);
	CHECK(c.op == PK_CTL_SCREEN);
	CHECK_EQ(pk_ctl_parse("restart-shell\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_RESTART_SHELL);
	CHECK_EQ(pk_ctl_parse("key-meta", &c, &err), 0);
	CHECK(c.op == PK_CTL_META);
	CHECK_EQ(pk_ctl_parse("restart-audio\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_RESTART_AUDIO);
	CHECK_EQ(pk_ctl_parse("sleep-state", &c, &err), 0);
	CHECK(c.op == PK_CTL_SLEEP_STATE);
	CHECK_EQ(pk_ctl_parse("wifi-state\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_WIFI_STATE);
	CHECK_EQ(pk_ctl_parse("lab on\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_LAB && c.n[0] == 1);
	CHECK_EQ(pk_ctl_parse("lab off", &c, &err), 0);
	CHECK(c.op == PK_CTL_LAB && c.n[0] == 0);
	CHECK_EQ(pk_ctl_parse("lab state", &c, &err), 0);
	CHECK(c.op == PK_CTL_LAB && c.n[0] == 2);
	CHECK_EQ(pk_ctl_parse("rotate auto\n", &c, &err), 0);
	CHECK(c.op == PK_CTL_ROTATE && c.n[0] == -1);
	CHECK_EQ(pk_ctl_parse("rotate 270", &c, &err), 0);
	CHECK(c.op == PK_CTL_ROTATE && c.n[0] == 3);
	CHECK_EQ(pk_ctl_parse("rotate 0", &c, &err), 0);
	CHECK(c.op == PK_CTL_ROTATE && c.n[0] == 0);
	CHECK_EQ(pk_ctl_parse("rotate state", &c, &err), 0);
	CHECK(c.op == PK_CTL_ROTATE && c.n[0] == 4);
	/* Specialtangenter: kvar som PK_CTL_SPECIAL NAMN }. */
	CHECK_EQ(pk_ctl_parse("key a\\{esc}\\{ctrl+f5}\\{ctrl+shift+c}{}", &c, &err), 0);
	CHECK(!strcmp(c.arg, "a\x01" "esc}\x01" "ctrl+f5}\x01" "ctrl+shift+c}{}"));
	uint32_t sym, mods;
	CHECK_EQ(pk_ctl_special("ctrl+f5", 7, &sym, &mods), 0);
	CHECK(sym == PK_KEYSYM_F(5) && mods == PK_MOD_CTRL);
	CHECK_EQ(pk_ctl_special("f12", 3, &sym, &mods), 0);
	CHECK(sym == PK_KEYSYM_F(12) && mods == 0);
	CHECK_EQ(pk_ctl_special("shift+tab", 9, &sym, &mods), 0);
	CHECK(sym == PK_KEYSYM_TAB && mods == PK_MOD_SHIFT);
	CHECK_EQ(pk_ctl_special("ctrl+å", strlen("ctrl+å"), &sym, &mods), 0);
	CHECK(sym == 0xe5 && mods == PK_MOD_CTRL);
	CHECK_EQ(pk_ctl_special("f", 1, &sym, &mods), 0);
	CHECK_EQ(sym, 'f');

	static const char *bad[] = {
		"", "tapp 1 2", "tap 1", "tap 1 2 3", "tap x 2", "tap 1 2x", "drag 1 2 3 4", "drag 1 2 3 4 0",
		"drag 1 2 3 4 10001", "vol", "vol tio", "key", "key \\q", "show", "shot rel.png",
		"shot /a /b", "shot -ppm rel.ppm", "back nu", "state x", "tap 1 99999999999",
		"power", "power kort", "power short long", "screen on", "restart-shell nu",
		"restart-audio nu", "sleep-state nu", "wifi-state nu", "lab", "lab på", "lab on off",
		"rotate", "rotate 45", "rotate 90 180", "rotate låst", "rotate -90",
		"key-meta nu", "key \\{", "key \\{esc", "key \\{}", "key \\{f13}", "key \\{f0}", "key \\{f05}",
		"key \\{ctrl+}", "key \\{ctrl+ab}", "key \\{Esc}", "key \\{☺}", "key \x01",
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		err = NULL;
		int r = pk_ctl_parse(bad[i], &c, &err);
		if (r != -1 || !err)
			fprintf(stderr, "tolkades: '%s'\n", bad[i]);
		CHECK(r == -1 && err);
	}
	CHECK_EQ(pk_ctl_parse("shot -ppm", &c, &err), 0); /* standardfilen, som PPM */
	CHECK(c.ppm && !c.arg[0]);
	char longline[PK_CTL_LINE_MAX + 10];
	memset(longline, 'a', sizeof(longline) - 1);
	longline[sizeof(longline) - 1] = 0;
	memcpy(longline, "key ", 4);
	CHECK_EQ(pk_ctl_parse(longline, &c, &err), -1);
}

/* Skalet i miniatyr, som main kopplar det. */
static struct {
	struct pk_display *disp;
	struct pk_comp comp;
	struct pk_loop loop;
	struct pk_ui ui;
	struct pk_wl *wl;
	struct pk_app app;
	struct pk_timelog log;
	struct pk_ctl ctl;
	struct pk_power power;
	int execs;          /* falsk exec: inget körs på riktigt */
	int quits, quit_status; /* falsk quit: skalet avslutas inte */
	char exec_cmd[64];
	struct pk_touch_event ev[128];
	int nev;
	uint64_t iter_max_us; /* längsta pk_loop_once i cmd() */
} S;

static uid_t fake_uid;
static int (*real_peer_uid)(int fd, uid_t *uid);

static int fake_peer_uid(int fd, uid_t *uid)
{
	(void)fd;
	*uid = fake_uid;
	return 0;
}

static void prepare(void *data)
{
	(void)data;
	if (pk_power_prepare(&S.power, pk_now_us()) && pk_comp_has_damage(&S.comp) && !pk_display_flip_pending(S.disp)) {
		pk_comp_paint(&S.comp, pk_display_back(S.disp));
		pk_timelog_drawn(&S.log, pk_now_us());
		pk_display_flip(S.disp);
	}
	pk_wl_flush(S.wl);
}

static void on_flip(void *data, uint64_t t_us)
{
	(void)data;
	pk_timelog_flip(&S.log, t_us);
	pk_wl_flip_done(S.wl, t_us);
}

static void on_wl(void *data, int fd, short revents)
{
	(void)data, (void)fd, (void)revents;
	pk_wl_dispatch(S.wl);
}

/* Som main: samma väg som pekskärmen, panelens punkt vriden till skärmens. */
static void on_touch(void *data, const struct pk_touch_event *pev)
{
	(void)data;
	struct pk_touch_event e = *pev, *ev = &e;
	pk_comp_from_phys(&S.comp, pev->x, pev->y, &e.x, &e.y);
	if (pk_power_touch(&S.power, ev, pk_now_us()))
		return;
	if (S.nev < (int)(sizeof(S.ev) / sizeof(S.ev[0])))
		S.ev[S.nev++] = *ev;
	pk_app_touch(&S.app, ev);
}

static void fake_quit(void *data, int status)
{
	(void)data;
	S.quits++;
	S.quit_status = status;
}

static int fake_exec(void *data, char *const argv[])
{
	(void)data;
	S.execs++;
	snprintf(S.exec_cmd, sizeof(S.exec_cmd), "%s %s", argv[0], argv[1] ? argv[1] : "");
	return 0;
}

static char *logtext;
static size_t loglen;
static FILE *logf;

static int rig_open(void)
{
	memset(&S, 0, sizeof(S));
	struct pk_metrics m = { SCREEN_W, SCREEN_H, 107, 172 };
	logf = open_memstream(&logtext, &loglen);
	pk_timelog_init(&S.log, logf);
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, on_flip, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	CHECK_EQ(pk_ui_init(&S.ui, &S.comp, &m, FONT), 0);
	S.ui.log = &S.log;
	S.wl = pk_wl_create(&S.comp, S.disp, m.w_mm, m.h_mm);
	CHECK(S.wl != NULL);
	if (!S.wl)
		return -1;
	CHECK_EQ(pk_app_init(&S.app, &S.ui, S.wl, &S.log), 0);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), on_wl, NULL);
	CHECK_EQ(pk_ctl_init(&S.ctl, &S.loop, &S.app, NULL, on_touch, NULL, NULL), 0);
	CHECK_EQ(pk_power_init(&S.power, &S.ui, S.disp, S.wl, &S.app, logf), 0);
	S.power.exec = fake_exec;
	S.power.quit = fake_quit;
	S.ctl.power = &S.power;
	real_peer_uid = S.ctl.peer_uid;
	S.ctl.peer_uid = fake_peer_uid;
	return 0;
}

static void rig_close(void)
{
	pk_ctl_finish(&S.ctl);
	pk_app_finish(&S.app);
	pk_wl_destroy(S.wl);
	pk_ui_finish(&S.ui);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	fclose(logf);
	free(logtext);
}

/* En klient till kontrollsocketen; -1 om skalet avvisade den (svaret ligger då i *why). */
static int ctl_connect(char *why, size_t len)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv))
		return -1;
	if (pk_ctl_add_client(&S.ctl, sv[0])) {
		ssize_t n = recv(sv[1], why, len - 1, MSG_DONTWAIT);
		why[n > 0 ? n : 0] = 0;
		close(sv[1]);
		return -1;
	}
	return sv[1];
}

/* Skicka en rad (NULL = ingen, vänta bara) och pumpa skal och testklient tills svaret kommer
 * (högst 3 s). */
static const char *cmd(int fd, const char *line, struct tc *c)
{
	static char buf[PK_CTL_REPLY_MAX + 1];
	buf[0] = 0;
	if (line && send(fd, line, strlen(line), MSG_NOSIGNAL) < 0)
		return "(send)";
	uint64_t end = pk_now_us() + 3000000;
	while (pk_now_us() < end) {
		if (c)
			tc_flush(c);
		uint64_t t = pk_now_us();
		pk_loop_once(&S.loop, 2);
		t = pk_now_us() - t;
		if (t > S.iter_max_us)
			S.iter_max_us = t;
		if (c)
			tc_read(c);
		struct pollfd p = { fd, POLLIN, 0 };
		if (poll(&p, 1, 0) > 0) {
			ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
			buf[n > 0 ? n : 0] = 0;
			if (n == 0)
				return "(stängd)";
			return buf;
		}
	}
	return "(inget svar)";
}

static void pump(struct tc *c)
{
	for (int i = 0; i < 6; i++) {
		tc_flush(c);
		pk_loop_once(&S.loop, 0);
		tc_read(c);
	}
}

static uint32_t screen_px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

static unsigned char *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	static unsigned char buf[8 << 20];
	*len = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	return buf;
}

static uint32_t be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Pixeln (x, y) ur en PNG från pngw (okomprimerade block om 65535 byte). */
static uint32_t png_px(const unsigned char *f, int w, int x, int y)
{
	size_t stride = 1 + 3 * (size_t)w, off = (size_t)y * stride + 1 + 3 * (size_t)x;
	/* IDAT börjar efter signatur (8) och IHDR (25): längd, typ, zlib-huvud (2). */
	const unsigned char *z = f + 8 + 25 + 8 + 2;
	size_t block = off / 65535;
	const unsigned char *p = z + block * (65535 + 5) + 5 + off % 65535;
	/* En pixel kan ligga över en blockgräns; testet väljer pixlar som inte gör det. */
	return (uint32_t)p[0] << 16 | p[1] << 8 | p[2];
}

static char tmpdir[128];

static void test_shell(void)
{
	if (rig_open())
		return;
	char why[600];

	/* Bara root: andra uid avvisas med ett svar, root släpps in. */
	fake_uid = 1000;
	CHECK_EQ(ctl_connect(why, sizeof(why)), -1);
	CHECK_STR(why, "fel bara root");
	/* Kommandot ligger redan oläst hos skalet när det avvisar (som pkctl: connect, send): svaret
	 * ska ändå fram, inte försvinna i ECONNRESET när skalet stänger. */
	{
		int sv[2];
		CHECK_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv), 0);
		CHECK_EQ(send(sv[1], "state", 5, 0), 5);
		CHECK_EQ(pk_ctl_add_client(&S.ctl, sv[0]), -1);
		CHECK_STR(cmd(sv[1], NULL, NULL), "fel bara root");
		char b[8];
		CHECK_EQ(recv(sv[1], b, sizeof(b), MSG_DONTWAIT), 0); /* sedan stängt */
		close(sv[1]);
		/* Skickar den efter avvisningen: svaret är kvar att läsa. */
		CHECK_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv), 0);
		CHECK_EQ(pk_ctl_add_client(&S.ctl, sv[0]), -1);
		send(sv[1], "state", 5, MSG_NOSIGNAL);
		CHECK_STR(cmd(sv[1], NULL, NULL), "fel bara root");
		close(sv[1]);
		pk_loop_once(&S.loop, 0);
	}
	fake_uid = 0;
	int fd = ctl_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0)
		return;

	/* Fel syns som 'fel …' och anslutningen lever vidare. */
	CHECK_STR(cmd(fd, "hopp", NULL), "fel okänt kommando");
	CHECK_STR(cmd(fd, "tap 900 10", NULL), "fel utanför skärmen");
	CHECK_STR(cmd(fd, "tap -app 10 10", NULL), "fel ingen app visas");
	CHECK_STR(cmd(fd, "vol 30", NULL), "fel ingen mixer");
	char huge[PK_CTL_LINE_MAX + 50];
	memset(huge, 'x', sizeof(huge) - 1);
	huge[sizeof(huge) - 1] = 0;
	CHECK_STR(cmd(fd, huge, NULL), "fel för lång rad");
	CHECK_STR(cmd(fd, "state", NULL), "ok vol=ingen rss=");
	CHECK(strstr(cmd(fd, "state", NULL), "visad=hem") != NULL);

	/* key utan app: hemmets textrad, som tangentbordet. */
	CHECK_STR(cmd(fd, "key hå\\b\\bej", NULL), "ok 6 tecken");
	CHECK(!strcmp(S.ui.home.text, "ej"));

	/* tap på en tangent: samma väg som pekskärmen, egen slot, DOWN … UP efter ~50 ms. Hemmet
	 * visas utan tangentbord; här tas det fram för hand. */
	CHECK(!S.comp.surf[PK_SURF_KBD].visible);
	pk_surface_set_visible(&S.comp, PK_SURF_KBD, true);
	int a = pk_kbd_find(&S.ui.kbd, "a");
	struct pk_rect kz = S.ui.kbd.zones.z[a].px;
	char line[600];
	snprintf(line, sizeof(line), "tap %d %d", kz.x + kz.w / 2, kz.y + kz.h / 2);
	S.nev = 0;
	CHECK_STR(cmd(fd, line, NULL), "ok");
	CHECK(!strcmp(S.ui.home.text, "eja"));
	CHECK_EQ(S.nev, 2);
	CHECK(S.ev[0].type == PK_TOUCH_DOWN && S.ev[1].type == PK_TOUCH_UP);
	CHECK_EQ(S.ev[0].slot, PK_TOUCH_SYNTH_SLOT);
	CHECK(S.ev[1].t_us - S.ev[0].t_us >= PK_CTL_TAP_MS * 1000);
	CHECK(S.ui.kbd.pressed[PK_TOUCH_SYNTH_SLOT] < 0); /* släppt */
	fflush(logf);
	CHECK(strstr(logtext, "touch x=") != NULL); /* tidsloggen fick trycket */
	pk_surface_set_visible(&S.comp, PK_SURF_KBD, false);

	/* En app (klient via socketpair, okänd: heter som sin titel "test") mellan textraden och
	 * tangentbordet. */
	int sv[2];
	CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
	CHECK(pk_wl_add_client_fd(S.wl, sv[0]) != NULL);
	struct tc_state st;
	struct tc *c = tc_connect_fd(sv[1], &st);
	CHECK(c != NULL);
	if (!c)
		return;
	pump(c);
	tc_make_toplevel(c);
	pump(c);
	struct pk_rect area = pk_ui_app_area(&S.ui);
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, area.w, area.h);
	pump(c);
	CHECK(S.app.cur >= 0);
	CHECK(strstr(cmd(fd, "state", c), "visad=" "test") != NULL);
	const char *ap = cmd(fd, "apps", c);
	CHECK_STR(ap, "ok 1\n" "test" "\tkör visas kat=Övrigt"); /* okända kommer inte i senast-listan */
	/* En app ur listan: senast-platsen och kategorin (rubriken, sist på raden). */
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, "Spel lek|true|kat=spel lek", "test", stderr), 1);
	pk_app_update_apps(&S.app, &l);
	pk_recent_touch(&S.app.recent, "Spel lek");
	ap = cmd(fd, "apps", c);
	CHECK(strstr(ap, "ok 2\n") == ap);
	CHECK(strstr(ap, "\nSpel lek\tav senast=1 kat=Spel lek") != NULL);
	CHECK(strstr(ap, "\n" "test" "\tkör visas kat=Övrigt") != NULL);
	l.n = 0;
	pk_app_update_apps(&S.app, &l);

	/* tap i appen: klienten får DOWN och UP i appens koordinater, i den syntetiska sloten. */
	st.ntouch = 0;
	fflush(logf);
	size_t log0 = loglen;
	CHECK_STR(cmd(fd, "tap 100 300", c), "ok");
	pump(c);
	int downs = 0, ups = 0;
	for (int i = 0; i < st.ntouch; i++) {
		if (st.touch[i].type == TC_DOWN) {
			downs++;
			CHECK_EQ(st.touch[i].x, 100);
			CHECK_EQ(st.touch[i].y, 300 - area.y);
			CHECK_EQ(st.touch[i].id, PK_TOUCH_SYNTH_SLOT);
		}
		ups += st.touch[i].type == TC_UP;
	}
	CHECK_EQ(downs, 1);
	CHECK_EQ(ups, 1);
	/* Tidsloggen väntar på klientens bild, som för ett riktigt tryck. */
	tc_draw(c, area.w, area.h, 0xff00ff00, 0, 0, 10, 10);
	pump(c);
	fflush(logf);
	CHECK(loglen > log0 && strstr(logtext + log0, "touch x=100") && strstr(logtext + log0, "(klient: commit="));
	/* tap -app: punkten i appens koordinater (stående: bara förskjuten med appytan). */
	st.ntouch = 0;
	CHECK_STR(cmd(fd, "tap -app 120 250", c), "ok");
	pump(c);
	CHECK(st.ntouch > 0 && st.touch[0].type == TC_DOWN && st.touch[0].x == 120 && st.touch[0].y == 250);
	snprintf(line, sizeof(line), "tap -app %d 10", area.w);
	CHECK_STR(cmd(fd, line, c), "fel utanför appen");

	/* drag: DOWN, MOTION i steg om ~16 ms längs linjen, UP i målet efter MS. */
	st.ntouch = 0;
	S.nev = 0;
	CHECK_STR(cmd(fd, "drag 100 300 300 500 160", c), "ok");
	pump(c);
	CHECK(S.nev >= 2 + 160 / PK_CTL_STEP_MS - 3);
	CHECK(S.ev[0].type == PK_TOUCH_DOWN && S.ev[0].x == 100 && S.ev[0].y == 300);
	CHECK(S.ev[S.nev - 1].type == PK_TOUCH_UP && S.ev[S.nev - 1].x == 300 && S.ev[S.nev - 1].y == 500);
	CHECK(S.ev[S.nev - 2].type == PK_TOUCH_MOTION && S.ev[S.nev - 2].x == 300);
	CHECK(S.ev[S.nev - 1].t_us - S.ev[0].t_us >= 160000);
	bool line_ok = true, step_ok = true;
	for (int i = 1; i < S.nev - 1; i++) {
		line_ok &= S.ev[i].type == PK_TOUCH_MOTION && S.ev[i].x - 100 == S.ev[i].y - 300 && S.ev[i].x >= S.ev[i - 1].x;
		if (i > 1)
			step_ok &= S.ev[i].t_us - S.ev[i - 1].t_us >= (PK_CTL_STEP_MS - 2) * 1000;
	}
	CHECK(line_ok);
	CHECK(step_ok);
	int motions = 0;
	for (int i = 0; i < st.ntouch; i++)
		motions += st.touch[i].type == TC_MOTION;
	CHECK(motions >= 160 / PK_CTL_STEP_MS - 3);
	CHECK(st.ntouch > 0 && st.touch[st.ntouch - 1].type != TC_DOWN);

	/* Ett tryck åt gången: under ett drag avvisas nästa, från en annan anslutning. */
	int fd2 = ctl_connect(why, sizeof(why));
	CHECK(fd2 >= 0);
	CHECK_EQ(send(fd, "drag 10 300 20 300 300", 22, 0), 22);
	pk_loop_once(&S.loop, 0);
	CHECK_STR(cmd(fd2, "tap 5 300", c), "fel ett tryck pågår");
	CHECK_STR(cmd(fd, NULL, c), "ok"); /* väntar ut draget: svaret på det */
	/* Går den som drar innan det är klart: draget avslutas ändå (UP), ingen får svar. */
	CHECK_EQ(send(fd2, "drag 10 300 20 300 100", 22, 0), 22);
	pk_loop_once(&S.loop, 0);
	close(fd2);
	S.nev = 0;
	for (uint64_t end = pk_now_us() + 300000; pk_now_us() < end;)
		pk_loop_once(&S.loop, 5);
	CHECK(S.nev > 0 && S.ev[S.nev - 1].type == PK_TOUCH_UP);
	CHECK(!S.ctl.g.on);

	/* key med appen synlig: till klienten, inte hemmet. */
	st.nkey = 0;
	CHECK_STR(cmd(fd, "key aö", c), "ok 2 tecken");
	pump(c);
	CHECK_EQ(st.nkey, 4);
	CHECK_EQ(st.key[0].key, KEY_A);
	CHECK_EQ(st.key[2].key, KEY_SEMICOLON); /* ö på svensk layout */
	CHECK(!strcmp(S.ui.home.text, "eja"));
	/* Specialtangenter till appen: Esc, Ctrl+F5, och vanliga tecken runt om. */
	st.nkey = 0;
	CHECK_STR(cmd(fd, "key \\{esc}\\{ctrl+f5}x", c), "ok 3 tecken");
	pump(c);
	CHECK_EQ(st.nkey, 8);
	CHECK_EQ(st.key[0].key, KEY_ESC);
	CHECK_EQ(st.key[0].mods, 0);
	CHECK_EQ(st.key[2].key, KEY_LEFTCTRL); /* Ctrl som riktig tangent runt F5 */
	CHECK_EQ(st.key[3].key, KEY_F5);
	CHECK_EQ(st.key[3].mods, PK_MOD_CTRL);
	CHECK_EQ(st.key[5].key, KEY_LEFTCTRL);
	CHECK_EQ(st.key[5].pressed, 0);
	CHECK_EQ(st.key[6].key, KEY_X);
	CHECK_EQ(st.key[6].mods, 0);
	/* key-meta: en stående app → raden överst, igen → Hem; på hemmet inget. */
	CHECK_STR(cmd(fd, "key-meta", c), "ok rad");
	CHECK(S.comp.surf[PK_SURF_BAR].visible && S.comp.rot == 0);
	CHECK_EQ(S.app.cur, 0);
	CHECK_STR(cmd(fd, "key-meta", c), "ok hem");
	CHECK_EQ(S.app.cur, -1);
	CHECK_STR(cmd(fd, "key-meta", c), "ok inget");
	CHECK_STR(cmd(fd, "key \\{esc}", c), "fel \\{esc} efter 0 tecken");
	CHECK_STR(cmd(fd, "key ab\\{esc}", c), "fel \\{esc} efter 2 tecken");
	CHECK(!strcmp(S.ui.home.text, "ejaab"));

	/* back och show. */
	CHECK_STR(cmd(fd, "back", c), "ok hem");
	CHECK_EQ(S.app.cur, -1);
	CHECK_STR(cmd(fd, "show Finns-inte", c), "fel ingen app");
	CHECK_STR(cmd(fd, "show " "test", c), "ok visas " "test");
	CHECK(S.app.cur >= 0);
	CHECK_STR(cmd(fd, "show OKÄND", c), "fel ingen app"); /* bara ASCII-skiftläge */
	/* Klienten lever men har inget fönster (gör om det): show väntar med laddaren, stänger inte. */
	CHECK_STR(cmd(fd, "back", c), "ok hem");
	tc_destroy_window(c);
	pump(c);
	CHECK_STR(cmd(fd, "show test", c), "ok väntar på fönster från test");
	CHECK(S.app.loading >= 0 && !S.app.e[S.app.loading].closing);
	tc_make_toplevel(c);
	pump(c);
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, area.w, area.h);
	pump(c);
	CHECK(S.app.cur >= 0);
	CHECK_STR(cmd(fd, "show test", c), "ok visas test");
	pump(c);
	/* Visad igen: servern har släppt den gamla bilden, klienten ritar om. */
	tc_draw(c, area.w, area.h, 0xff336699, 0, 0, area.w, area.h);
	pump(c);
	tc_draw(c, area.w, area.h, 0xff00ff00, 0, 0, 10, 10);
	pump(c);

	/* shot: barnet skriver och svarar; skalet gör bara fork och mäts. */
	char png[300];
	snprintf(png, sizeof(png), "%s/skärm.png", tmpdir);
	snprintf(line, sizeof(line), "shot %s", png);
	pump(c);
	S.iter_max_us = 0;
	const char *r = cmd(fd, line, c);
	snprintf(why, sizeof(why), "ok %s 800x1280", png);
	CHECK(!strcmp(r, why));
	printf("shot: längsta varv i skalet %.2f ms\n", S.iter_max_us / 1000.0);
	CHECK(S.iter_max_us < 30000);
	int status = -1;
	CHECK_EQ(waitpid(S.ctl.last_shot, &status, 0), S.ctl.last_shot);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	/* Svaret kom från barnet; skalet har släppt anslutningen. */
	char eof[8];
	CHECK_EQ(recv(fd, eof, sizeof(eof), 0), 0);
	close(fd);
	size_t len = 0;
	unsigned char *f = slurp(png, &len);
	CHECK(f != NULL);
	if (f) {
		CHECK_EQ(len, 8 + 25 + 12 + 2 + (1280 * 2401 + 65534) / 65535 * 5 + 1280 * 2401 + 4 + 12);
		CHECK(!memcmp(f + 12, "IHDR", 4) && be32(f + 16) == 800 && be32(f + 20) == 1280);
		CHECK_EQ(png_px(f, 800, 5, area.y + 100), 0x336699); /* appen */
		CHECK_EQ(screen_px(5, area.y + 100), 0x336699);
		CHECK_EQ(png_px(f, 800, 2, area.y + 2), 0x00ff00); /* appens gröna hörn */
		struct pk_rect lz = S.ui.home.line;
		CHECK_EQ(png_px(f, 800, lz.x + 1, lz.y + 1), screen_px(lz.x + 1, lz.y + 1));
		CHECK_EQ(png_px(f, 800, kz.x + 2, kz.y + 2), screen_px(kz.x + 2, kz.y + 2));
	}
	snprintf(why, sizeof(why), "%s.tmp", png);
	CHECK(access(why, F_OK) != 0);

	/* shot -ppm, och ett fel (katalogen finns inte) som barnet svarar med. */
	fd = ctl_connect(why, sizeof(why));
	char ppm[300];
	snprintf(ppm, sizeof(ppm), "%s/skärm.ppm", tmpdir);
	snprintf(line, sizeof(line), "shot -ppm %s", ppm);
	snprintf(why, sizeof(why), "ok %s 800x1280", ppm);
	CHECK(!strcmp(cmd(fd, line, c), why));
	waitpid(S.ctl.last_shot, NULL, 0);
	close(fd);
	f = slurp(ppm, &len);
	CHECK(f && len == 16 + 800 * 1280 * 3 && !memcmp(f, "P6\n800 1280\n255\n", 16));
	fd = ctl_connect(why, sizeof(why));
	snprintf(line, sizeof(line), "shot %s/finns-inte/x.png", tmpdir);
	CHECK_STR(cmd(fd, line, c), "fel ");
	waitpid(S.ctl.last_shot, NULL, 0);
	close(fd);
	/* Utan socket finns ingen standardfil. */
	fd = ctl_connect(why, sizeof(why));
	CHECK_STR(cmd(fd, "shot", c), "fel ange FIL");

	/* Fullt: PK_CTL_CLIENTS anslutningar, nästa avvisas. */
	int more[PK_CTL_CLIENTS];
	int n = 0;
	for (; n < PK_CTL_CLIENTS - 1; n++)
		more[n] = ctl_connect(why, sizeof(why));
	CHECK_EQ(ctl_connect(why, sizeof(why)), -1);
	CHECK_STR(why, "fel för många");
	for (int i = 0; i < n; i++)
		close(more[i]);
	close(fd);
	pk_loop_once(&S.loop, 0); /* skalet ser att de gått */
	fd = ctl_connect(why, sizeof(why));
	CHECK(fd >= 0);
	close(fd);

	tc_disconnect(c);
	rig_close();
}

/* Strömknappen simulerad: skärmen av och på, menyn, och ett val på menyn med tap fångas av den
 * falska exec:en (reboot körs aldrig i tester). */
/* Ljudet med falska steg som aldrig blir klara: omstarten pågår under testet. */
static void a_nop(void *d) { (void)d; }
static bool a_open(void *d) { (void)d; return true; }
static int a_holders(void *d, struct pk_audio_holder *h, int max) { (void)d, (void)h, (void)max; return 0; }
static pid_t a_spawn(void *d, char *const argv[]) { (void)d, (void)argv; return 1000; }
static bool a_ready(void *d) { (void)d; return true; }
static void a_hung(void *d, uint64_t now, bool first) { (void)d, (void)now, (void)first; }
static const struct pk_audio_ops audio_ops = { .mixer_close = a_nop, .mixer_open = a_open, .release = a_nop,
					       .holders = a_holders, .spawn = a_spawn, .card_ready = a_ready,
					       .hung = a_hung };

static void test_power(void)
{
	if (rig_open())
		return;
	char why[600];
	fake_uid = 0;
	int fd = ctl_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	CHECK_STR(cmd(fd, "screen", NULL), "ok on");
	CHECK_STR(cmd(fd, "sleep-state", NULL), "ok skärm=på frysta=- governor=orörd suspend=- suspends=0 pek=-");
	CHECK_STR(cmd(fd, "wifi-state", NULL), "ok wifi=av");
	struct pk_wifi wf;
	pk_wifi_init(&wf, NULL, NULL, NULL, "pk-test0", pk_now_us());
	S.ctl.wifi = &wf;
	CHECK_STR(cmd(fd, "wifi-state", NULL),
		  "ok wifi=av svar=- steg=- tapp=0 steg=0 läge=nere adress=ingen signal=- fel=-");
	wf.watching = wf.present = wf.up = true;
	wf.signal = -61;
	pk_wifi_answer(&wf, pk_now_us());
	CHECK_STR(cmd(fd, "wifi-state", NULL),
		  "ok wifi=på svar=för 0 s sedan steg=- tapp=0 steg=0 läge=ok adress=ingen signal=-61 dBm fel=-");
	S.ctl.wifi = NULL;
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm av");
	CHECK_STR(cmd(fd, "screen", NULL), "ok off");
	CHECK_STR(cmd(fd, "sleep-state", NULL), "ok skärm=av frysta=- governor=orörd suspend=- suspends=0 pek=-");
	CHECK(!pk_display_on(S.disp));
	int nev = S.nev;
	CHECK_STR(cmd(fd, "tap 400 1200", NULL), "ok"); /* kastas */
	CHECK_EQ(S.nev, nev);
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm på");
	CHECK_STR(cmd(fd, "screen", NULL), "ok on");
	CHECK(pk_display_on(S.disp));

	/* Med sömnen: de frysta apparna och suspend. */
	struct pk_sleep sl;
	pk_sleep_init(&sl, NULL, NULL, NULL);
	sl.suspend_ms = 0;
	S.power.sleep = &sl;
	struct pk_app_entry *e = &S.app.e[0];
	e->used = e->frozen = true;
	snprintf(e->name, sizeof(e->name), "Spel");
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm av");
	CHECK_STR(cmd(fd, "sleep-state", NULL), "ok skärm=av frysta=Spel governor=orörd suspend=aldrig suspends=0 pek=-");
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm på");
	e->used = e->frozen = false;

	/* Labbläget: på, av och läst; sleep-state säger varför det inte blir någon suspend. */
	sl.suspend_ms = PK_SLEEP_SUSPEND_MS;
	CHECK_STR(cmd(fd, "lab state", NULL), "ok labbläge av");
	CHECK_STR(cmd(fd, "lab on", NULL), "ok labbläge på");
	CHECK(sl.lab);
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm av");
	CHECK_STR(cmd(fd, "sleep-state", NULL),
		  "ok skärm=av frysta=- governor=orörd suspend=av (labbläge) suspends=0 pek=-");
	CHECK_EQ(pk_power_deadline(&S.power), 0);
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm på");
	CHECK_STR(cmd(fd, "lab state", NULL), "ok labbläge på");
	CHECK_STR(cmd(fd, "lab off", NULL), "ok labbläge av");
	CHECK(!sl.lab);
	snprintf(sl.lab_path, sizeof(sl.lab_path), "/finns/inte/labblage");
	CHECK_STR(cmd(fd, "lab on", NULL), "ok labbläge på (sparas inte)");
	S.power.sleep = NULL;
	CHECK_STR(cmd(fd, "lab state", NULL), "fel ingen sömn");

	/* Rotationen: låst i ett läge (skärmen vrids, sparat), auto igen; tap är panelens punkt, vriden
	 * till skärmens. */
	CHECK_STR(cmd(fd, "rotate state", NULL), "fel ingen rotation");
	struct pk_orient o;
	char rpath[160];
	snprintf(rpath, sizeof(rpath), "%s/rotation", tmpdir);
	pk_orient_init(&o, NULL, rpath, NULL);
	S.power.orient = &o;
	CHECK_STR(cmd(fd, "rotate state", NULL), "ok rotation=auto läge=0 skärm=0");
	CHECK_STR(cmd(fd, "rotate 90", NULL), "ok rotation=låst läge=90 skärm=90");
	CHECK(S.comp.rot == 1 && S.comp.w == 1280);
	FILE *rf = fopen(rpath, "r");
	char rbuf[16] = "";
	if (rf) {
		CHECK(fgets(rbuf, sizeof(rbuf), rf) != NULL);
		fclose(rf);
	}
	CHECK(!strcmp(rbuf, "90\n"));
	int rnev = S.nev;
	CHECK_STR(cmd(fd, "tap 700 100", NULL), "ok");
	CHECK(S.nev >= rnev + 2 && S.ev[rnev].type == PK_TOUCH_DOWN && S.ev[rnev].x == 100 && S.ev[rnev].y == 800 - 1 - 700);
	S.nev = nev;
	CHECK_STR(cmd(fd, "tap 1279 10", NULL), "fel utanför skärmen (800x1280)");
	CHECK_STR(cmd(fd, "rotate 180", NULL), "ok rotation=låst läge=180 skärm=180");
	CHECK_STR(cmd(fd, "rotate auto", NULL), "ok rotation=auto läge=180 skärm=180"); /* sensorn tar över därifrån */
	snprintf(o.lock_path, sizeof(o.lock_path), "/finns/inte/rotation");
	CHECK_STR(cmd(fd, "rotate 0", NULL), "ok rotation=låst läge=0 skärm=0 (sparas inte)");
	S.power.orient = NULL;
	unlink(rpath);

	CHECK_STR(cmd(fd, "power long", NULL), "ok meny");
	CHECK_STR(cmd(fd, "power short", NULL), "ok meny stängd");
	CHECK_STR(cmd(fd, "screen", NULL), "ok on");
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm av");
	CHECK_STR(cmd(fd, "power long", NULL), "ok meny"); /* tänder först */
	CHECK_STR(cmd(fd, "screen", NULL), "ok on");
	const struct pk_power *p = &S.power;
	int x = p->rect.x + p->btn[PK_POWER_REBOOT].x + p->btn[PK_POWER_REBOOT].w / 2;
	int y = p->rect.y + p->btn[PK_POWER_REBOOT].y + p->btn[PK_POWER_REBOOT].h / 2;
	char line[64];
	snprintf(line, sizeof(line), "tap %d %d", x, y);
	CHECK_EQ(S.nev, nev);
	CHECK_STR(cmd(fd, line, NULL), "ok");
	CHECK_EQ(S.nev, nev); /* menyn tog trycket */
	pk_loop_once(&S.loop, 0);
	CHECK_EQ(S.execs, 1);
	CHECK(!strcmp(S.exec_cmd, "systemctl reboot"));
	CHECK_STR(cmd(fd, "restart-shell", NULL), "fel ett val i strömmenyn pågår redan");
	CHECK_STR(cmd(fd, "restart-audio", NULL), "fel inget ljud att starta om");
	close(fd);
	rig_close();

	/* restart-shell: svar direkt, menyn visar vad som händer, quit när apparna gått (här inga). */
	if (rig_open())
		return;
	fd = ctl_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm av");
	CHECK_STR(cmd(fd, "restart-shell", NULL), "ok startar om skalet");
	CHECK_STR(cmd(fd, "screen", NULL), "ok on");
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, PK_POWER_SHELL);
	pk_loop_once(&S.loop, 0);
	CHECK_EQ(S.quits, 1);
	CHECK_EQ(S.quit_status, PK_POWER_RESTART_STATUS);
	CHECK_EQ(S.execs, 0);
	close(fd);
	rig_close();

	/* restart-audio: svar direkt, menyn visar vad som händer; en gång i taget. */
	if (rig_open())
		return;
	fd = ctl_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	struct pk_audio audio;
	pk_audio_init(&audio, &audio_ops, NULL, NULL);
	CHECK_STR(cmd(fd, "restart-audio", NULL), "fel inget ljud att starta om");
	S.power.audio = &audio;
	CHECK_STR(cmd(fd, "power short", NULL), "ok skärm av");
	CHECK_STR(cmd(fd, "restart-audio", NULL), "ok startar om ljudet");
	CHECK_STR(cmd(fd, "screen", NULL), "ok on");
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, PK_POWER_AUDIO);
	CHECK(pk_audio_busy(&audio));
	CHECK_STR(cmd(fd, "restart-audio", NULL), "fel ett val i strömmenyn pågår redan");
	CHECK_STR(cmd(fd, "restart-shell", NULL), "fel ett val i strömmenyn pågår redan");
	close(fd);
	rig_close();
}

static int thawed[PK_APP_MAX];
static void fake_thaw(void *data, int app)
{
	(void)data;
	thawed[app]++;
}

/* En klient till väckningssocketen; -1 om den avvisades (svaret i *why). */
static int wake_connect(char *why, size_t len)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv))
		return -1;
	if (pk_ctl_add_wake_client(&S.ctl, sv[0])) {
		ssize_t n = recv(sv[1], why, len - 1, MSG_DONTWAIT);
		why[n > 0 ? n : 0] = 0;
		close(sv[1]);
		return -1;
	}
	return sv[1];
}

/* Pumpa skalet (och skörda barn) tills cond, högst ms. */
#define RUN_UNTIL(cond, ms)                                             \
	do {                                                            \
		uint64_t _end = pk_now_us() + (uint64_t)(ms) * 1000;    \
		while (!(cond) && pk_now_us() < _end) {                 \
			pk_loop_once(&S.loop, 5);                       \
			pk_app_reap(&S.app);                            \
		}                                                       \
	} while (0)

/*
 * wake APPID [hög] (pkpush): appen med push=APPID startas i bakgrunden (visas inte), en som kör
 * tinas; hög tänder skärmen. Väckningssocketen: appanvändaren eller root, och bara wake.
 */
static void test_wake(void)
{
	if (rig_open())
		return;
	char why[600], cwd[256], conf[1024], rep[192];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/wake-app.txt", tmpdir);
	snprintf(conf, sizeof(conf), "Chatt|exec %s/launch_client -c 00ff00 %s|push=org.ex.chatt\nAnnan|annan\n"
		 "Trasig|/finns/inte/alls|push=trasig\n", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 3);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	CHECK(!strcmp(S.app.e[0].push, "org.ex.chatt") && !S.app.e[1].push[0]);

	/* Parsning. */
	struct pk_ctl_cmd c;
	const char *err;
	CHECK_EQ(pk_ctl_parse("wake org.ex.chatt hög", &c, &err), 0);
	CHECK(c.op == PK_CTL_WAKE && c.n[0] == 1 && !strcmp(c.arg, "org.ex.chatt"));
	CHECK_EQ(pk_ctl_parse("wake a", &c, &err), 0);
	CHECK(c.n[0] == 0);
	CHECK_EQ(pk_ctl_parse("wake", &c, &err), -1);
	CHECK_EQ(pk_ctl_parse("wake a låg", &c, &err), -1);
	CHECK_EQ(pk_ctl_parse("wake a hög x", &c, &err), -1);

	/* Andra än appanvändaren och root avvisas; appanvändaren får bara wake. */
	S.ctl.wake_uid = 1000;
	fake_uid = 1001;
	CHECK_EQ(wake_connect(why, sizeof(why)), -1);
	CHECK_STR(why, "fel bara appanvändaren och root");
	fake_uid = 1000;
	CHECK_EQ(ctl_connect(why, sizeof(why)), -1); /* kontrollsocketen: fortfarande bara root */
	int fd = wake_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0) {
		rig_close();
		return;
	}
	CHECK_STR(cmd(fd, "state", NULL), "fel bara wake");
	CHECK_STR(cmd(fd, "wake org.ex.chatt", NULL), "fel ingen väckning");
	struct pk_wake w = { .app = &S.app, .power = &S.power, .thaw = fake_thaw };
	S.ctl.wake = &w;
	CHECK_STR(cmd(fd, "wake okänd.app", NULL), "fel ingen app med push=okänd.app");
	CHECK_STR(cmd(fd, "wake trasig", NULL), "ok startar Trasig"); /* fork går; exec går fel i barnet */
	RUN_UNTIL(!S.app.e[2].pid, 2000);

	/* Skärmen av, inte hög: appen startas i bakgrunden och tinas, skärmen förblir av. */
	pk_power_action(&S.power, PK_POWER_SHORT, pk_now_us());
	pk_loop_once(&S.loop, 0);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK_STR(cmd(fd, "wake org.ex.chatt", NULL), "ok startar Chatt");
	CHECK(S.app.e[0].pid > 0 && S.app.e[0].launching);
	CHECK_EQ(S.app.loading, -1); /* ingen laddare i bakgrunden */
	CHECK_EQ(thawed[0], 1);
	CHECK(!pk_power_screen_on(&S.power));
	/* Den ansluter och mappar, men visas inte: hemmet står kvar. */
	RUN_UNTIL(!S.app.e[0].launching, 3000);
	CHECK(!S.app.e[0].launching && S.app.e[0].client);
	CHECK_EQ(S.app.cur, -1);
	CHECK_EQ(S.app.pending, -1);
	CHECK_EQ(S.app.loading, -1);
	/* Kör redan: bara tinad. Hög: skärmen tänds, det som visas ändras inte. */
	CHECK_STR(cmd(fd, "wake org.ex.chatt hög", NULL), "ok kör Chatt");
	CHECK_EQ(thawed[0], 2);
	CHECK(pk_power_screen_on(&S.power));
	CHECK_EQ(S.app.cur, -1);
	CHECK_STR(cmd(fd, "wake org.ex.chatt hög", NULL), "ok kör Chatt"); /* på redan: förblir på */
	CHECK(pk_power_screen_on(&S.power));
	/* Ett tryck på rutan visar den som vanligt. */
	S.ui.home.on_app(S.ui.home.app_data, 0);
	CHECK_EQ(S.app.cur, 0);
	close(fd);

	/* Root på kontrollsocketen får också väcka. */
	fake_uid = 0;
	fd = ctl_connect(why, sizeof(why));
	CHECK_STR(cmd(fd, "wake org.ex.chatt", NULL), "ok kör Chatt");
	close(fd);

	S.app.close_ms = S.app.term_ms = 200;
	pk_app_close(&S.app, 0);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[0].client, 3000);
	CHECK(!S.app.e[0].pid);
	rig_close();
	unlink(rep);
}

static void on_toast_tap(void *data, int app)
{
	(void)data;
	S.ui.home.on_app(S.ui.home.app_data, app);
}

static int chimes;
static pid_t fake_chime(void *data, int fd)
{
	(void)data;
	(void)fd;
	chimes++;
	return 0; /* inget barn att vänta på */
}

/*
 * notify APP|RUBRIK|TEXT (pknotis): en notis överst och en oläst på rutan; inte för appen som syns,
 * bara räknaren med '|tyst', och med skärmen av väntar notisen. Texten loggas inte. Notisljudet
 * när notisen visas eller väntar (också med skärmen av), inte med '|tyst' eller när appen syns.
 */
static void test_notify(void)
{
	if (rig_open())
		return;
	char why[600], cwd[256], conf[1024], rep[192];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/notify-app.txt", tmpdir);
	snprintf(conf, sizeof(conf), "Chatt|exec %s/launch_client -c 00ff00 %s|push=org.ex.chatt\nPost|post|tyst\n", cwd,
		 rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);

	/* Parsning: de två första '|' delar, styrtecken blir mellanslag. */
	struct pk_ctl_cmd c;
	const char *err;
	CHECK_EQ(pk_ctl_parse("notify Chatt|Anna|Hej | du\tnu", &c, &err), 0);
	CHECK(c.op == PK_CTL_NOTIFY && !strcmp(c.arg, "Chatt") && !strcmp(c.arg + c.n[0], "Anna") &&
	      !strcmp(c.arg + c.n[1], "Hej | du nu"));
	CHECK_EQ(pk_ctl_parse("notify Chatt||", &c, &err), 0);
	CHECK(!c.arg[c.n[0]] && !c.arg[c.n[1]]);
	CHECK_EQ(pk_ctl_parse("notify Chatt|Anna", &c, &err), -1);
	CHECK_STR(err, "notify APP|RUBRIK|TEXT");
	CHECK_EQ(pk_ctl_parse("notify |Anna|x", &c, &err), -1);
	CHECK_EQ(pk_ctl_parse("notify", &c, &err), -1);

	/* Appanvändaren får skicka notify på väckningssocketen. */
	S.ctl.wake_uid = 1000;
	fake_uid = 1000;
	int fd = wake_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0) {
		rig_close();
		return;
	}
	CHECK_STR(cmd(fd, "state", NULL), "fel bara wake, open och notify");
	CHECK_STR(cmd(fd, "notify Chatt|a|b", NULL), "fel ingen väckning");
	struct pk_toast t;
	pk_toast_init(&t, &S.comp, S.ui.font, &S.ui.home.m);
	pk_toast_set_on_tap(&t, on_toast_tap, NULL);
	struct pk_chime ch;
	pk_chime_init(&ch, NULL, logf);
	ch.spawn = fake_chime;
	chimes = 0;
	struct pk_wake w = { .app = &S.app, .power = &S.power, .thaw = fake_thaw, .toast = &t, .chime = &ch };
	S.ctl.wake = &w;
	FILE *ctl_log = S.ctl.log;
	S.ctl.log = logf;

	/* Namnet (också med fel versaler) eller push-id:t; tom rubrik = appens namn. Appen startas inte. */
	CHECK_STR(cmd(fd, "notify Okänd|a|b", NULL), "fel ingen app Okänd");
	CHECK_STR(cmd(fd, "notify chatt|Anna|Hej | du", NULL), "ok visas Chatt");
	CHECK(t.n == 1 && !strcmp(t.item[0].title, "Anna") && !strcmp(t.item[0].text, "Hej | du") && t.item[0].app == 0);
	CHECK(pk_toast_visible(&t) && S.ui.home.tile[0].unread == 1);
	CHECK_EQ(chimes, 1);
	CHECK_STR(cmd(fd, "notify org.ex.chatt||Ny bild", NULL), "ok visas Chatt");
	CHECK(t.n == 2 && !strcmp(t.item[0].title, "Chatt") && S.ui.home.tile[0].unread == 2);
	CHECK_EQ(chimes, 1); /* högst en gång per 2 s */
	ch.last = 0;
	CHECK(!S.app.e[0].pid && !S.app.e[0].launching);
	/* |tyst: bara räknaren. */
	CHECK_STR(cmd(fd, "notify Post|Faktura|hemlig text", NULL), "ok tyst Post");
	CHECK(t.n == 2 && S.ui.home.tile[1].unread == 1);
	CHECK_EQ(chimes, 1);
	/* Kontrollsocketens logg har varken rubrik eller text, och ingen rad om notify. */
	fflush(logf);
	CHECK(!strstr(logtext, "hemlig") && !strstr(logtext, "Hej") && !strstr(logtext, "notify"));
	S.ctl.log = ctl_log;

	/* Tryck på den översta: som rutan (Chatt startas och visas), notisen går, räknaren nollas. */
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 1, 400, t.item_h / 2, 0 };
	CHECK(pk_toast_touch(&t, &ev));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_toast_touch(&t, &ev));
	CHECK(t.n == 1 && S.app.e[0].launching);
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	CHECK_EQ(S.ui.home.tile[0].unread, 0);
	CHECK_EQ(S.ui.home.tile[1].unread, 1);

	/* Appen syns: ingenting. */
	CHECK_STR(cmd(fd, "notify Chatt|X|y", NULL), "ok syns redan Chatt");
	CHECK(t.n == 1 && S.ui.home.tile[0].unread == 0);
	CHECK_EQ(chimes, 1);

	/* Skärmen av: det som syntes tas bort, nya väntar och skärmen tänds inte. Den visade appen
	 * får ingen oläst, men notisen väntar ändå. */
	pk_power_action(&S.power, PK_POWER_SHORT, pk_now_us());
	pk_loop_once(&S.loop, 0);
	CHECK(!pk_power_screen_on(&S.power));
	pk_toast_set_asleep(&t, true, pk_now_us());
	CHECK(t.n == 0);
	CHECK_STR(cmd(fd, "notify Chatt|Sov|z", NULL), "ok väntar Chatt");
	CHECK(!pk_power_screen_on(&S.power) && t.n == 1 && !pk_toast_visible(&t));
	CHECK_EQ(chimes, 2); /* ljudet spelas, skärmen tänds inte */
	CHECK_EQ(S.ui.home.tile[0].unread, 0);
	pk_app_show(&S.app, -1);
	CHECK_STR(cmd(fd, "notify Chatt|Sov|2", NULL), "ok väntar Chatt");
	CHECK_EQ(S.ui.home.tile[0].unread, 1);
	pk_toast_set_asleep(&t, false, pk_now_us());
	CHECK(pk_toast_visible(&t) && t.n == 2);
	close(fd);

	/* Root på kontrollsocketen får också. */
	fake_uid = 0;
	fd = ctl_connect(why, sizeof(why));
	CHECK_STR(cmd(fd, "notify Post|r|t", NULL), "ok tyst Post");
	CHECK_EQ(S.ui.home.tile[1].unread, 2);
	close(fd);

	S.app.close_ms = S.app.term_ms = 200;
	pk_app_close(&S.app, 0);
	RUN_UNTIL(!S.app.e[0].pid && !S.app.e[0].client, 3000);
	CHECK(!S.app.e[0].pid);
	pk_toast_finish(&t);
	rig_close();
	unlink(rep);
}

/* Som cmd, men barnen skördas medan svaret väntas (som SIGCHLD i main). */
static const char *cmd_reap(int fd, const char *line)
{
	static char buf[PK_CTL_REPLY_MAX + 1];
	buf[0] = 0;
	if (send(fd, line, strlen(line), MSG_NOSIGNAL) < 0)
		return "(send)";
	struct pollfd p = { fd, POLLIN, 0 };
	RUN_UNTIL(poll(&p, 1, 0) > 0, 5000);
	ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
	buf[n > 0 ? n : 0] = 0;
	return n > 0 ? buf : "(inget svar)";
}

/* close NAMN: som × i raden, svaret när appen är borta eller när tiden är ute. */
static void test_close(void)
{
	if (rig_open())
		return;
	char why[600], cwd[256], conf[1024], rep[2][192];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep[0], sizeof(rep[0]), "%s/lyder.txt", tmpdir);
	snprintf(rep[1], sizeof(rep[1]), "%s/envis.txt", tmpdir);
	snprintf(conf, sizeof(conf), "Lyder|exec %s/launch_client %s\nEnvis|exec %s/launch_client -i -t %s\n", cwd, rep[0],
		 cwd, rep[1]);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);
	struct pk_ctl_cmd c;
	const char *err;
	CHECK_EQ(pk_ctl_parse("close Musik spelare", &c, &err), 0);
	CHECK(c.op == PK_CTL_CLOSE && !strcmp(c.arg, "Musik spelare"));
	CHECK_EQ(pk_ctl_parse("close", &c, &err), -1);
	CHECK_STR(err, "close NAMN");

	fake_uid = 0;
	int fd = ctl_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0) {
		rig_close();
		return;
	}
	CHECK_STR(cmd_reap(fd, "close Finns-inte"), "fel ingen app heter 'Finns-inte'");
	CHECK_STR(cmd_reap(fd, "close Lyder"), "ok Lyder kör inte");

	/* En som lyder close: svaret när processen är skördad, och rutan är av. */
	CHECK_STR(cmd(fd, "show Lyder", NULL), "ok startar Lyder");
	RUN_UNTIL(S.app.cur == 0, 3000);
	CHECK_EQ(S.app.cur, 0);
	CHECK_STR(cmd_reap(fd, "close lyder"), "ok stängd Lyder");
	CHECK(!S.app.e[0].pid && !S.app.e[0].client && !S.app.e[0].closing);
	CHECK_EQ(S.app.cur, -1);

	/* En som struntar i close och SIGTERM: SIGKILL, sedan svaret. */
	S.app.close_ms = S.app.term_ms = 200;
	CHECK_STR(cmd(fd, "show Envis", NULL), "ok startar Envis");
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_STR(cmd_reap(fd, "close Envis"), "ok stängd Envis");
	CHECK(!S.app.e[1].pid && !S.app.e[1].client);

	/* Tiden ute innan signalerna hunnit fram: fel, och appen stängs ändå. */
	S.app.close_ms = 1000;
	S.ctl.close_ms = 300;
	CHECK_STR(cmd(fd, "show Envis", NULL), "ok startar Envis");
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_STR(cmd_reap(fd, "close Envis"), "fel Envis har inte stängt på 0.3 s");
	CHECK(S.app.e[1].closing);
	RUN_UNTIL(!S.app.e[1].pid, 3000);
	CHECK(!S.app.e[1].pid);
	close(fd);
	rig_close();
	unlink(rep[0]);
	unlink(rep[1]);
}

/* Rapporten från launch_client innehåller needle. */
static bool rep_has(const char *path, const char *needle)
{
	size_t len;
	unsigned char *b = slurp(path, &len);
	return b && memmem(b, len, needle, strlen(needle));
}

/* open URL (pkopen): länken till appen med '|länk', från appanvändaren på väckningssocketen. */
static void test_open(void)
{
	if (rig_open())
		return;
	char why[600], cwd[256], conf[1024], rep[192];
	if (!getcwd(cwd, sizeof(cwd)))
		strcpy(cwd, ".");
	snprintf(rep, sizeof(rep), "%s/webb.txt", tmpdir);
	snprintf(conf, sizeof(conf), "Annan|annan\nWebb|exec %s/launch_client -c 00ff00 %s %%u|länk\n", cwd, rep);
	struct pk_applist l = { .n = 0 };
	CHECK_EQ(pk_applist_parse(&l, "Annan|annan\n", "test", stderr), 1);
	CHECK_EQ(pk_app_set_apps(&S.app, &l, "phablet"), 0);

	/* Parsning: hela resten av raden, en länk enligt pk_applist_url_ok. */
	struct pk_ctl_cmd c;
	const char *err;
	CHECK_EQ(pk_ctl_parse("open https://a.se/?q=1&r='x'", &c, &err), 0);
	CHECK(c.op == PK_CTL_OPEN && !strcmp(c.arg, "https://a.se/?q=1&r='x'"));
	CHECK_EQ(pk_ctl_parse("open", &c, &err), -1);
	CHECK_STR(err, "open URL");
	CHECK_EQ(pk_ctl_parse("open a b", &c, &err), -1);
	CHECK_EQ(pk_ctl_parse("open --kiosk", &c, &err), -1);

	/* Appanvändaren får skicka open på väckningssocketen, men inget annat än wake och open. */
	S.ctl.wake_uid = 1000;
	fake_uid = 1000;
	int fd = wake_connect(why, sizeof(why));
	CHECK(fd >= 0);
	if (fd < 0) {
		rig_close();
		return;
	}
	CHECK_STR(cmd(fd, "state", NULL), "fel bara wake, open och notify");
	CHECK_STR(cmd(fd, "open https://a.se", NULL), "fel ingen väckning");
	memset(thawed, 0, sizeof(thawed));
	struct pk_wake w = { .app = &S.app, .power = &S.power, .thaw = fake_thaw };
	S.ctl.wake = &w;
	CHECK_STR(cmd(fd, "open https://a.se", NULL), "fel ingen app med |länk");

	/* Inte igång, skärmen av: skärmen tänds, appen startas med länken och laddaren visas. */
	l.n = 0;
	CHECK_EQ(pk_applist_parse(&l, conf, "test", stderr), 2);
	pk_app_update_apps(&S.app, &l);
	CHECK(S.app.e[1].link && !S.app.e[0].link);
	pk_power_action(&S.power, PK_POWER_SHORT, pk_now_us());
	pk_loop_once(&S.loop, 0);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK_STR(cmd(fd, "open https://a.se/?q=1&r='x'", NULL), "ok startar Webb");
	CHECK(pk_power_screen_on(&S.power));
	CHECK(S.app.e[1].pid > 0 && S.app.e[1].launching);
	CHECK_EQ(S.app.loading, 1);
	CHECK_EQ(thawed[1], 1);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(rep_has(rep, "arg https://a.se/?q=1&r='x'\n"));

	/* Kör: stängs (close), och startas med den nya länken när den gått; visas igen. */
	pid_t first = S.app.e[1].pid;
	CHECK_STR(cmd(fd, "open http://b.se/sida", NULL), "ok startar om Webb");
	CHECK(S.app.e[1].closing);
	RUN_UNTIL(S.app.e[1].pid && S.app.e[1].pid != first, 3000);
	CHECK(S.app.e[1].pid && S.app.e[1].pid != first);
	CHECK(!S.app.e[1].open_url[0]);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK_EQ(S.app.cur, 1);
	CHECK(rep_has(rep, "arg http://b.se/sida\n"));
	close(fd);

	/* Root på kontrollsocketen får också öppna. Ett tryck på rutan efteråt startar utan länk. */
	fake_uid = 0;
	fd = ctl_connect(why, sizeof(why));
	CHECK_STR(cmd(fd, "open http://c.se", NULL), "ok startar om Webb");
	RUN_UNTIL(S.app.cur == 1 && rep_has(rep, "arg http://c.se\n"), 3000);
	CHECK(rep_has(rep, "arg http://c.se\n"));
	close(fd);
	S.app.close_ms = S.app.term_ms = 200;
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].pid && !S.app.e[1].client, 3000);
	S.ui.home.on_app(S.ui.home.app_data, 1);
	RUN_UNTIL(S.app.cur == 1, 3000);
	CHECK(!rep_has(rep, "arg "));
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].pid && !S.app.e[1].client, 3000);
	CHECK(!S.app.e[1].pid);
	rig_close();
	unlink(rep);
}

/* Den riktiga socketen: katalog 0700, socket 0600, SO_PEERCRED. Hoppas över om sandlådan inte
 * låter oss binda en socket i filsystemet. */
static void test_listen(void)
{
	if (rig_open())
		return;
	char dir[192], path[300];
	snprintf(dir, sizeof(dir), "%s/run", tmpdir);
	snprintf(path, sizeof(path), "%s/ctl", dir);
	CHECK_EQ(pk_ctl_listen(&S.ctl, "relativ/ctl"), -1);
	CHECK_EQ(mkdir(dir, 0755), 0); /* finns redan med fel rättigheter: blir 0700 */
	if (pk_ctl_listen(&S.ctl, path)) {
		printf("test_listen: kunde inte binda %s (sandlåda?), hoppar över\n", path);
		rig_close();
		return;
	}
	struct stat st;
	CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);
	CHECK(stat(path, &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0600);

	/* Riktig SO_PEERCRED: vi är inte root i testet, så standardkontrollen avvisar oss. */
	S.ctl.peer_uid = real_peer_uid;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%.*s", (int)sizeof(a.sun_path) - 1, path);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	CHECK_EQ(connect(fd, (struct sockaddr *)&a, sizeof(a)), 0);
	const char *r = cmd(fd, "state", NULL);
	if (geteuid() == 0)
		CHECK_STR(r, "ok vol=");
	else
		CHECK_STR(r, "fel bara root");
	close(fd);

	/* Med falsk uid 0: kommandon, och shot utan FIL hamnar bredvid socketen. */
	S.ctl.peer_uid = fake_peer_uid;
	fake_uid = 0;
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	CHECK_EQ(connect(fd, (struct sockaddr *)&a, sizeof(a)), 0);
	CHECK_STR(cmd(fd, "state", NULL), "ok vol=ingen");
	char want[400];
	snprintf(want, sizeof(want), "ok %s/shot.png 800x1280", dir);
	CHECK(!strcmp(cmd(fd, "shot", NULL), want));
	waitpid(S.ctl.last_shot, NULL, 0);
	close(fd);
	snprintf(want, sizeof(want), "%s/shot.png", dir);
	CHECK(access(want, R_OK) == 0);
	unlink(want);

	/* Väckningssocketen: vår (appanvändaren), 0600; vi släpps in med riktig SO_PEERCRED men får
	 * bara skicka wake. En gammal socket tas bort. */
	char wpath[300];
	snprintf(wpath, sizeof(wpath), "%s/wake.sock", tmpdir);
	CHECK_EQ(pk_ctl_listen_wake(&S.ctl, "relativ.sock", geteuid()), -1);
	CHECK_EQ(pk_ctl_listen_wake(&S.ctl, wpath, geteuid()), 0);
	CHECK(stat(wpath, &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0600 && st.st_uid == geteuid());
	S.ctl.peer_uid = real_peer_uid;
	snprintf(a.sun_path, sizeof(a.sun_path), "%.*s", (int)sizeof(a.sun_path) - 1, wpath);
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	CHECK_EQ(connect(fd, (struct sockaddr *)&a, sizeof(a)), 0);
	CHECK_STR(cmd(fd, "state", NULL), "fel bara wake");
	CHECK_STR(cmd(fd, "wake x", NULL), "fel ingen väckning");
	close(fd);
	S.ctl.peer_uid = fake_peer_uid;

	/* En gammal socket från ett skal som dog tas bort; finish tar bort den nya. */
	pk_ctl_finish(&S.ctl);
	CHECK(access(path, F_OK) != 0);
	CHECK(access(wpath, F_OK) != 0);
	rmdir(dir);
	pk_ctl_init(&S.ctl, &S.loop, &S.app, NULL, on_touch, NULL, NULL);
	rig_close();
}

int main(void)
{
	const char *t = getenv("TMPDIR");
	snprintf(tmpdir, sizeof(tmpdir), "%s/pk-ctl-XXXXXX", t && strlen(t) < 60 ? t : "/tmp");
	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 1;
	}
	char rt[160];
	snprintf(rt, sizeof(rt), "%s", tmpdir);
	setenv("XDG_RUNTIME_DIR", rt, 1);
	signal(SIGPIPE, SIG_IGN);
	test_parse();
	test_shell();
	test_power();
	test_wake();
	test_notify();
	test_close();
	test_open();
	test_listen();
	char p[256];
	snprintf(p, sizeof(p), "%s/skärm.png", tmpdir);
	unlink(p);
	snprintf(p, sizeof(p), "%s/skärm.ppm", tmpdir);
	unlink(p);
	rmdir(tmpdir);
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller (kontrollsocket)\n", checks);
	return 0;
}
