/*
 * Musiken överlever skalet: skalet (headless, i en egen process) startar pkmusik, pkmusik startar
 * pkspelare (ao=null) och spelar en WAV som testet skriver. Sedan dödas skalet och pkmusik
 * (SIGKILL). pkspelare ska spela vidare (positionen ökar), och ett nytt skal med en ny pkmusik ska
 * visa samma låt på spelarens rad.
 *
 * Går unix-socketar inte att skapa (sandlåda) är socketen en socketpair: testet startar pkspelare
 * med --fd, och skalet startar pkmusik direkt med WAYLAND_SOCKET och PKSPELARE_SOCKET (skalets
 * appstart stänger ärvda fd:er). Det som provas är detsamma: skal och pkmusik dör, pkspelare inte.
 * argv[1] = pkmusik, argv[2] = pkspelare.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "applist.h"
#include "display.h"
#include "loop.h"
#include "proto.h"
#include "surface.h"
#include "timelog.h"
#include "ui_shell.h"
#include "wl_app.h"
#include "wl_server.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#define SCREEN_W 800
#define SCREEN_H 1280
#define W_MM 107
#define H_MM 172
#define MU_CTRL_MM 13.0 /* som i ui.h */
#define MU_INFO_MM 10.0
#define ROW_MM 11.0
#define ACCENT 0x4fc3f7

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static char bin[PATH_MAX], spelare[PATH_MAX], tmp[256], sock[300], conf[300];
static bool real; /* socket(AF_UNIX) går */

static long now_ms(void)
{
	return (long)(pk_now_us() / 1000);
}

/* ---- skalet, i en barnprocess ---- */

static struct {
	struct pk_display *disp;
	struct pk_comp comp;
	struct pk_loop loop;
	struct pk_wl *wl;
	struct pk_ui ui;
	struct pk_app app;
	struct pk_rect area;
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

static void on_map(void *data, struct wl_client *c, bool mapped)
{
	(void)data, (void)c, (void)mapped;
}

#define RUN_UNTIL(cond, ms)                                           \
	do {                                                          \
		long _end = now_ms() + (ms);                          \
		while (!(cond) && now_ms() < _end) {                  \
			pk_loop_once(&S.loop, 10);                    \
			pk_app_reap(&S.app);                          \
		}                                                     \
	} while (0)

static uint32_t px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

static int mm_y(double mm) { return (int)(mm * SCREEN_H / H_MM + 0.5); }

/* Tryck i appytan (appens koordinater) via skalet, som pekskärmen. */
static void tap(int x, int y)
{
	struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, S.area.x + x, S.area.y + y, pk_now_us() };
	pk_app_touch(&S.app, &ev);
	ev.type = PK_TOUCH_UP;
	pk_app_touch(&S.app, &ev);
	RUN_UNTIL(false, 300);
}

/* Spelarens inforad (titel och underrad) som en kontrollsumma. */
static unsigned long info_sum(void)
{
	int y0 = S.area.y + S.area.h - mm_y(MU_CTRL_MM) - mm_y(MU_INFO_MM);
	unsigned long s = 0;
	for (int y = y0; y < y0 + mm_y(MU_INFO_MM); y++)
		for (int x = S.area.x; x < S.area.x + S.area.w; x++)
			s = s * 31 + px(x, y);
	return s;
}

static int mm_x(double mm) { return (int)(mm * SCREEN_W / W_MM + 0.5); }

/* Pausknappen syns (det spelar): dess vänstra streck i accentfärgen. */
static bool playing(void)
{
	return px(S.area.x + S.area.w / 2 - mm_x(1.2), S.area.y + S.area.h - mm_y(MU_CTRL_MM) / 2) == ACCENT;
}

/* Starta pkmusik i skalet; pid tillbaka. pfd: pkmusiks ände av socketpairen (utan riktiga
 * socketar), annars -1. */
