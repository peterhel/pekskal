/*
 * pkspelare som egen process (riktig mpv, ao=null) mot en WAV som testet skriver: protokollet
 * över socketen, prenumeration (positionen högst en gång i sekunden), paus, hopp, fel som syns
 * i tillståndet utan adress, tillståndsfilen (0600) och att en ny pkspelare fortsätter pausad
 * där den förra slutade. Med en falsk libmpv (argv[2], katalogen med fake_mpv.c:s libmpv.so.2):
 * ljudkortet upptaget, pkspelare stannar pausad på spåret och försöker igen. argv[1] = pkspelare.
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
#include <time.h>
#include <unistd.h>

#include "proto.h"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static char tmp[256], sock[300], statef[300], errlog[300], wav[300];
static const char *bin;

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void put16(FILE *f, unsigned v) { fputc(v & 0xff, f); fputc(v >> 8 & 0xff, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xffff); put16(f, v >> 16); }

/* secs s tyst ljud, 8 kHz mono 16 bit. */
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

static bool real; /* socket(AF_UNIX) går: anslut via sökvägen */
static const char *release_after; /* --release-after till nästa start_spelare, NULL = standard */

static int dial(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(sock) >= sizeof(a.sun_path))
		return -1;
	strcpy(a.sun_path, sock);
	for (long end = now_ms() + 3000; now_ms() < end;) {
		int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0)
			return fd;
		if (fd >= 0)
			close(fd);
		usleep(20000);
	}
	return -1;
}

/* Starta pkspelare och ge n anslutningar till den i conn. */
static pid_t start_spelare(int *conn, int n)
{
	int peer[4];
	char fdarg[4][16];
	for (int i = 0; i < n && !real; i++) {
		int sv[2];
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv))
			exit(2);
		conn[i] = sv[0];
		peer[i] = sv[1];
		snprintf(fdarg[i], sizeof(fdarg[i]), "%d", sv[1]);
	}
	pid_t pid = fork();
	if (pid == 0) {
		int err = open(errlog, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
		if (err >= 0)
			dup2(err, 2);
		const char *args[16] = { bin, "--state", statef, "--ao", "null", "--socket", real ? sock : "" };
		int a = 7;
		if (release_after) {
			args[a++] = "--release-after";
			args[a++] = release_after;
		}
		for (int i = 0; i < n && !real; i++) {
			fcntl(peer[i], F_SETFD, 0);
			args[a++] = "--fd";
			args[a++] = fdarg[i];
		}
		execv(bin, (char **)args);
		_exit(127);
	}
	for (int i = 0; i < n; i++) {
		if (real)
			conn[i] = dial();
		else
			close(peer[i]);
	}
	return pid;
}

static void say(int fd, const char *line)
{
	send(fd, line, strlen(line), MSG_NOSIGNAL);
}

/* Nästa paket (högst ms), NUL-avslutat. -1 vid timeout eller stängd. */
static int hear(int fd, char *buf, size_t n, int ms)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	if (poll(&p, 1, ms) <= 0)
		return -1;
	ssize_t r = recv(fd, buf, n - 1, 0);
	if (r <= 0)
		return -1;
	buf[r] = 0;
	return (int)r;
}

/* Skicka line och läs svaret. */
static char reply[65536];
static const char *ask(int fd, const char *line)
{
	say(fd, line);
	if (hear(fd, reply, sizeof(reply), 2000) < 0)
		reply[0] = 0;
	return reply;
}

static int ask_state(int fd, struct mu_state *st)
{
	const char *r = ask(fd, "state");
	return mu_state_parse(r, strlen(r), st);
}

/* Läs prenumerationens rader tills cond(st) (högst ms). Alla rader samlas i all. */
static char all[1 << 16];
static size_t all_n;
static int wait_state(int fd, struct mu_state *st, bool (*cond)(const struct mu_state *), int ms)
{
	char buf[8192];
	for (long end = now_ms() + ms; now_ms() < end;) {
		if (hear(fd, buf, sizeof(buf), (int)(end - now_ms())) < 0)
			break;
		if (all_n + strlen(buf) + 2 < sizeof(all)) {
			all_n += (size_t)snprintf(all + all_n, sizeof(all) - all_n, "%s\n", buf);
		}
		if (buf[0] != '{')
			continue;
		mu_state_clear(st);
		if (mu_state_parse(buf, strlen(buf), st) == 0 && cond(st))
			return 0;
	}
	return -1;
}

