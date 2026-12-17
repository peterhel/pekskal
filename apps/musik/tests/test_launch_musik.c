/*
 * pkmusik startad som skalet gör det: en applista 'Musik|exec …/pkmusik …', tryck på rutan i
 * headless (wl_app/wl_launch, WAYLAND_SOCKET). Appen startar dold och visas när den mappat.
 * Krav: den visas inom 2 s; Hem och ett andra tryck på rutan visar den igen (stänger inte).
 * pkspelare är ett skript som startar långsamt (sover) och aldrig lyssnar: pkmusik startar det
 * (med riktiga unix-socketar; i en sandlåda går socketen inte att skapa och inget startas) och
 * ska ändå visas direkt. En andra Musik med spelare_start = nej i konfigen startar den aldrig.
 * argv[1] = pkmusik (absolut sökväg eller relativ till katalogen testet körs i).
 * MUSIK_TRACE=client skriver pkmusiks Wayland-protokoll (WAYLAND_DEBUG) på stderr.
 */
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "applist.h"
#include "display.h"
#include "loop.h"
#include "surface.h"
#include "timelog.h"
#include "ui_shell.h"
#include "wl_app.h"
#include "wl_server.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#define SCREEN_W 800
#define SCREEN_H 1280

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static struct {
	struct pk_display *disp;
	struct pk_comp comp;
	struct pk_loop loop;
	struct pk_wl *wl;
	struct pk_ui ui;
	struct pk_app app;
	int flips;
} S;

static void prepare(void *data)
{
	(void)data;
	if (pk_comp_has_damage(&S.comp) && !pk_display_flip_pending(S.disp)) {
		pk_comp_paint(&S.comp, pk_display_back(S.disp));
		pk_display_flip(S.disp);
	}
	pk_wl_flush(S.wl);
}

static void flipped(void *data, uint64_t t)
{
	(void)data;
	S.flips++;
	pk_wl_flip_done(S.wl, t);
}

static void on_wl(void *data, int fd, short revents)
{
	(void)data, (void)fd, (void)revents;
	pk_wl_dispatch(S.wl);
}

#define RUN_UNTIL(cond, ms)                                           \
	do {                                                          \
		uint64_t _end = pk_now_us() + (uint64_t)(ms) * 1000;  \
		while (!(cond) && pk_now_us() < _end) {               \
			pk_loop_once(&S.loop, 10);                    \
			pk_app_reap(&S.app);                          \
		}                                                     \
	} while (0)

static void run(int ms)
{
	RUN_UNTIL(false, ms);
}

static uint32_t px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

static void tap_at(int x, int y)
{
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, x, y, pk_now_us() };
	pk_app_touch(&S.app, &ev);
	ev.type = PK_TOUCH_UP;
	pk_app_touch(&S.app, &ev);
}

static void tap_tile(int i)
{
	struct pk_rect t = S.ui.home.tile[i].r;
	tap_at(t.x + t.w / 2, t.y + t.h / 2);
}

