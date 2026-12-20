/*
 * pktelefon mot skalets egen Wayland-server, headless: servern i den här processen, appen som en
 * egen process via WAYLAND_SOCKET. baresip är falsk: testet själv är ctrl_tcp-servern (TCP på
 * 127.0.0.1, en ledig port). Kollar: knappsatsen och dial med numret, samtalsvyn med tid, mute,
 * DTMF och hangup, ett inkommande samtal medan appen är dold (appen ber om att visas via
 * xdg_activation; ringsignalen på och av i loggen), Svara blir accept, ett samtal som redan ringer
 * när appen ansluter (listcalls; accept med id när det är två), att appen inte ritar eller
 * drar CPU i vila, och att statusraden ändras när baresip försvinner. Skärmen dumpas som PPM i build/.
 * argv[1] = pktelefon.
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "display.h"
#include "loop.h"
#include "surface.h"
#include "touch.h"
#include "wl_server.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#define SCREEN_W 800
#define SCREEN_H 1280
#define W_MM 107
#define H_MM 172
static const struct pk_rect app = { 0, 40, 800, 840 };

#define C_HEAD 0x262626
#define C_GREEN 0x2e7d32
#define C_RED 0xc62828
#define C_KEY 0x2a2a2a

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
	int commits, flips, activations;
	bool trusted;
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

static void show(struct wl_client *c)
{
	pk_wl_show(S.wl, c);
	pk_surface_set_visible(&S.comp, PK_SURF_APP, c != NULL);
}

/* Som skalet för en app med '|väck': visa den. */
static bool on_activate(void *data, struct wl_client *c, bool trusted, bool launch)
{
	(void)data, (void)launch;
	S.activations++;
	S.trusted = trusted;
	show(c);
	return true;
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

#define PUMP_UNTIL(cond, ms)                                              \
	do {                                                              \
		for (long _end = now_ms() + (ms); !(cond) && now_ms() < _end;) \
			pk_loop_once(&S.loop, 20);                        \
	} while (0)

static uint32_t px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

/* Appytans pixel (ytans koordinater). */
static uint32_t apx(int x, int y) { return px(app.x + x, app.y + y); }

static unsigned long sum(int y, int h)
{
	unsigned long s = 0;
	for (int yy = app.y + y; yy < app.y + y + h; yy++)
		for (int x = 0; x < app.w; x++)
			s = s * 31 + px(x, yy);
	return s;
}

static void tap(int x, int y)
{
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, app.x + x, app.y + y, 0 };
	pk_wl_touch(S.wl, &ev);
	ev.type = PK_TOUCH_UP;
	pk_wl_touch(S.wl, &ev);
}

static int mm_x(double mm) { return (int)(mm * SCREEN_W / W_MM + 0.5); }
static int mm_y(double mm) { return (int)(mm * SCREEN_H / H_MM + 0.5); }
static double h_mm(void) { return (double)app.h * H_MM / SCREEN_H; }

/* Knappsatsens tangent (ui.c: status 8, nummer 16, tangenter 18 mm på den här ytan). */
static void tap_key(char k)
{
	const char *keys = "123456789*0#";
	int i = (int)(strchr(keys, k) - keys);
	tap(mm_x(W_MM / 6.0 * (2 * (i % 3) + 1)), mm_y(24 + 18 * (i / 3) + 9));
}

/* DTMF-vyns tangent: under nummer- och teckenraden (8 + 16 + 12 mm), (h − 36 − 16) / 4 höga. */
static void tap_dtmf(char k)
{
	const char *keys = "123456789*0#";
	int i = (int)(strchr(keys, k) - keys);
	double key = (h_mm() - 36 - 16) / 4;
	tap(mm_x(W_MM / 6.0 * (2 * (i % 3) + 1)), mm_y(36 + key * (i / 3) + key / 2));
}

static int bottom_y(void) { return app.h - mm_y(8); } /* Ring och Lägg på */

/* ---- falsk baresip ---- */

static int conn = -1;
static char cmd_buf[8192];
static size_t cmd_len;
static char last_cmd[1024];
static int ncmds;

static void on_conn(void *data, int fd, short revents)
{
	(void)data, (void)revents;
	ssize_t n = recv(fd, cmd_buf + cmd_len, sizeof(cmd_buf) - cmd_len - 1, MSG_DONTWAIT);
	if (n <= 0)
		return;
	cmd_len += n;
	/* Netstrings: "len:json," */
	for (;;) {
		cmd_buf[cmd_len] = 0;
		char *colon = strchr(cmd_buf, ':');
		if (!colon)
			break;
		size_t len = strtoul(cmd_buf, NULL, 10), start = colon - cmd_buf + 1;
		if (cmd_len < start + len + 1)
			break;
		snprintf(last_cmd, sizeof(last_cmd), "%.*s", (int)len, cmd_buf + start);
		ncmds++;
		memmove(cmd_buf, cmd_buf + start + len + 1, cmd_len - start - len - 1);
		cmd_len -= start + len + 1;
	}
}