static bool playing_1s(const struct mu_state *s) { return s->index == 0 && !s->paused && s->pos >= 1; }
static bool is_paused(const struct mu_state *s) { return s->paused; }
static bool after_10(const struct mu_state *s) { return s->index == 0 && s->pos >= 10 && s->pos < 13; }
static bool has_error(const struct mu_state *s) { return s->error != NULL; }
static bool any(const struct mu_state *s) { (void)s; return true; }
static bool no_index(const struct mu_state *s) { return s->index < 0; }
static bool busy_at_1(const struct mu_state *s)
{
	return s->index == 1 && s->paused && s->error && strstr(s->error, "ljudet är upptaget");
}
static bool busy_at_0(const struct mu_state *s) { return s->index == 0 && s->paused && s->error; }
static bool plays_1(const struct mu_state *s) { return s->index == 1 && !s->paused && !s->error && s->pos >= 2; }
static bool plays_0(const struct mu_state *s) { return s->index == 0 && !s->paused && !s->error && s->pos >= 2; }

static pid_t peer_pid(int fd)
{
	struct ucred cr;
	socklen_t len = sizeof(cr);
	return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) ? -1 : cr.pid;
}

/* pkspelare som systemd startar den vid socketaktivering: fd 3, LISTEN_PID och LISTEN_FDS.
 * pid = LISTEN_PID (0 = barnets egen). --socket pekar någon annanstans och får inte skapas. */
static pid_t start_activated(int lfd, pid_t pid, const char *other)
{
	pid_t child = fork();
	if (child == 0) {
		int err = open(errlog, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
		if (err >= 0)
			dup2(err, 2);
		/* dup2 på sig själv rensar inte FD_CLOEXEC: är lfd redan 3 måste det göras här. */
		if (lfd == 3 ? fcntl(3, F_SETFD, 0) : dup2(lfd, 3) != 3)
			_exit(126);
		char p[16];
		snprintf(p, sizeof(p), "%d", pid ? (int)pid : (int)getpid());
		setenv("LISTEN_PID", p, 1);
		setenv("LISTEN_FDS", "1", 1);
		execl(bin, bin, "--state", "", "--ao", "null", "--socket", other, (char *)NULL);
		_exit(127);
	}
	return child;
}

static int dial_path(const char *path)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		close(fd);
		fd = -1;
	}
	return fd;
}

/* Avslutades pkspelare med status 0? Annars: hur, så att det syns utanför sandlådan. */
static bool exited_ok(int wst, const char *what)
{
	if (WIFEXITED(wst) && WEXITSTATUS(wst) == 0)
		return true;
	printf("test_spelare: %s: %s %d\n", what, WIFEXITED(wst) ? "status" : "signal",
	       WIFEXITED(wst) ? WEXITSTATUS(wst) : WTERMSIG(wst));
	return false;
}

/* Socketaktivering: systemd (testet) äger den lyssnande socketen. Anslutningar som görs medan
 * ingen pkspelare kör väntar i kön och besvaras av nästa; en pkspelare utan aktivering på samma
 * sökväg avslutar direkt ("kör redan"), så två kör aldrig samtidigt. */
static void test_activation(void)
{
	char asock[300], other[300];
	snprintf(asock, sizeof(asock), "%s/aktiverad", tmp);
	snprintf(other, sizeof(other), "%s/annan", tmp);
	int wst;

	/* fd 3 som inte lyssnar: vägrar. Fel LISTEN_PID: miljön gäller inte den här processen. */
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) == 0) {
		pid_t p = start_activated(sv[0], 0, "");
		waitpid(p, &wst, 0);
		CHECK(WIFEXITED(wst) && WEXITSTATUS(wst) == 1);
		p = start_activated(sv[0], 1, "");
		usleep(300000); /* signalfd på plats */
		kill(p, SIGTERM); /* inte aktiverad, ingen socket: kör tills den avslutas */
		waitpid(p, &wst, 0);
		CHECK(WIFEXITED(wst) && WEXITSTATUS(wst) == 0);
		close(sv[0]);
		close(sv[1]);
	}
	if (!real) {
		printf("test_spelare: socketaktivering med riktig socket provas inte (sandlåda)\n");
		return;
	}

	struct sockaddr_un a = { .sun_family = AF_UNIX };
	CHECK(strlen(asock) < sizeof(a.sun_path));
	memcpy(a.sun_path, asock, strnlen(asock, sizeof(a.sun_path) - 1));
	int lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	CHECK(lfd >= 0 && bind(lfd, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(lfd, 4) == 0);

	/* Ansluten innan någon pkspelare kör (som under en omstart av tjänsten). */
	int early = dial_path(asock);
	CHECK(early >= 0);
	pid_t p1 = start_activated(lfd, 0, other);
	struct mu_state s;
	CHECK(ask_state(early, &s) == 0 && s.index == -1);
	if (failed)
		printf("test_spelare: aktiverad, svar på state: \"%s\"\n", reply);
	mu_state_clear(&s);
	CHECK(peer_pid(early) == getpid()); /* socketen är testets (systemds), inte pkspelares */
	CHECK(access(other, F_OK) != 0);

	/* En andra pkspelare på samma sökväg, utan aktivering: kör redan, avslutar. */
	pid_t p2 = fork();
	if (p2 == 0) {
		int nul = open("/dev/null", O_WRONLY);
		dup2(nul, 2);
		execl(bin, bin, "--state", "", "--ao", "null", "--socket", asock, (char *)NULL);
		_exit(127);
	}
	waitpid(p2, &wst, 0);
	CHECK(exited_ok(wst, "andra pkspelare"));
	CHECK(!strcmp(ask(early, "volume 40"), "ok")); /* den första svarar fortfarande */
	if (strcmp(reply, "ok"))
		printf("test_spelare: aktiverad efter en andra pkspelare, svar på volume: \"%s\"\n", reply);

	/* Omstart: socketen blir kvar, och en anslutning under tiden besvaras av nästa. */
	kill(p1, SIGTERM);
	waitpid(p1, &wst, 0);
	CHECK(exited_ok(wst, "aktiverad pkspelare"));
	CHECK(access(asock, F_OK) == 0);
	close(early);
	int during = dial_path(asock);
	CHECK(during >= 0);
	pid_t p3 = start_activated(lfd, 0, other);
	CHECK(ask_state(during, &s) == 0 && s.volume == 100); /* en ny process */
	if (s.volume != 100)
		printf("test_spelare: efter omstart, svar på state: \"%s\"\n", reply);
	mu_state_clear(&s);
	kill(p3, SIGTERM);
	waitpid(p3, &wst, 0);
	CHECK(exited_ok(wst, "aktiverad pkspelare efter omstart"));
	close(during);
	close(lfd);
	unlink(asock);
}

