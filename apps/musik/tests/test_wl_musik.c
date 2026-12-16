/*
 * pkmusik mot skalets egen Wayland-server, headless: servern i den här processen, appen som en
 * egen process via WAYLAND_SOCKET (socketpair, ingen socket i filsystemet). Kollar att fönstret
 * syns, att tryck byter vy, att drag inte är tryck, att appen inte ritar eller drar CPU i vila,
 * och skriver appens RSS. Skärmen dumpas som PPM i build/.
 * argv[1] = pkmusik. Med MUSIK_MP3=fil spelas den också (mpv, ao=null): tidslinjen ska då
 * uppdateras en gång i sekunden och inte oftare. Med MUSIK_JF_URL=http://... (en server som
 * svarar med ett album-svar) hämtas Jellyfin-albumen via curl.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "display.h"
#include "loop.h"
#include "surface.h"
#include "touch.h"
#include "wl_server.h"

#define MU_CTRL_MM 13.0 /* som i ui.h */
#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#define SCREEN_W 800
#define SCREEN_H 1280
#define W_MM 107
#define H_MM 172
static const struct pk_rect app = { 0, 40, 800, 840 };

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
	int commits, flips;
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

static void on_map(void *data, struct wl_client *c, bool mapped)
{
	(void)data, (void)c, (void)mapped;
	pk_surface_set_visible(&S.comp, PK_SURF_APP, pk_wl_mapped(S.wl));
}

static void on_commit(void *data, uint64_t t)
{
	(void)data, (void)t;
	S.commits++;
}

/* Som wl_app.c när en app visas eller man går Hem: visa klienten och appytan ihop. */
static void show(struct wl_client *c)
{
	pk_wl_show(S.wl, c);
	pk_surface_set_visible(&S.comp, PK_SURF_APP, c != NULL);
}

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void pump(int ms)
{
	for (long end = now_ms() + ms; now_ms() < end;)
		pk_loop_once(&S.loop, 20);
}

/* Pumpa tills cond (högst ms). */
#define PUMP_UNTIL(cond, ms)                                              \
	do {                                                              \
		for (long _end = now_ms() + (ms); !(cond) && now_ms() < _end;) \
			pk_loop_once(&S.loop, 20);                        \
	} while (0)

static uint32_t px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

/* Kontrollsumma över en rektangel i appytan (ytans koordinater). */
static unsigned long sum(int y, int h)
{
	unsigned long s = 0;
	for (int yy = app.y + y; yy < app.y + y + h; yy++)
		for (int x = 0; x < app.w; x++)
			s = s * 31 + px(x, yy);
	return s;
}

static void touch(enum pk_touch_type type, int x, int y)
{
	struct pk_touch_event ev = { type, 0, app.x + x, app.y + y, 0 };
	pk_wl_touch(S.wl, &ev);
}

static void tap(int x, int y)
{
	touch(PK_TOUCH_DOWN, x, y);
	touch(PK_TOUCH_UP, x, y);
}

static int mm_x(double mm) { return (int)(mm * SCREEN_W / W_MM + 0.5); }
static int mm_y(double mm) { return (int)(mm * SCREEN_H / H_MM + 0.5); }

static long cpu_ticks(pid_t pid)
{
	char path[64], buf[1024];
	snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	char *p = strrchr(buf, ')');
	long ut = 0, st = 0;
	/* Efter ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime */
	if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &ut, &st) != 2)
		return -1;
	return ut + st;
}

static long rss_kb(pid_t pid)
{
	char path[64], line[128];
	snprintf(path, sizeof(path), "/proc/%d/status", pid);
	FILE *f = fopen(path, "r");
	long kb = -1;
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "VmRSS: %ld", &kb) == 1)
			break;
	if (f)
		fclose(f);
	return kb;
}