static pid_t start_musik(int pfd)
{
	if (real) {
		char line[512];
		snprintf(line, sizeof(line),
			 "Musik|exec \"$MUSIK_BIN\" --conf \"$MUSIK_CONF\" --font %s --socket \"$MUSIK_SOCK\" "
			 "--spelare \"$MUSIK_SPELARE\" --ao null\n", FONT);
		struct pk_applist l = { .n = 0 };
		CHECK(pk_applist_parse(&l, line, "test", stderr) == 1);
		CHECK(pk_app_set_apps(&S.app, &l, "phablet") == 0);
		RUN_UNTIL(false, 50);
		struct pk_rect t = S.ui.home.tile[0].r;
		struct pk_touch_event ev = { PK_TOUCH_DOWN, 0, t.x + t.w / 2, t.y + t.h / 2, pk_now_us() };
		pk_app_touch(&S.app, &ev);
		ev.type = PK_TOUCH_UP;
		pk_app_touch(&S.app, &ev);
		RUN_UNTIL(S.app.cur == 0, 3000);
		CHECK(S.app.cur == 0);
		return S.app.e[0].pid;
	}
	int sv[2];
	struct wl_client *wc;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) || !(wc = pk_wl_add_client_fd(S.wl, sv[0])))
		exit(2);
	pk_wl_show(S.wl, wc);
	pk_surface_set_visible(&S.comp, PK_SURF_APP, true);
	pid_t pid = fork();
	if (pid == 0) {
		char wfd[16], sfd[16];
		snprintf(wfd, sizeof(wfd), "%d", sv[1]);
		snprintf(sfd, sizeof(sfd), "%d", pfd);
		fcntl(sv[1], F_SETFD, 0);
		fcntl(pfd, F_SETFD, 0);
		setenv("WAYLAND_SOCKET", wfd, 1);
		setenv("PKSPELARE_SOCKET", sfd, 1);
		setsid(); /* som skalets appstart */
		execl(bin, bin, "--conf", conf, "--font", FONT, "--socket", sock, "--spelare", "", (char *)NULL);
		_exit(127);
	}
	close(sv[1]);
	close(pfd);
	return pid;
}

/*
 * Ett skal. round 1: spela första spåret i albumet. round 2: vänta tills spelarens rad är expect.
 * Skriv "PKMUSIKS-PID FEL INFORADENS-SUMMA" på out och vänta på att dödas.
 */
static void shell(int round, int out, int pfd, unsigned long expect)
{
	setpgid(0, 0);
	failed = checks = 0; /* bara skalets egna */
	struct pk_metrics m = { SCREEN_W, SCREEN_H, W_MM, H_MM };
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, flipped, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	if (pk_ui_init(&S.ui, &S.comp, &m, FONT) || !(S.wl = pk_wl_create(&S.comp, S.disp, W_MM, H_MM)) ||
	    pk_app_init(&S.app, &S.ui, S.wl, NULL))
		exit(2);
	pk_wl_set_map_cb(S.wl, on_map, NULL);
	pk_loop_init(&S.loop);
	pk_loop_set_prepare(&S.loop, prepare, NULL);
	pk_loop_add(&S.loop, pk_wl_fd(S.wl), on_wl, NULL);
	sigset_t chld;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, NULL);
	S.area = pk_ui_app_area(&S.ui);

	pid_t musik = start_musik(pfd);
	RUN_UNTIL(pk_wl_mapped(S.wl), 5000);
	CHECK(pk_wl_mapped(S.wl));
	int f0 = S.flips;
	RUN_UNTIL(S.flips >= f0 + 2, 2000);
	char msg[64];
	if (round == 1) {
		int head = mm_y(ROW_MM), row = mm_y(ROW_MM);
		tap(200, head + row + row / 2); /* Lokalt */
		tap(200, head + row / 2);       /* albumet */
		tap(200, head + row / 2);       /* spåret */
		RUN_UNTIL(playing(), 5000);
		CHECK(playing());
		RUN_UNTIL(false, 1500);
		pk_fb_write_ppm(pk_display_front(S.disp), "overlev_spelar.ppm");
	} else {
		RUN_UNTIL(info_sum() == expect && playing(), 5000);
		CHECK(info_sum() == expect);
		CHECK(playing());
		pk_fb_write_ppm(pk_display_front(S.disp), "overlev_igen.ppm");
	}
	snprintf(msg, sizeof(msg), "%d %d %lu\n", (int)musik, failed, info_sum());
	if (write(out, msg, strlen(msg)) < 0)
		exit(2);
	for (;;)
		RUN_UNTIL(false, 1000);
}