static void touch(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (fd >= 0)
		close(fd);
}

/* Ljudutgången går inte att öppna (pulse håller kortet): fel i ao-init på varje spår. pkspelare
 * hoppar inte igenom listan till index -1 utan stannar pausad på spåret med felet i tillståndet,
 * försöker igen efter några sekunder, och vid resume. */
static void test_ao_busy(const char *fakedir)
{
	char dir[PATH_MAX], busy[300];
	if (!realpath(fakedir, dir)) {
		printf("test_spelare: ingen falsk libmpv i %s\n", fakedir);
		failed++;
		return;
	}
	snprintf(busy, sizeof(busy), "%s/upptaget", tmp);
	touch(busy);
	setenv("LD_LIBRARY_PATH", dir, 1);
	setenv("FAKE_MPV_BUSY", busy, 1);
	int conn[2];
	pid_t pid = start_spelare(conn, 2);
	unsetenv("LD_LIBRARY_PATH");
	unsetenv("FAKE_MPV_BUSY");
	int fd = conn[0], sub = conn[1];
	CHECK(fd >= 0 && sub >= 0);
	if (fd < 0 || sub < 0)
		return;
	CHECK(!strncmp(ask(sub, "subscribe"), "{", 1));

	struct mu_playlist l = { 0 };
	mu_playlist_add(&l, "Ett", "", "/finns/inte/1.flac", "local");
	mu_playlist_add(&l, "Två", "", "/finns/inte/2.flac", "local");
	mu_playlist_add(&l, "Tre", "", "/finns/inte/3.flac", "local");
	char *play = mu_cmd_play(&l, 1);
	CHECK(!strcmp(ask(fd, play), "ok"));
	struct mu_state s = { 0 };
	all_n = 0;
	CHECK(wait_state(sub, &s, busy_at_1, 3000) == 0);
	CHECK(s.count == 3 && s.error_title && !strcmp(s.error_title, "Två"));
	CHECK(s.error && strstr(s.error, "audio output initialization failed"));
	mu_state_clear(&s);
	CHECK(wait_state(sub, &s, no_index, 1000) != 0); /* aldrig vidare till index -1 */
	mu_state_clear(&s);
	/* Felet står kvar i tillståndet, inte bara i rapporten där det hände. */
	CHECK(ask_state(fd, &s) == 0 && busy_at_1(&s));
	mu_state_clear(&s);
	/* Ett automatiskt nytt försök faller likadant: samma spår, fortfarande pausad. */
	all_n = 0;
	CHECK(wait_state(sub, &s, busy_at_1, 6000) == 0);
	mu_state_clear(&s);
	CHECK(strstr(all, "\"index\":-1") == NULL);

	/* Pausad: inga fler försök. Kortet blir ledigt, resume spelar samma spår. */
	CHECK(!strcmp(ask(fd, "pause"), "ok"));
	unlink(busy);
	CHECK(!strcmp(ask(fd, "resume"), "ok"));
	CHECK(wait_state(sub, &s, plays_1, 5000) == 0);
	mu_state_clear(&s);

	/* Upptaget igen: faller, och spelar av sig själv när kortet blir ledigt. */
	touch(busy);
	free(play);
	play = mu_cmd_play(&l, 0);
	CHECK(!strcmp(ask(fd, play), "ok"));
	CHECK(wait_state(sub, &s, busy_at_0, 3000) == 0);
	mu_state_clear(&s);
	unlink(busy);
	CHECK(wait_state(sub, &s, plays_0, 9000) == 0);
	mu_state_clear(&s);
	free(play);
	mu_playlist_clear(&l);

	CHECK(!strcmp(ask(fd, "stop"), "ok"));
	kill(pid, SIGTERM);
	int wst;
	waitpid(pid, &wst, 0);
	CHECK(exited_ok(wst, "pkspelare med falsk libmpv"));
	close(fd);
	close(sub);

	char log[8192] = "";
	FILE *lf = fopen(errlog, "r");
	size_t n = lf ? fread(log, 1, sizeof(log) - 1, lf) : 0;
	log[n] = 0;
	if (lf)
		fclose(lf);
	CHECK(strstr(log, "pkspelare: kan inte spela \"Två\": ljudet är upptaget: audio output initialization failed") != NULL);
	CHECK(strstr(log, "pkspelare: försöker spela igen (1 av ") != NULL);
	if (failed)
		printf("pkspelare stderr (hela):\n%s", log);
}