int main(int argc, char **argv)
{
	const char *bin = argc > 1 ? argv[1] : "../pkmusik";
	char tmp[256], conf[300], musik[300], p[400];
	const char *t = getenv("TMPDIR");
	snprintf(tmp, sizeof(tmp), "%s/pkmusik-wl-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmp))
		return 2;
	snprintf(musik, sizeof(musik), "%s/Musik", tmp);
	mkdir(musik, 0755);
	for (int i = 0; i < 3; i++) {
		snprintf(p, sizeof(p), "%s/Album %d", musik, i);
		mkdir(p, 0755);
	}
	if (getenv("MUSIK_MP3") && *getenv("MUSIK_MP3")) {
		snprintf(p, sizeof(p), "%s/Album 0/01 Ton.mp3", musik);
		if (symlink(getenv("MUSIK_MP3"), p))
			return 2;
	}
	snprintf(conf, sizeof(conf), "%s/musik.conf", tmp);
	FILE *f = fopen(conf, "w");
	fchmod(fileno(f), 0600);
	fprintf(f, "music_dir = %s\nradio = P1|http://127.0.0.1:9/p1\n", musik);
	const char *jf = getenv("MUSIK_JF_URL");
	if (jf && *jf)
		fprintf(f, "jellyfin_url = %s\njellyfin_user_id = u\njellyfin_token = t\n", jf);
	fclose(f);

	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, flipped, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	pk_surface_alloc(&S.comp, PK_SURF_BG, 0, 0, SCREEN_W, SCREEN_H);
	pk_surface_set_visible(&S.comp, PK_SURF_BG, true);
	pk_surface_alloc(&S.comp, PK_SURF_APP, app.x, app.y, app.w, app.h);
	S.wl = pk_wl_create(&S.comp, S.disp, W_MM, H_MM);
	if (!S.wl)
		return 2;
	pk_wl_set_map_cb(S.wl, on_map, NULL);
	pk_wl_set_commit_cb(S.wl, on_commit, NULL);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), on_wl, NULL);

	char errlog[300];
	snprintf(errlog, sizeof(errlog), "%s/stderr.log", tmp);
	int sv[2];
	struct wl_client *wc;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) || !(wc = pk_wl_add_client_fd(S.wl, sv[0])))
		return 2;
	pk_wl_show(S.wl, wc); /* som skalet när appen startas: den visas i appytan */
	pid_t pid = fork();
	if (pid == 0) {
		char fd[16];
		snprintf(fd, sizeof(fd), "%d", sv[1]);
		fcntl(sv[1], F_SETFD, 0);
		setenv("WAYLAND_SOCKET", fd, 1);
		int err = open(errlog, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (err >= 0)
			dup2(err, 2);
		execl(bin, bin, "--conf", conf, "--font", FONT, "--ao", "null", (char *)NULL);
		_exit(127);
	}
	close(sv[1]);

	PUMP_UNTIL(pk_wl_mapped(S.wl), 5000);
	CHECK(pk_wl_mapped(S.wl));
	pump(200);
	int head = mm_y(11), row = mm_y(11);
	/* Rubrikrad, lista, spelare i sina färger. */
	CHECK(px(SCREEN_W - 5, app.y + 5) == 0x262626);
	CHECK(px(SCREEN_W - 5, app.y + head + 3 * row + 10) == 0x161616);
	CHECK(px(SCREEN_W - 5, app.y + app.h - 5) == 0x1e2a30);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_kallor.ppm");
	unsigned long sources = sum(0, head + 3 * row);
	/* Spelarens inforad när inget spelas ("Inget spelas"). */
	int info_y = app.h - mm_y(MU_CTRL_MM) - mm_y(10), info_h = mm_y(10);
	unsigned long idle_info = sum(info_y, info_h);

	/* Vila: ingen ny bild och (nästan) ingen CPU på en sekund. */
	int c0 = S.commits;
	long cpu0 = cpu_ticks(pid);
	pump(1000);
	CHECK(S.commits == c0);
	CHECK(cpu_ticks(pid) - cpu0 <= 1);
	printf("pkmusik RSS i vila (Wayland, 800x840): %ld kB\n", rss_kb(pid));

	/* Hem och tillbaka: skalet släpper den dolda appens bild och skickar configure när den
	 * visas igen; pkmusik ska då rita hela fönstret på nytt (inom 2 flippar). */
	show(NULL);
	pump(300);
	CHECK(!pk_wl_mapped(S.wl));
	CHECK(px(SCREEN_W - 5, app.y + 5) != 0x262626); /* hemmet syns, inte appen */
	show(wc);
	int f0 = S.flips;
	PUMP_UNTIL(S.flips >= f0 + 2, 2000);
	CHECK(S.flips >= f0 + 2);
	CHECK(px(SCREEN_W - 5, app.y + 5) == 0x262626);
	CHECK(px(SCREEN_W - 5, app.y + app.h - 5) == 0x1e2a30);
	CHECK(sum(0, head + 3 * row) == sources);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_tillbaka.ppm");
	/* Två gånger till, utan paus emellan. */
	for (int i = 0; i < 2; i++) {
		show(NULL);
		pump(50);
		show(wc);
		f0 = S.flips;
		PUMP_UNTIL(S.flips >= f0 + 2, 2000);
		CHECK(sum(0, head + 3 * row) == sources);
	}

	/* Drag på raden "Lokalt" (5 mm): ingen vy byts. */
	int lokalt_y = head + row + row / 2;
	touch(PK_TOUCH_DOWN, 200, lokalt_y);
	touch(PK_TOUCH_MOTION, 200, lokalt_y + mm_y(5));
	touch(PK_TOUCH_UP, 200, lokalt_y + mm_y(5));
	pump(300);
	CHECK(sum(0, head + 3 * row) == sources);

	/* Tryck på "Lokalt" (litet darr, under 3 mm): albumen. */
	c0 = S.commits;
	touch(PK_TOUCH_DOWN, 200, lokalt_y);
	touch(PK_TOUCH_MOTION, 205, lokalt_y + mm_y(1));
	touch(PK_TOUCH_UP, 205, lokalt_y + mm_y(1));
	PUMP_UNTIL(S.commits > c0, 2000);
	pump(100);
	CHECK(S.commits == c0 + 1);
	CHECK(sum(0, head + 3 * row) != sources);
	/* Spelaren rördes inte. */
	CHECK(px(SCREEN_W - 5, app.y + app.h - 5) == 0x1e2a30);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_lokalt.ppm");

	if (jf && *jf) {
		/* Jellyfin (från källorna): "Laddar …" och sedan albumen via curl. */
		tap(mm_x(8), mm_y(5));
		pump(300);
		tap(200, head + row / 2);
		pump(1500);
		pk_fb_write_ppm(pk_display_front(S.disp), "wl_jellyfin.ppm");
		CHECK(sum(0, head + 3 * row) != sources);
		tap(mm_x(8), mm_y(5));
		pump(300);
		tap(200, lokalt_y); /* tillbaka i Lokalt, som resten väntar sig */
		pump(300);
	}

	const char *mp3 = getenv("MUSIK_MP3");
	if (mp3 && *mp3) {
		/* Album 0 → spåret → spela. Sedan en bild per sekund (tidslinjen), inte fler. */
		tap(200, head + row / 2);
		pump(300);
		c0 = S.commits;
		tap(200, head + row / 2);
		PUMP_UNTIL(px(app.w / 2, app.y + app.h - mm_y(MU_CTRL_MM) / 2) == 0x4fc3f7, 3000);
		pump(500);
		c0 = S.commits;
		pump(3000);
		int n = S.commits - c0;
		printf("pkmusik under uppspelning: %d bilder på 3 s, RSS %ld kB\n", n, rss_kb(pid));
		CHECK(n >= 2 && n <= 4);
		pk_fb_write_ppm(pk_display_front(S.disp), "wl_spelar.ppm");
		/* Dold medan den spelar: tidslinjens bilder hålls av servern (bufferten upptagen).
		 * Tillbaka: hela fönstret ritas när bufferten släpps, inom 2 flippar. */
		show(NULL);
		pump(2500);
		show(wc);
		int f1 = S.flips;
		PUMP_UNTIL(S.flips >= f1 + 2, 2000);
		CHECK(px(app.w / 2 - mm_x(1.2), app.y + app.h - mm_y(MU_CTRL_MM) / 2) == 0x4fc3f7); /* paus: vänstra strecket */
		CHECK(px(SCREEN_W - 5, app.y + 5) == 0x262626);
		pk_fb_write_ppm(pk_display_front(S.disp), "wl_spelar_tillbaka.ppm");
		/* Paus: timern stannar. */
		tap(app.w / 2, app.h - mm_y(MU_CTRL_MM) / 2);
		pump(500);
		c0 = S.commits;
		pump(1500);
		CHECK(S.commits == c0);
		tap(mm_x(8), mm_y(5));
		pump(300);
	}

	/* Tillbaka: samma bild som från början. */
	tap(mm_x(8), mm_y(5));
	pump(300);
	CHECK(sum(0, head + 3 * row) == sources);

	/* Radio mot en port som vägrar (riktig mpv, ao=null): felet syns på spelarens rad, står
	 * där i MU_ERROR_HOLD_S och loggas utan adress. */
	tap(200, head + 2 * row + row / 2);
	pump(300);
	tap(200, head + row / 2);
	char log[4096] = "";
	for (long end = now_ms() + 5000; !strstr(log, "kunde inte spela") && now_ms() < end;) {
		pump(100);
		FILE *lf = fopen(errlog, "r");
		size_t n = lf ? fread(log, 1, sizeof(log) - 1, lf) : 0;
		log[n] = 0;
		if (lf)
			fclose(lf);
	}
	pump(200);
	printf("pkmusik stderr: %s", log);
	CHECK(strstr(log, "pkmusik: kunde inte spela \"P1\": ") != NULL);
	CHECK(strstr(log, "127.0.0.1") == NULL);
	CHECK(sum(info_y, info_h) != idle_info); /* felet står på raden */
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_spelfel.ppm");
	pump(2500);
	CHECK(sum(info_y, info_h) != idle_info); /* fortfarande efter 2,5 s */
	pump(3500);
	CHECK(sum(info_y, info_h) == idle_info); /* borta efter 5 s: inget spelar */
	tap(mm_x(8), mm_y(5));
	pump(300);
	CHECK(sum(0, head + 3 * row) == sources);

	kill(pid, SIGTERM);
	int st;
	waitpid(pid, &st, 0);
	CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM); /* den levde ända till slutet */

	pk_wl_destroy(S.wl);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	snprintf(p, sizeof(p), "rm -rf '%s'", tmp);
	if (system(p))
		fprintf(stderr, "kunde inte ta bort %s\n", tmp);
	printf("test_wl_musik: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