/* ---- testet ---- */

static void put16(FILE *f, unsigned v) { fputc(v & 0xff, f); fputc(v >> 8 & 0xff, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xffff); put16(f, v >> 16); }

static void write_wav(const char *path, int secs)
{
	FILE *f = fopen(path, "wb");
	uint32_t n = 8000u * secs;
	fputs("RIFF", f);
	put32(f, 36 + n * 2);
	fputs("WAVEfmt ", f);
	put32(f, 16);
	put16(f, 1);
	put16(f, 1);
	put32(f, 8000);
	put32(f, 16000);
	put16(f, 2);
	put16(f, 16);
	fputs("data", f);
	put32(f, n * 2);
	for (uint32_t i = 0; i < n; i++)
		put16(f, (i / 20) % 2 ? 0x0400 : 0xfc00);
	fclose(f);
}

static int dial(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(sock) >= sizeof(a.sun_path))
		return -1;
	strcpy(a.sun_path, sock);
	for (long end = now_ms() + 5000; now_ms() < end; usleep(50000)) {
		int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0)
			return fd;
		if (fd >= 0)
			close(fd);
	}
	return -1;
}

static int ask_state(int fd, struct mu_state *s)
{
	char buf[8192];
	*s = (struct mu_state){ .index = -1 };
	send(fd, "state", 5, MSG_NOSIGNAL);
	struct pollfd p = { .fd = fd, .events = POLLIN };
	if (poll(&p, 1, 2000) <= 0)
		return -1;
	ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	return mu_state_parse(buf, n, s);
}

/* Skal nr round i en barnprocess; dess rad på pipen läses in i line. */
static pid_t fork_shell(int round, int pfd, unsigned long expect, char *line, size_t n)
{
	int p[2];
	if (pipe(p))
		exit(2);
	pid_t pid = fork();
	if (pid == 0) {
		close(p[0]);
		shell(round, p[1], pfd, expect);
		_exit(0);
	}
	close(p[1]);
	if (pfd >= 0)
		close(pfd);
	line[0] = 0;
	struct pollfd pp = { .fd = p[0], .events = POLLIN };
	if (poll(&pp, 1, 20000) > 0) {
		ssize_t r = read(p[0], line, n - 1);
		line[r > 0 ? r : 0] = 0;
	}
	close(p[0]);
	return pid;
}

static void kill_shell(pid_t shell, pid_t musik)
{
	if (musik > 0)
		kill(musik, SIGKILL);
	kill(-shell, SIGKILL);
	waitpid(shell, NULL, 0);
}