/* "öppningar öppen" ur fake_mpv.c:s $FAKE_MPV_AO. */
static void ao_read(const char *path, int *opens, int *open)
{
	*opens = *open = -1;
	FILE *f = fopen(path, "r");
	if (f) {
		if (fscanf(f, "%d %d", opens, open) != 2)
			*opens = *open = -1;
		fclose(f);
	}
}

static bool paused_0(const struct mu_state *s) { return s->index == 0 && s->paused; }

/* Pausad håller pkspelare inte ljudkortet: paus stänger ljudutgången, resume öppnar den igen
 * och fortsätter från samma position. Tillståndet utåt är som förut: pausad, samma spår, titel,
 * position och längd. Radio börjar om strömmen. */
static void test_pause_releases_ao(const char *fakedir)
{
	char dir[PATH_MAX], aof[300];
	if (!realpath(fakedir, dir)) {
		printf("test_spelare: ingen falsk libmpv i %s\n", fakedir);
		failed++;
		return;
	}
	snprintf(aof, sizeof(aof), "%s/ao", tmp);
	unlink(aof);
	setenv("LD_LIBRARY_PATH", dir, 1);
	setenv("FAKE_MPV_AO", aof, 1);
	int conn[2];
	pid_t pid = start_spelare(conn, 2);
	unsetenv("LD_LIBRARY_PATH");
	unsetenv("FAKE_MPV_AO");
	int fd = conn[0], sub = conn[1];
	CHECK(fd >= 0 && sub >= 0);
	if (fd < 0 || sub < 0)
		return;
	CHECK(!strncmp(ask(sub, "subscribe"), "{", 1));

	struct mu_playlist l = { 0 };
	mu_playlist_add(&l, "Ett", "Artisten", "/finns/inte/1.flac", "local");
	mu_playlist_add(&l, "Två", "", "/finns/inte/2.flac", "local");
	char *play = mu_cmd_play(&l, 0);
	CHECK(!strcmp(ask(fd, play), "ok"));
	free(play);
	mu_playlist_clear(&l);
	struct mu_state s = { 0 };
	CHECK(wait_state(sub, &s, plays_0, 5000) == 0);
	mu_state_clear(&s);
	int opens, open;
	ao_read(aof, &opens, &open);
	CHECK(opens == 1 && open == 1);

	/* pause: ljudutgången stängd, tillståndet pausat på samma ställe. */
	CHECK(!strcmp(ask(fd, "pause"), "ok"));
	CHECK(wait_state(sub, &s, paused_0, 2000) == 0);
	double p0 = s.pos;
	CHECK(p0 >= 2 && p0 < 5);
	CHECK(s.dur > 39 && s.dur < 41);
	CHECK(s.title && !strcmp(s.title, "Ett") && s.sub && !strcmp(s.sub, "Artisten"));
	mu_state_clear(&s);
	ao_read(aof, &opens, &open);
	CHECK(opens == 1 && open == 0);
	if (open)
		printf("test_spelare: pausad, ljudutgången: %d öppningar, öppen %d\n", opens, open);
	usleep(1200000);
	CHECK(ask_state(fd, &s) == 0 && paused_0(&s) && s.pos - p0 < 0.1 && s.pos - p0 > -0.1);
	CHECK(s.dur > 39 && s.dur < 41 && s.count == 2);
	mu_state_clear(&s);

	/* resume: öppen igen, från samma position. */
	CHECK(!strcmp(ask(fd, "resume"), "ok"));
	CHECK(wait_state(sub, &s, plays_0, 3000) == 0);
	CHECK(s.pos >= p0 - 0.1 && s.pos < p0 + 3);
	mu_state_clear(&s);
	ao_read(aof, &opens, &open);
	CHECK(opens == 2 && open == 1);

	/* toggle gör samma sak. */
	CHECK(!strcmp(ask(fd, "toggle"), "ok"));
	CHECK(wait_state(sub, &s, paused_0, 2000) == 0);
	p0 = s.pos;
	mu_state_clear(&s);
	ao_read(aof, &opens, &open);
	CHECK(opens == 2 && open == 0);
	CHECK(!strcmp(ask(fd, "toggle"), "ok"));
	CHECK(wait_state(sub, &s, plays_0, 3000) == 0);
	CHECK(s.pos >= p0 - 0.1);
	mu_state_clear(&s);
	ao_read(aof, &opens, &open);
	CHECK(opens == 3 && open == 1);

	/* Radio: paus stänger, resume startar strömmen igen. */
	struct mu_playlist rl = { 0 };
	mu_playlist_add(&rl, "P3", "", "/finns/inte/p3", "radio");
	play = mu_cmd_play(&rl, 0);
	CHECK(!strcmp(ask(fd, play), "ok"));
	free(play);
	mu_playlist_clear(&rl);
	CHECK(wait_state(sub, &s, plays_0, 5000) == 0);
	mu_state_clear(&s);
	CHECK(!strcmp(ask(fd, "pause"), "ok"));
	CHECK(wait_state(sub, &s, paused_0, 2000) == 0);
	CHECK(s.title && !strcmp(s.title, "P3") && s.src && !strcmp(s.src, "radio") && s.dur == 0);
	mu_state_clear(&s);
	ao_read(aof, &opens, &open);
	CHECK(open == 0);
	CHECK(!strcmp(ask(fd, "resume"), "ok"));
	CHECK(wait_state(sub, &s, playing_1s, 3000) == 0);
	mu_state_clear(&s);
	ao_read(aof, &opens, &open);
	CHECK(open == 1);

	CHECK(!strcmp(ask(fd, "stop"), "ok"));
	ao_read(aof, &opens, &open);
	CHECK(open == 0);
	kill(pid, SIGTERM);
	int wst;
	waitpid(pid, &wst, 0);
	CHECK(exited_ok(wst, "pkspelare med falsk libmpv (paus)"));
	close(fd);
	close(sub);
}