static int lfd = -1;

static void on_listen(void *data, int fd, short revents)
{
	(void)data, (void)revents;
	int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
	if (c < 0)
		return;
	if (conn >= 0) {
		pk_loop_remove(&S.loop, conn);
		close(conn);
	}
	conn = c;
	pk_loop_add(&S.loop, conn, on_conn, NULL);
}

static void say(const char *json)
{
	char head[24];
	snprintf(head, sizeof(head), "%zu:", strlen(json));
	send(conn, head, strlen(head), MSG_NOSIGNAL);
	send(conn, json, strlen(json), MSG_NOSIGNAL);
	send(conn, ",", 1, MSG_NOSIGNAL);
}

static void event(const char *type, const char *id, const char *extra)
{
	char js[512];
	snprintf(js, sizeof(js),
		 "{\"event\":true,\"class\":\"call\",\"type\":\"%s\",\"accountaor\":\"sip:konto@exempel.invalid\","
		 "\"id\":\"%s\"%s}", type, id, extra);
	say(js);
}

#define WAIT_CMD(str, ms) PUMP_UNTIL(!strcmp(last_cmd, str), ms)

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

static char errlog[300];

static bool log_has(const char *s)
{
	static char log[16384];
	FILE *f = fopen(errlog, "r");
	size_t n = f ? fread(log, 1, sizeof(log) - 1, f) : 0;
	log[n] = 0;
	if (f)
		fclose(f);
	return strstr(log, s) != NULL;
}