int main(int argc, char **argv)
{
	if (!realpath(argc > 1 ? argv[1] : "../pkmusik", bin) || !realpath(argc > 2 ? argv[2] : "../pkspelare", spelare))
		return 2;
	const char *t = getenv("TMPDIR");
	snprintf(tmp, sizeof(tmp), "%s/pkoverlev-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmp))
		return 2;
	char p[400];
	snprintf(p, sizeof(p), "%s/Musik", tmp);
	mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/Musik/Album", tmp);
	mkdir(p, 0755);
	/* WAV i en .mp3: pkmusik listar på ändelsen, mpv känner igen innehållet. */
	snprintf(p, sizeof(p), "%s/Musik/Album/01 Ton.mp3", tmp);
	write_wav(p, 90);
	snprintf(conf, sizeof(conf), "%s/musik.conf", tmp);
	FILE *f = fopen(conf, "w");
	fchmod(fileno(f), 0600);
	fprintf(f, "music_dir = %s/Musik\n", tmp);
	fclose(f);
	snprintf(sock, sizeof(sock), "%s/pkspelare", tmp);
	setenv("HOME", tmp, 1); /* pkspelares tillståndsfil hamnar här */
	setenv("MUSIK_BIN", bin, 1);
	setenv("MUSIK_CONF", conf, 1);
	setenv("MUSIK_SOCK", sock, 1);
	setenv("MUSIK_SPELARE", spelare, 1);

	int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	real = probe >= 0;
	if (probe >= 0)
		close(probe);
	else
		printf("test_overlev: unix-socketar går inte att skapa (%s, sandlåda?): socketpairs, och pkmusik "
		       "startas direkt av skalprocessen\n", strerror(errno));

	/* Utan riktiga socketar: pkspelare startas här, med en anslutning till testet och en till
	 * var och en av de två pkmusik. */
	int conn = -1, musik_fd[2] = { -1, -1 };
	pid_t spid = -1;
	if (!real) {
		int sv[3][2];
		char a[3][16];
		for (int i = 0; i < 3; i++) {
			if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv[i]))
				return 2;
			snprintf(a[i], sizeof(a[i]), "%d", sv[i][1]);
		}
		spid = fork();
		if (spid == 0) {
			for (int i = 0; i < 3; i++)
				fcntl(sv[i][1], F_SETFD, 0);
			execl(spelare, spelare, "--socket", "", "--ao", "null", "--fd", a[0], "--fd", a[1], "--fd", a[2],
			      (char *)NULL);
			_exit(127);
		}
		for (int i = 0; i < 3; i++)
			close(sv[i][1]);
		conn = sv[0][0];
		musik_fd[0] = sv[1][0];
		musik_fd[1] = sv[2][0];
	}

	/* Skal 1: pkmusik startar pkspelare (eller ansluter till den), och spelar. */
	char line[128];
	pid_t shell1 = fork_shell(1, musik_fd[0], 0, line, sizeof(line));
	int musik1 = 0, shell_failed = -1;
	unsigned long sum = 0;
	CHECK(sscanf(line, "%d %d %lu", &musik1, &shell_failed, &sum) == 3);
	CHECK(shell_failed == 0);
	if (real)
		conn = dial();
	CHECK(conn >= 0);
	struct mu_state s;
	CHECK(ask_state(conn, &s) == 0);
	CHECK(s.index == 0 && !s.paused);
	CHECK(s.title && !strcmp(s.title, "01 Ton"));
	double p1 = s.pos;
	mu_state_clear(&s);
	if (real) {
		/* pkspelare har en egen session: varken testets, skalets eller pkmusiks. */
		struct ucred cr;
		socklen_t len = sizeof(cr);
		CHECK(getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cr, &len) == 0);
		spid = cr.pid;
		pid_t sid = getsid(spid);
		CHECK(sid > 0 && sid != getsid(0) && sid != getsid(shell1) && sid != getsid(musik1));
		CHECK(getpgid(spid) != shell1 && getpgid(spid) != musik1);
	}

	/* Döda skalet och pkmusik. pkspelare spelar vidare. */
	kill_shell(shell1, musik1);
	usleep(2000000);
	CHECK(kill(spid, 0) == 0);
	CHECK(ask_state(conn, &s) == 0);
	CHECK(s.index == 0 && !s.paused);
	printf("test_overlev: position %.1f s före, %.1f s 2 s efter att skalet dog\n", p1, s.pos);
	CHECK(s.pos > p1 + 1);
	mu_state_clear(&s);

	/* Skal 2 med en ny pkmusik: samma låt på spelarens rad, och den spelar. */
	pid_t shell2 = fork_shell(2, musik_fd[1], sum, line, sizeof(line));
	int musik2 = 0;
	unsigned long sum2 = 0;
	shell_failed = -1;
	CHECK(sscanf(line, "%d %d %lu", &musik2, &shell_failed, &sum2) == 3);
	CHECK(shell_failed == 0);
	CHECK(sum2 == sum);
	kill_shell(shell2, musik2);

	kill(spid, SIGTERM);
	if (!real)
		waitpid(spid, NULL, 0);
	close(conn);
	snprintf(p, sizeof(p), "rm -rf '%s'", tmp);
	if (system(p))
		fprintf(stderr, "kunde inte ta bort %s\n", tmp);
	printf("test_overlev: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