/* pkspelare avslutade (status 0) inom ms? Annars lever den: false. */
static bool exits_within(pid_t pid, int ms, const char *what)
{
	int wst;
	for (long end = now_ms() + ms; now_ms() < end; usleep(20000))
		if (waitpid(pid, &wst, WNOHANG) == pid)
			return exited_ok(wst, what);
	return false;
}

/* 'release' (en annan app vill ha ljudet): pkspelare pausar, sparar och avslutar, så att libmpv
 * släpps; en ny pkspelare fortsätter pausad på samma spår och position. Samma sak när mpv varit
 * laddad utan att spela i --release-after s; utan laddad mpv (nystartad) avslutar den inte. */
static void test_release(const char *fakedir)
{
	char dir[PATH_MAX], aof[300];
	if (!realpath(fakedir, dir)) {
		printf("test_spelare: ingen falsk libmpv i %s\n", fakedir);
		failed++;
		return;
	}
	snprintf(aof, sizeof(aof), "%s/ao", tmp);
	unlink(aof);
	setenv("LD_LIBRARY_PATH", dir, 1);
	setenv("FAKE_MPV_AO", aof, 1);
	int conn[2];
	pid_t pid = start_spelare(conn, 2);
	int fd = conn[0], sub = conn[1];
	CHECK(fd >= 0 && sub >= 0);
	if (fd < 0 || sub < 0)
		return;
	CHECK(!strncmp(ask(sub, "subscribe"), "{", 1));
	struct mu_playlist l = { 0 };
	mu_playlist_add(&l, "Ett", "", "/finns/inte/1.flac", "local");
	mu_playlist_add(&l, "Två", "", "/finns/inte/2.flac", "local");
	char *play = mu_cmd_play(&l, 1);
	CHECK(!strcmp(ask(fd, play), "ok"));
	free(play);
	struct mu_state s = { 0 };
	CHECK(wait_state(sub, &s, plays_1, 5000) == 0);
	mu_state_clear(&s);

	/* Spelar: release pausar och avslutar, ljudutgången stängd. */
	CHECK(!strcmp(ask(fd, "release"), "ok"));
	CHECK(exits_within(pid, 3000, "pkspelare efter release (spelade)"));
	char buf[256];
	CHECK(hear(sub, buf, sizeof(buf), 1000) < 0); /* förbindelsen stängd */
	close(fd);
	close(sub);
	int opens, open;
	ao_read(aof, &opens, &open);
	CHECK(opens == 1 && open == 0);

	/* En ny fortsätter pausad på samma spår och ungefär samma position, utan libmpv. */
	pid = start_spelare(conn, 2);
	fd = conn[0];
	sub = conn[1];
	CHECK(ask_state(fd, &s) == 0);
	CHECK(s.index == 1 && s.paused && s.count == 2 && s.pos >= 2 && s.pos < 5);
	CHECK(s.title && !strcmp(s.title, "Två"));
	double at = s.pos;
	mu_state_clear(&s);
	/* Nystartad utan libmpv: release avslutar den också (inget att släppa, men samma svar). */
	CHECK(!strcmp(ask(fd, "release"), "ok"));
	CHECK(exits_within(pid, 3000, "pkspelare efter release (nystartad)"));
	close(fd);
	close(sub);

	/* --release-after 1: spelar den går den inte; pausad avslutar den efter 1 s. */
	release_after = "1";
	pid = start_spelare(conn, 2);
	fd = conn[0];
	sub = conn[1];
	CHECK(!exits_within(pid, 1500, "pkspelare utan libmpv, --release-after 1")); /* inget laddat */
	CHECK(!strncmp(ask(sub, "subscribe"), "{", 1));
	CHECK(!strcmp(ask(fd, "resume"), "ok"));
	CHECK(wait_state(sub, &s, plays_1, 5000) == 0);
	CHECK(s.pos >= at - 0.1);
	mu_state_clear(&s);
	CHECK(kill(pid, 0) == 0); /* spelat i över en sekund */
	CHECK(!strcmp(ask(fd, "pause"), "ok"));
	long t0 = now_ms();
	CHECK(exits_within(pid, 3000, "pkspelare pausad, --release-after 1"));
	long waited = now_ms() - t0;
	printf("test_spelare: pausad, avslutade efter %ld ms (--release-after 1)\n", waited);
	CHECK(waited >= 800);
	close(fd);
	close(sub);
	release_after = NULL;
	ao_read(aof, &opens, &open);
	CHECK(open == 0);

	pid = start_spelare(conn, 1);
	CHECK(ask_state(conn[0], &s) == 0 && s.index == 1 && s.paused);
	mu_state_clear(&s);
	unsetenv("LD_LIBRARY_PATH");
	unsetenv("FAKE_MPV_AO");
	kill(pid, SIGTERM);
	int wst;
	waitpid(pid, &wst, 0);
	CHECK(exited_ok(wst, "pkspelare efter release-testet"));
	close(conn[0]);
	mu_playlist_clear(&l);
}