int main(int argc, char **argv)
{
	const char *bin = argc > 1 ? argv[1] : "../pktelefon";
	const char *t = getenv("TMPDIR");
	snprintf(errlog, sizeof(errlog), "%s/pktelefon-wl-%d.log", t && *t ? t : "/tmp", (int)getpid());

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
	pk_wl_set_activate_cb(S.wl, on_activate, NULL);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), on_wl, NULL);

	/* ctrl_tcp på en ledig port. */
	struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t salen = sizeof(sa);
	lfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (lfd < 0 || bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) || listen(lfd, 4) ||
	    getsockname(lfd, (struct sockaddr *)&sa, &salen)) {
		perror("test_wl_telefon: ctrl_tcp");
		return 2;
	}
	char port[16];
	snprintf(port, sizeof(port), "%d", ntohs(sa.sin_port));
	pk_loop_add(&S.loop, lfd, on_listen, NULL);

	int sv[2];
	struct wl_client *wc;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) || !(wc = pk_wl_add_client_fd(S.wl, sv[0])))
		return 2;
	pk_wl_show(S.wl, wc);
	pid_t pid = fork();
	if (pid == 0) {
		char fd[16];
		snprintf(fd, sizeof(fd), "%d", sv[1]);
		fcntl(sv[1], F_SETFD, 0);
		setenv("WAYLAND_SOCKET", fd, 1);
		int err = open(errlog, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (err >= 0)
			dup2(err, 2);
		/* Ingen ljudenhet, ingen mixer, inget startskript. */
		execl(bin, bin, "--font", FONT, "--port", port, "--start", "", "--ring", "none", "--card-id", "",
		      (char *)NULL);
		_exit(127);
	}
	close(sv[1]);

	PUMP_UNTIL(pk_wl_mapped(S.wl) && conn >= 0 && ncmds >= 2, 5000);
	CHECK(pk_wl_mapped(S.wl));
	CHECK(ncmds == 2 && !strcmp(last_cmd, "{\"command\":\"listcalls\",\"token\":\"listcalls\"}"));
	say("{\"response\":true,\"ok\":true,\"data\":\"\\n--- Active calls (0) ---\\n\\n\",\"token\":\"listcalls\"}");
	unsigned long status0 = sum(0, mm_y(8));
	say("{\"response\":true,\"ok\":true,\"data\":\"\\n> sip:konto@exempel.invalid  \\u001b[32mOK \\u001b[;m\\n\","
	    "\"token\":\"reginfo\"}");
	PUMP_UNTIL(sum(0, mm_y(8)) != status0, 2000);
	CHECK(sum(0, mm_y(8)) != status0); /* "Registrerad" */
	pump(200);
	CHECK(apx(5, 5) == C_HEAD);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN); /* Ring */
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_knappsats.ppm");

	/* Vila: ingen ny bild och (nästan) ingen CPU på en sekund. */
	int c0 = S.commits;
	long cpu0 = cpu_ticks(pid);
	pump(1000);
	CHECK(S.commits == c0);
	CHECK(cpu_ticks(pid) - cpu0 <= 1);
	printf("pktelefon RSS i vila (Wayland, 800x840): %ld kB\n", rss_kb(pid));

	/* Numret, ett fel och Radera, och Ring: dial med numret och samtalsvyn. */
	unsigned long number0 = sum(mm_y(8), mm_y(16));
	tap_key('0');
	tap_key('7');
	tap_key('9');
	tap(app.w - mm_x(9), mm_y(16)); /* Radera */
	tap_key('1');
	PUMP_UNTIL(sum(mm_y(8), mm_y(16)) != number0, 1000);
	pump(200);
	CHECK(sum(mm_y(8), mm_y(16)) != number0);
	tap(app.w / 2, bottom_y());
	WAIT_CMD("{\"command\":\"dial\",\"params\":\"071\",\"token\":\"dial\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"dial\",\"params\":\"071\",\"token\":\"dial\"}"));
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_RED, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_RED); /* Lägg på */
	say("{\"response\":true,\"ok\":true,\"data\":\"\",\"token\":\"dial\"}");
	event("CALL_OUTGOING", "ut1", ",\"peeruri\":\"sip:071@exempel.invalid\"");
	event("CALL_RINGING", "ut1", "");
	pump(300);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_ringer_upp.ppm");
	event("CALL_ESTABLISHED", "ut1", ",\"peeruri\":\"sip:071@exempel.invalid\"");
	pump(300);
	/* Tiden: en ny bild i sekunden, bara tidsraden. */
	unsigned long top = sum(0, mm_y(8 + 14));
	c0 = S.commits;
	pump(2600);
	int n = S.commits - c0;
	CHECK(n >= 2 && n <= 4);
	CHECK(sum(0, mm_y(8 + 14)) == top);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_samtal.ppm");

	/* Mikrofon av (vänster överst), Knappsats (höger överst) och DTMF, Dölj, Lägg på. */
	tap(app.w / 4, mm_y(42));
	WAIT_CMD("{\"command\":\"mute\",\"token\":\"mute\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"mute\",\"token\":\"mute\"}"));
	say("{\"response\":true,\"ok\":true,\"data\":\"Call muted\",\"token\":\"mute\"}");
	tap(app.w * 3 / 4, mm_y(42));
	pump(200);
	tap_dtmf('5');
	WAIT_CMD("{\"command\":\"sndcode\",\"params\":\"5\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"sndcode\",\"params\":\"5\"}"));
	tap_dtmf('#');
	WAIT_CMD("{\"command\":\"sndcode\",\"params\":\"#\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"sndcode\",\"params\":\"#\"}"));
	pump(200);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_dtmf.ppm");
	tap(app.w * 2 / 3, bottom_y());
	WAIT_CMD("{\"command\":\"hangup\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"hangup\"}"));
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN); /* knappsatsen igen */
	event("CALL_CLOSED", "ut1", ",\"param\":\"Connection reset by user\"");
	pump(300);

	/* Inkommande medan appen är dold: appen ber om att visas (utan giltig token: skalet visar den
	 * för '|väck'), ringer, och visar Avvisa och Svara. */
	show(NULL);
	pump(300);
	CHECK(!pk_wl_mapped(S.wl));
	event("CALL_INCOMING", "in1", ",\"peeruri\":\"sip:0709@exempel.invalid\",\"peerdisplayname\":\"Någon\"");
	PUMP_UNTIL(S.activations == 1 && pk_wl_mapped(S.wl), 2000);
	CHECK(S.activations == 1 && !S.trusted);
	int f0 = S.flips;
	PUMP_UNTIL(S.flips >= f0 + 2, 2000);
	int ans_y = app.h - mm_y(h_mm() / 3 > 30 ? 30 : h_mm() / 3) + mm_y(3);
	CHECK(apx(app.w / 4, ans_y) == C_RED);
	CHECK(apx(app.w * 3 / 4, ans_y) == C_GREEN);
	CHECK(log_has("pktelefon: ringsignal på"));
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_inkommande.ppm");
	tap(app.w * 3 / 4, app.h - mm_y(10));
	WAIT_CMD("{\"command\":\"accept\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"accept\"}"));
	PUMP_UNTIL(log_has("pktelefon: ringsignal av"), 1000);
	CHECK(log_has("pktelefon: ringsignal av"));
	event("CALL_ESTABLISHED", "in1", "");
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_RED, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_RED);
	/* Den andra lägger på. */
	event("CALL_CLOSED", "in1", ",\"param\":\"Connection reset by peer\"");
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN);
	CHECK(S.activations == 1);

	/* Ett inkommande som avvisas. */
	event("CALL_INCOMING", "in2", ",\"peeruri\":\"sip:0709@exempel.invalid\"");
	PUMP_UNTIL(apx(app.w / 4, ans_y) == C_RED, 2000);
	tap(app.w / 4, app.h - mm_y(10));
	WAIT_CMD("{\"command\":\"hangup\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"hangup\"}"));
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN);

	/* Vila igen. */
	pump(300);
	c0 = S.commits;
	cpu0 = cpu_ticks(pid);
	pump(1000);
	CHECK(S.commits == c0);
	CHECK(cpu_ticks(pid) - cpu0 <= 1);

	/* Appen ansluter (igen) medan det redan ringer: listcalls visar det inkommande samtalet, och
	 * Svara blir accept. Med ett samtal till får accept samtalets id. */
	int acts = S.activations;
	pk_loop_remove(&S.loop, conn);
	close(conn);
	conn = -1;
	cmd_len = 0;
	last_cmd[0] = 0;
	PUMP_UNTIL(conn >= 0 && !strcmp(last_cmd, "{\"command\":\"listcalls\",\"token\":\"listcalls\"}"), 5000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"listcalls\",\"token\":\"listcalls\"}"));
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN);
	say("{\"response\":true,\"ok\":true,\"data\":\"\\n--- Active calls (1) ---\\n> [line 1, id 2371b1e0-5f2a]  "
	    "0:00:00   INCOMING             sip:1000@192.0.2.7\\n\\n\",\"token\":\"listcalls\"}");
	PUMP_UNTIL(apx(app.w * 3 / 4, ans_y) == C_GREEN, 2000);
	CHECK(apx(app.w / 4, ans_y) == C_RED && apx(app.w * 3 / 4, ans_y) == C_GREEN);
	CHECK(S.activations == acts + 1);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_inkommande_listcalls.ppm");
	tap(app.w * 3 / 4, app.h - mm_y(10));
	WAIT_CMD("{\"command\":\"accept\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"accept\"}"));
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_RED, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_RED); /* samtalsvyn */
	event("CALL_CLOSED", "2371b1e0-5f2a", "");
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN, 1000);

	pk_loop_remove(&S.loop, conn);
	close(conn);
	conn = -1;
	cmd_len = 0;
	last_cmd[0] = 0;
	PUMP_UNTIL(conn >= 0 && !strcmp(last_cmd, "{\"command\":\"listcalls\",\"token\":\"listcalls\"}"), 5000);
	say("{\"response\":true,\"ok\":true,\"data\":\"\\n--- Active calls (2) ---\\n  [line 1, id h1]  0:00:20   "
	    "INCOMING             sip:1@192.0.2.7\\n> [line 2, id h2]  0:00:01   INCOMING             "
	    "sip:2@192.0.2.7\\n\\n\",\"token\":\"listcalls\"}");
	PUMP_UNTIL(apx(app.w * 3 / 4, ans_y) == C_GREEN, 2000);
	tap(app.w * 3 / 4, app.h - mm_y(10));
	WAIT_CMD("{\"command\":\"accept\",\"params\":\"h2\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"accept\",\"params\":\"h2\"}"));
	/* Det andra lägger på medan vi talar; sedan lägger vi på: utan id (bara ett samtal kvar). */
	event("CALL_CLOSED", "h1", "");
	pump(200);
	tap(app.w * 2 / 3, bottom_y());
	WAIT_CMD("{\"command\":\"hangup\"}", 1000);
	CHECK(!strcmp(last_cmd, "{\"command\":\"hangup\"}"));
	event("CALL_CLOSED", "h2", "");
	PUMP_UNTIL(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN, 1000);
	CHECK(apx(app.w / 2, bottom_y() - mm_y(6)) == C_GREEN);

	/* baresip försvinner: statusraden ändras, appen lever vidare. */
	unsigned long status1 = sum(0, mm_y(8));
	pk_loop_remove(&S.loop, lfd);
	close(lfd);
	pk_loop_remove(&S.loop, conn);
	close(conn);
	PUMP_UNTIL(sum(0, mm_y(8)) != status1, 2000);
	CHECK(sum(0, mm_y(8)) != status1);
	pk_fb_write_ppm(pk_display_front(S.disp), "wl_ingen_baresip.ppm");
	pump(2500);

	kill(pid, SIGTERM);
	int st;
	waitpid(pid, &st, 0);
	CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
	if (failed) {
		FILE *f = fopen(errlog, "r");
		char line[512];
		while (f && fgets(line, sizeof(line), f))
			fprintf(stderr, "pktelefon: | %s", line);
		if (f)
			fclose(f);
	}
	unlink(errlog);

	pk_wl_destroy(S.wl);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
	printf("test_wl_telefon: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