int main(int argc, char **argv)
{
	char bin[PATH_MAX];
	if (!realpath(argc > 1 ? argv[1] : "../pkmusik", bin))
		return 2;
	char tmp[256], conf[300], conf_nej[300], line[1500];
	const char *t = getenv("TMPDIR");
	snprintf(tmp, sizeof(tmp), "%s/pkmusik-launch-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmp))
		return 2;
	snprintf(conf, sizeof(conf), "%s/musik.conf", tmp);
	FILE *f = fopen(conf, "w");
	fchmod(fileno(f), 0600);
	fprintf(f, "music_dir = %s\n", tmp);
	fclose(f);
	snprintf(conf_nej, sizeof(conf_nej), "%s/musik-nej.conf", tmp);
	f = fopen(conf_nej, "w");
	fchmod(fileno(f), 0600);
	fprintf(f, "music_dir = %s\nspelare_start = nej\n", tmp);
	fclose(f);
	/* Som skalet: utan XDG_RUNTIME_DIR finns ingen socket, bara app-rutans WAYLAND_SOCKET. */
	setenv("XDG_RUNTIME_DIR", tmp, 1);

	struct pk_metrics m = { SCREEN_W, SCREEN_H, 107, 172 };
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, flipped, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	CHECK(pk_ui_init(&S.ui, &S.comp, &m, FONT) == 0);
	S.wl = pk_wl_create(&S.comp, S.disp, m.w_mm, m.h_mm);
	if (!S.wl)
		return 2;
	CHECK(pk_app_init(&S.app, &S.ui, S.wl, NULL) == 0);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), on_wl, NULL);
	sigset_t chld, old;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, &old);

	/* En långsam pkspelare som aldrig lyssnar (se test_overlev för en riktig). Sökvägarna via
	 * miljön (sh -c i appen ser den): raden får inte bli för lång. */
	char nosock[300], slow[300], marker[320];
	snprintf(nosock, sizeof(nosock), "%s/pkspelare", tmp);
	snprintf(slow, sizeof(slow), "%s/seg-pkspelare", tmp);
	snprintf(marker, sizeof(marker), "%s.startad", slow);
	f = fopen(slow, "w");
	fprintf(f, "#!/bin/sh\ntouch \"$0.startad\"\nsleep 2\n");
	fclose(f);
	chmod(slow, 0700);
	setenv("MUSIK_BIN", bin, 1);
	setenv("MUSIK_CONF", conf, 1);
	setenv("MUSIK_SOCK", nosock, 1);
	setenv("MUSIK_SPELARE", slow, 1);
	setenv("MUSIK_CONF_NEJ", conf_nej, 1);
	snprintf(line, sizeof(line),
		 "Musik|WAYLAND_DEBUG=$MUSIK_TRACE exec \"$MUSIK_BIN\" --conf \"$MUSIK_CONF\" --font %s "
		 "--socket \"$MUSIK_SOCK\" --spelare \"$MUSIK_SPELARE\" --ao null\n"
		 "Musik nej|exec \"$MUSIK_BIN\" --conf \"$MUSIK_CONF_NEJ\" --font %s "
		 "--socket \"$MUSIK_SOCK\" --spelare \"$MUSIK_SPELARE\" --ao null\n", FONT, FONT);
	struct pk_applist l = { .n = 0 };
	CHECK(pk_applist_parse(&l, line, "test", stderr) == 2);
	CHECK(pk_app_set_apps(&S.app, &l, "phablet") == 0);
	run(50);
	struct pk_rect area = pk_ui_app_area(&S.ui);
	/* pkmusiks rubrikrad (höger kant) och spelare (nedre kant) i appytan. */
	int hx = area.x + area.w - 5, hy = area.y + 5, py = area.y + area.h - 5;

	tap_tile(0);
	pid_t pid = S.app.e[0].pid;
	CHECK(pid > 0);
	RUN_UNTIL(S.app.cur == 0, 2000);
	CHECK(S.app.cur == 0);
	int f0 = S.flips;
	RUN_UNTIL(S.flips >= f0 + 2, 1000);
	CHECK(px(hx, hy) == 0x262626);
	CHECK(px(hx, py) == 0x1e2a30);
	pk_fb_write_ppm(pk_display_front(S.disp), "launch_visad.ppm");

	/* Hem, och tryck på rutan igen: samma process visas, inget stängs. */
	for (int i = 0; i < 3; i++) {
		/* Hem: Windows-knappen visar raden, andra trycket går Hem (textraden är dold i appar). */
		pk_app_meta(&S.app, pk_now_us());
		pk_app_meta(&S.app, pk_now_us());
		CHECK(S.app.cur == -1);
		run(i ? 30 : 300);
		tap_tile(0);
		CHECK(S.app.cur == 0);
		f0 = S.flips;
		RUN_UNTIL(S.flips >= f0 + 2, 1000);
		CHECK(S.app.e[0].pid == pid);
		CHECK(px(hx, hy) == 0x262626);
		CHECK(px(hx, py) == 0x1e2a30);
	}
	run(500);
	CHECK(S.app.e[0].pid == pid); /* lever kvar */
	CHECK(px(hx, hy) == 0x262626);

	int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (probe >= 0) {
		close(probe);
		CHECK(access(marker, F_OK) == 0); /* pkmusik startade den långsamma pkspelare */
	} else {
		printf("test_launch_musik: unix-socketar går inte att skapa (sandlåda?): pkspelare startas inte\n");
	}

	/* × stänger: pkmusik lyder xdg_toplevel.close. */
	pk_app_close(&S.app, 0);
	RUN_UNTIL(!S.app.e[0].pid, 3000);
	CHECK(S.app.e[0].pid == 0);

	/* spelare_start = nej: visas, försöker ansluta, men startar aldrig pkspelare. */
	unlink(marker);
	tap_tile(1);
	RUN_UNTIL(S.app.cur == 1, 2000);
	CHECK(S.app.cur == 1);
	run(1000);
	CHECK(S.app.e[1].pid > 0);
	CHECK(access(marker, F_OK) != 0);
	pk_app_close(&S.app, 1);
	RUN_UNTIL(!S.app.e[1].pid, 3000);
	CHECK(S.app.e[1].pid == 0);

	pk_app_finish(&S.app);
	pk_wl_destroy(S.wl);
	pk_ui_finish(&S.ui);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	sigprocmask(SIG_SETMASK, &old, NULL);
	snprintf(line, sizeof(line), "rm -rf '%s'", tmp);
	if (system(line))
		fprintf(stderr, "kunde inte ta bort %s\n", tmp);
	printf("test_launch_musik: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