/* Giltig UTF-8 (strikt: inga överlånga, surrogat eller över U+10FFFF). */
static bool utf8_ok(const char *str)
{
	for (const unsigned char *p = (const unsigned char *)str; *p;) {
		uint32_t c = *p;
		int n = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;
		if (n < 0)
			return false;
		c &= n ? 0x3f >> n : 0x7f;
		for (int i = 1; i <= n; i++) {
			if ((p[i] & 0xc0) != 0x80)
				return false;
			c = c << 6 | (p[i] & 0x3f);
		}
		if ((n == 2 && (c < 0x800 || (c >= 0xd800 && c < 0xe000))) || (n == 3 && (c < 0x10000 || c > 0x10ffff)))
			return false;
		p += n + 1;
	}
	return true;
}

#define TITLE "Låt – Artist"
static bool radio_titled(const struct mu_state *s)
{
	return s->index == 0 && !s->paused && s->media_title && !strcmp(s->media_title, TITLE);
}

/* Pausad är mpv stoppad och dess titel borta (fake_mpv frigör sina strängar): tillståndet ska
 * ändå vara giltig UTF-8, och titeln antingen kvar eller null, aldrig frigjort minne. */
static void test_pause_keeps_title(const char *fakedir)
{
	char dir[PATH_MAX];
	if (!realpath(fakedir, dir)) {
		printf("test_spelare: ingen falsk libmpv i %s\n", fakedir);
		failed++;
		return;
	}
	setenv("LD_LIBRARY_PATH", dir, 1);
	setenv("FAKE_MPV_TITLE", TITLE, 1);
	int conn[2];
	pid_t pid = start_spelare(conn, 2);
	unsetenv("LD_LIBRARY_PATH");
	unsetenv("FAKE_MPV_TITLE");
	int fd = conn[0], sub = conn[1];
	CHECK(fd >= 0 && sub >= 0);
	if (fd < 0 || sub < 0)
		return;
	CHECK(!strncmp(ask(sub, "subscribe"), "{", 1));

	struct mu_playlist l = { 0 };
	mu_playlist_add(&l, "P3", "", "/finns/inte/p3", "radio");
	mu_playlist_add(&l, "Ett", "", "/finns/inte/1.flac", "local");
	char *play = mu_cmd_play(&l, 0);
	CHECK(!strcmp(ask(fd, play), "ok"));
	free(play);
	mu_playlist_clear(&l);
	struct mu_state s = { 0 };
	CHECK(wait_state(sub, &s, radio_titled, 3000) == 0);
	mu_state_clear(&s);

	for (int round = 0; round < 2; round++) {
		CHECK(!strcmp(ask(fd, round ? "toggle" : "pause"), "ok"));
		CHECK(wait_state(sub, &s, paused_0, 2000) == 0);
		mu_state_clear(&s);
		usleep(300000); /* mpv:s händelser efter stop har kommit fram */
		const char *r = ask(fd, "state");
		CHECK(r[0] == '{' && utf8_ok(r));
		CHECK(mu_state_parse(r, strlen(r), &s) == 0 && paused_0(&s));
		CHECK(!s.media_title || !strcmp(s.media_title, TITLE));
		if (s.media_title && strcmp(s.media_title, TITLE))
			printf("test_spelare: pausad, state: %s\n", r);
		mu_state_clear(&s);
		CHECK(!strcmp(ask(fd, "resume"), "ok"));
		CHECK(wait_state(sub, &s, radio_titled, 3000) == 0);
		mu_state_clear(&s);
	}

	CHECK(!strcmp(ask(fd, "stop"), "ok"));
	kill(pid, SIGTERM);
	int wst;
	waitpid(pid, &wst, 0);
	CHECK(exited_ok(wst, "pkspelare med falsk libmpv (titel)"));
	close(fd);
	close(sub);
}

int main(int argc, char **argv)
{
	bin = argc > 1 ? argv[1] : "../pkspelare";
	const char *t = getenv("TMPDIR");
	snprintf(tmp, sizeof(tmp), "%s/pkspelare-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmp))
		return 2;
	snprintf(sock, sizeof(sock), "%s/pkspelare", tmp);
	snprintf(statef, sizeof(statef), "%s/state/pkspelare.json", tmp);
	snprintf(errlog, sizeof(errlog), "%s/stderr.log", tmp);
	snprintf(wav, sizeof(wav), "%s/ton med mellanslag.wav", tmp);
	write_wav(wav, 40);

	int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	real = probe >= 0;
	if (probe >= 0)
		close(probe);
	else
		printf("test_spelare: unix-socketar går inte att skapa (%s, sandlåda?): socketpairs i stället\n",
		       strerror(errno));

	int conn[2];
	pid_t pid = start_spelare(conn, 2);
	int fd = conn[0], sub = conn[1];
	CHECK(fd >= 0 && sub >= 0);
	if (fd < 0 || sub < 0)
		return 1;
	struct stat st;
	int wst;
	if (real) {
		CHECK(peer_pid(fd) == pid);
		CHECK(stat(sock, &st) == 0 && (st.st_mode & 0777) == 0600);
		/* En andra pkspelare på samma socket avslutar direkt. */
		pid_t second = start_spelare(NULL, 0);
		waitpid(second, &wst, 0);
		CHECK(WIFEXITED(wst) && WEXITSTATUS(wst) == 0);
	}

	/* Tomt från början; fel kommando ger 'err'. */
	struct mu_state s = { 0 };
	CHECK(ask_state(fd, &s) == 0 && s.index == -1 && s.count == 0);
	mu_state_clear(&s);
	CHECK(!strncmp(ask(fd, "spela"), "err ", 4));
	CHECK(!strncmp(ask(fd, "seek x"), "err ", 4));
	CHECK(!strcmp(ask(fd, "toggle"), "ok")); /* inget att spela: gör inget */

	/* Prenumerera i en andra anslutning, spela från den första. */
	CHECK(!strncmp(ask(sub, "subscribe"), "{", 1));
	struct mu_playlist l = { 0 };
	mu_playlist_add(&l, "Ton", "Testaren", wav, "local");
	mu_playlist_add(&l, "Hemlig", "", "http://127.0.0.1:9/ström?api_key=HEMLIG", "jellyfin");
	char *play = mu_cmd_play(&l, 0);
	CHECK(!strcmp(ask(fd, play), "ok"));
	free(play);
	CHECK(wait_state(sub, &s, playing_1s, 5000) == 0);
	CHECK(s.title && !strcmp(s.title, "Ton"));
	CHECK(s.sub && !strcmp(s.sub, "Testaren"));
	CHECK(s.count == 2);
	CHECK(s.dur > 39 && s.dur < 41);

	/* Medan det spelar: en rad per sekund, inte fler. */
	char buf[8192];
	int lines = 0;
	for (long end = now_ms() + 3000; now_ms() < end;)
		lines += hear(sub, buf, sizeof(buf), (int)(end - now_ms())) > 0;
	printf("pkspelare: %d tillståndsrader på 3 s\n", lines);
	CHECK(lines >= 2 && lines <= 4);

	/* Paus: rapporteras, och positionen står still. */
	CHECK(!strcmp(ask(fd, "pause"), "ok"));
	CHECK(wait_state(sub, &s, is_paused, 2000) == 0);
	double p0 = s.pos;
	CHECK(hear(sub, buf, sizeof(buf), 1500) < 0); /* inga rader medan den är pausad */
	mu_state_clear(&s);
	CHECK(ask_state(fd, &s) == 0 && s.paused && s.pos - p0 < 0.1);
	mu_state_clear(&s);
	/* Tillståndsfilen: 0600, med listan. */
	CHECK(stat(statef, &st) == 0 && (st.st_mode & 0777) == 0600);

	/* Hopp, och fortsätt. */
	CHECK(!strcmp(ask(fd, "seek 10"), "ok"));
	CHECK(!strcmp(ask(fd, "resume"), "ok"));
	CHECK(wait_state(sub, &s, after_10, 3000) == 0);
	CHECK(!strcmp(ask(fd, "volume 30"), "ok"));
	mu_state_clear(&s);
	CHECK(ask_state(fd, &s) == 0 && s.volume == 30);
	mu_state_clear(&s);

	/* Avsluta (SIGTERM) mitt i: en ny pkspelare har samma lista, pausad på samma ställe. */
	struct mu_state before;
	ask_state(fd, &before);
	kill(pid, SIGTERM);
	waitpid(pid, &wst, 0);
	CHECK(WIFEXITED(wst) && WEXITSTATUS(wst) == 0);
	CHECK(access(sock, F_OK) != 0); /* socketen togs bort (eller fanns aldrig) */
	close(fd);
	close(sub);
	pid = start_spelare(conn, 2);
	fd = conn[0];
	sub = conn[1];
	CHECK(ask_state(fd, &s) == 0);
	CHECK(s.index == 0 && s.paused && s.count == 2);
	CHECK(s.title && !strcmp(s.title, "Ton"));
	CHECK(s.pos > before.pos - 1 && s.pos < before.pos + 1);
	printf("pkspelare: sparad position %.1f s, före %.1f s\n", s.pos, before.pos);
	mu_state_clear(&before);
	double saved = s.pos;
	mu_state_clear(&s);
	ask(sub, "subscribe");
	CHECK(!strcmp(ask(fd, "toggle"), "ok")); /* startar mpv, från den sparade positionen */
	CHECK(wait_state(sub, &s, playing_1s, 5000) == 0);
	CHECK(s.pos >= saved - 0.5);

	/* Nästa spår går inte att öppna: felet med namnet, aldrig adressen. */
	all_n = 0;
	CHECK(!strcmp(ask(fd, "next"), "ok"));
	CHECK(wait_state(sub, &s, has_error, 5000) == 0);
	CHECK(s.error_title && !strcmp(s.error_title, "Hemlig"));
	mu_state_clear(&s);
	wait_state(sub, &s, any, 500);
	mu_state_clear(&s);
	CHECK(ask_state(fd, &s) == 0 && !s.error); /* felet rapporteras en gång */
	mu_state_clear(&s);

	/* Radio är direktsändning: ingen längd, och seek gör inget. */
	struct mu_playlist rl = { 0 };
	mu_playlist_add(&rl, "P3", "", wav, "radio");
	play = mu_cmd_play(&rl, 0);
	CHECK(!strcmp(ask(fd, play), "ok"));
	free(play);
	mu_playlist_clear(&rl);
	CHECK(wait_state(sub, &s, playing_1s, 5000) == 0);
	CHECK(s.src && !strcmp(s.src, "radio") && s.dur == 0);
	mu_state_clear(&s);
	CHECK(!strcmp(ask(fd, "seek 30"), "ok"));
	CHECK(wait_state(sub, &s, any, 1500) == 0);
	CHECK(s.dur == 0 && s.pos < 10);
	mu_state_clear(&s);

	/* stop: tomt, och tillståndsfilen borta. */
	CHECK(!strcmp(ask(fd, "stop"), "ok"));
	CHECK(ask_state(fd, &s) == 0 && s.index == -1 && s.count == 0);
	mu_state_clear(&s);
	CHECK(access(statef, F_OK) != 0);

	kill(pid, SIGTERM);
	waitpid(pid, &wst, 0);
	close(fd);
	close(sub);

	char log[8192] = "";
	FILE *lf = fopen(errlog, "r");
	size_t n = lf ? fread(log, 1, sizeof(log) - 1, lf) : 0;
	log[n] = 0;
	if (lf)
		fclose(lf);
	printf("pkspelare stderr:\n%s", log);
	CHECK(strstr(log, "pkspelare: kunde inte spela \"Hemlig\": ") != NULL);
	CHECK(!strstr(log, "HEMLIG") && !strstr(log, "api_key") && !strstr(log, "127.0.0.1"));
	CHECK(!strstr(all, "HEMLIG") && !strstr(all, "api_key"));
	mu_playlist_clear(&l);

	if (argc > 2) {
		test_ao_busy(argv[2]);
		test_pause_releases_ao(argv[2]);
		test_pause_keeps_title(argv[2]);
		test_release(argv[2]);
	}

	int failed_before = failed;
	test_activation();
	if (failed > failed_before) {
		/* pkspelares stderr under aktiveringen (efter det som skrevs ut ovan). */
		lf = fopen(errlog, "r");
		n = lf ? fread(log, 1, sizeof(log) - 1, lf) : 0;
		log[n] = 0;
		if (lf)
			fclose(lf);
		printf("pkspelare stderr (hela):\n%s", log);
	}

	char cmd[300];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmp);
	if (system(cmd))
		fprintf(stderr, "kunde inte ta bort %s\n", tmp);
	printf("test_spelare: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
