/*
 * Värdtester för pkpush: push.conf och token-filen, registreringarna och state-filen, ntfy-strömmens
 * tolkning (inspelad JSON i fixtures/), protokollet över socketpairs med en falsk 'wake', 'wake'
 * till ett falskt skal, strömmen mot en falsk ntfy-server (lokal TCP i en barnprocess:
 * meddelanden, återanslutning med since, keepalive-tiden, HTTP-fel), och sist hela pkpush mot
 * samma falska server.
 *
 *   test_pkpush TESTKATALOG PKPUSH
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "conf.h"
#include "ntfy.h"
#include "srv.h"
#include "state.h"
#include "stream.h"
#include "wake.h"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

#define CHECK_EQ(a, b)                                                                                    \
	do {                                                                                              \
		long long _a = (a), _b = (b);                                                             \
		checks++;                                                                                 \
		if (_a != _b) {                                                                           \
			failed++;                                                                         \
			fprintf(stderr, "%s:%d: FEL: %s = %lld, väntade %lld\n", __FILE__, __LINE__, #a, _a, _b); \
		}                                                                                         \
	} while (0)

#define CHECK_STR(a, b)                                                                                     \
	do {                                                                                                \
		const char *_a = (a), *_b = (b);                                                            \
		checks++;                                                                                   \
		if (strncmp(_a, _b, strlen(_b))) {                                                          \
			failed++;                                                                           \
			fprintf(stderr, "%s:%d: FEL: '%s' börjar inte med '%s'\n", __FILE__, __LINE__, _a, _b); \
		}                                                                                           \
	} while (0)

static char tmpdir[128];
static const char *testdir;

static uint64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

static void write_file(const char *path, const char *text, mode_t mode)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (fd >= 0) {
		if (write(fd, text, strlen(text)) < 0)
			perror(path);
		fchmod(fd, mode);
		close(fd);
	}
}

static char *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	static char buf[65536];
	*len = fread(buf, 1, sizeof(buf) - 1, f);
	buf[*len] = 0;
	fclose(f);
	return buf;
}

/* --- push.conf och token --- */

static void test_conf(void)
{
	char *err = NULL;
	size_t errlen = 0;
	FILE *ef = open_memstream(&err, &errlen);
	struct pp_conf c;
	pp_conf_parse(&c, "# kommentar\n server = https://ntfy.example.org// \ntoken_file = ~/tok\nkeepalive=60\n"
			  "utan lika\nkeepalive = 5\nserver = ftp://x\nokänd = 1\nwake_sock=relativ\n",
		      "/home/p", ef);
	fclose(ef);
	CHECK(!strcmp(c.server, "https://ntfy.example.org"));
	CHECK(!strcmp(c.token_file, "/home/p/tok"));
	CHECK_EQ(c.keepalive_s, 60);
	CHECK(!strcmp(c.wake_sock, PP_WAKE_SOCK));
	CHECK(strstr(err, "push.conf:5: saknar '='"));
	CHECK(strstr(err, "push.conf:6: keepalive"));
	CHECK(strstr(err, "push.conf:7: server ska börja med https://"));
	CHECK(strstr(err, "push.conf:8: okänd nyckel"));
	CHECK(strstr(err, "push.conf:9: wake_sock"));
	free(err);
	pp_conf_parse(&c, "wake_sock =\n", NULL, NULL);
	CHECK(!c.wake_sock[0] && !c.server[0] && c.keepalive_s == PP_KEEPALIVE_S);
	char path[256];
	snprintf(path, sizeof(path), "%s/finns-inte.conf", tmpdir);
	CHECK_EQ(pp_conf_load(&c, path, NULL, NULL), 0);

	/* Token: bara 0600 och vår; innehållet syns aldrig i loggen. */
	snprintf(path, sizeof(path), "%s/token", tmpdir);
	const char *secret = "tk_hemlighet123";
	char tok[PP_TOKEN_MAX];
	err = NULL;
	ef = open_memstream(&err, &errlen);
	write_file(path, "tk_hemlighet123\n", 0644);
	CHECK_EQ(pp_token_read(path, tok, sizeof(tok), ef), -1);
	CHECK(!tok[0]);
	write_file(path, "tk_hemlighet123\n", 0640);
	CHECK_EQ(pp_token_read(path, tok, sizeof(tok), ef), -1);
	write_file(path, "tk hemlighet123\n", 0600);
	CHECK_EQ(pp_token_read(path, tok, sizeof(tok), ef), -1); /* mellanslag: hör inte hemma i en header */
	write_file(path, "\n", 0600);
	CHECK_EQ(pp_token_read(path, tok, sizeof(tok), ef), -1);
	snprintf(path, sizeof(path), "%s/token-saknas", tmpdir);
	CHECK_EQ(pp_token_read(path, tok, sizeof(tok), ef), -1);
	snprintf(path, sizeof(path), "%s/token", tmpdir);
	write_file(path, "tk_hemlighet123\r\n", 0600);
	CHECK_EQ(pp_token_read(path, tok, sizeof(tok), ef), 0);
	CHECK(!strcmp(tok, secret));
	fclose(ef);
	CHECK(strstr(err, "chmod 600"));
	CHECK(!strstr(err, "hemlighet"));
	free(err);
}

/* --- registreringar och state-filen --- */

static void test_state(void)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/pkpush.json", tmpdir);
	struct pp_state s;
	CHECK_EQ(pp_state_load(&s, path, stderr), 0); /* saknas: tomt */
	CHECK_EQ(s.n, 0);
	CHECK(pp_appid_ok("org.ex.App_1-2") && !pp_appid_ok("") && !pp_appid_ok("a b") && !pp_appid_ok("å"));
	char longid[PP_APPID_MAX + 1];
	memset(longid, 'a', PP_APPID_MAX);
	longid[PP_APPID_MAX] = 0;
	CHECK(!pp_appid_ok(longid));
	longid[PP_APPID_MAX - 1] = 0;
	CHECK(pp_appid_ok(longid));
	CHECK_EQ(pp_state_register(&s, "a b"), -1);
	CHECK_EQ(pp_state_register(&s, "org.ex.chatt"), 0);
	CHECK_EQ(pp_state_register(&s, "org.ex.post"), 1);
	CHECK_EQ(pp_state_register(&s, "org.ex.chatt"), 0); /* samma ämne igen */
	CHECK_EQ(s.n, 2);
	CHECK(strlen(s.r[0].topic) == 2 + PP_TOPIC_RAND && !strncmp(s.r[0].topic, "up", 2));
	CHECK(strcmp(s.r[0].topic, s.r[1].topic));
	char ep[256], want[256];
	pp_state_endpoint(&s, 0, "https://ntfy.example.org", ep, sizeof(ep));
	snprintf(want, sizeof(want), "https://ntfy.example.org/%s?up=1", s.r[0].topic);
	CHECK(!strcmp(ep, want));
	CHECK_EQ(pp_state_find_topic(&s, s.r[1].topic), 1);
	CHECK_EQ(pp_state_find_topic(&s, "upfinnsinte"), -1);
	snprintf(s.since, sizeof(s.since), "hJ3kLm9PqR2s");
	CHECK_EQ(pp_state_save(&s, stderr), 0);
	struct stat st;
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
	struct pp_state t;
	CHECK_EQ(pp_state_load(&t, path, stderr), 0);
	CHECK_EQ(t.n, 2);
	CHECK(!strcmp(t.r[1].app, "org.ex.post") && !strcmp(t.r[1].topic, s.r[1].topic));
	CHECK(!strcmp(t.since, "hJ3kLm9PqR2s"));
	CHECK_EQ(pp_state_unregister(&t, "org.ex.chatt"), 0);
	CHECK_EQ(pp_state_unregister(&t, "org.ex.chatt"), -1);
	CHECK(t.n == 1 && !strcmp(t.r[0].app, "org.ex.post"));
	/* Trasiga poster hoppas över, trasig fil: tomt. */
	write_file(path, "{\"since\":\"a b\",\"apps\":[{\"app\":\"ok.app\",\"topic\":\"up12345678901234\"},"
			 "{\"app\":\"x y\",\"topic\":\"up12345678901234\"},{\"app\":\"kort\",\"topic\":\"up1\"},"
			 "{\"app\":\"ok.app\",\"topic\":\"upABCDEFGHIJKLMN\"}]}", 0600);
	CHECK_EQ(pp_state_load(&t, path, NULL), 0);
	CHECK(t.n == 1 && !strcmp(t.r[0].topic, "up12345678901234") && !t.since[0]);
	write_file(path, "{trasig", 0600);
	CHECK_EQ(pp_state_load(&t, path, NULL), -1);
	CHECK_EQ(t.n, 0);
	/* Full lista. */
	for (int i = 0; i < PP_APPS_MAX; i++) {
		char id[16];
		snprintf(id, sizeof(id), "app%d", i);
		CHECK_EQ(pp_state_register(&t, id), i);
	}
	CHECK_EQ(pp_state_register(&t, "en.till"), -1);
	unlink(path);
}

/* --- ntfy-strömmen --- */

static struct {
	struct pp_ntfy_event ev[16];
	char id[16][32], topic[16][64], body[16][256];
	int n;
} E;

static void on_ev(void *data, const struct pp_ntfy_event *ev)
{
	(void)data;
	if (E.n == 16)
		return;
	E.ev[E.n] = *ev;
	snprintf(E.id[E.n], 32, "%s", ev->id);
	snprintf(E.topic[E.n], 64, "%s", ev->topic);
	memcpy(E.body[E.n], ev->body, ev->body_len < 256 ? ev->body_len : 255);
	E.n++;
}

static void test_ntfy(void)
{
	char path[512];
	size_t len;
	snprintf(path, sizeof(path), "%s/fixtures/ntfy-stream.json", testdir);
	char *text = slurp(path, &len);
	CHECK(text != NULL);
	if (!text)
		return;
	/* Hela på en gång, en byte i taget, och i bitar om 7: samma händelser. */
	size_t chunks[] = { 0, 1, 7 };
	for (int c = 0; c < 3; c++) {
		memset(&E, 0, sizeof(E));
		struct pp_ntfy p;
		pp_ntfy_init(&p, on_ev, NULL);
		size_t step = chunks[c] ? chunks[c] : len;
		for (size_t i = 0; i < len; i += step)
			pp_ntfy_feed(&p, text + i, i + step > len ? len - i : step);
		CHECK_EQ(E.n, 6);
		CHECK_EQ(p.bad, 1); /* 'inte json' */
		CHECK(E.ev[0].type == PP_NTFY_OPEN && E.ev[1].type == PP_NTFY_KEEPALIVE);
		CHECK(E.ev[2].type == PP_NTFY_MESSAGE && !strcmp(E.id[2], "hJ3kLm9PqR2s"));
		CHECK(!strcmp(E.topic[2], "upAbCdEfGhIjKlMn") && E.ev[2].priority == 3);
		const char *want = "{\"type\":\"msg\",\"text\":\"Hej åäö 😀\\n\"}";
		CHECK_EQ(E.ev[2].body_len, strlen(want));
		CHECK(!strcmp(E.body[2], want));
		/* base64: exakt de byte som skickades. */
		const unsigned char bin[] = { 0, 1, 2, 0xfd, 0xfe, 0xff };
		CHECK(E.ev[3].type == PP_NTFY_MESSAGE && E.ev[3].priority == 5 && E.ev[3].body_len == 6);
		CHECK(!memcmp(E.body[3], bin, 6));
		CHECK(E.ev[4].type == PP_NTFY_OTHER && E.ev[4].body_len == 0);
		CHECK(!strcmp(E.body[5], "rad1\r\nrad2\ttab") && E.ev[5].priority == 4);
	}
	/* En halv rad slängs vid reset (ny anslutning); en för lång rad hoppas över. */
	memset(&E, 0, sizeof(E));
	struct pp_ntfy p;
	pp_ntfy_init(&p, on_ev, NULL);
	pp_ntfy_feed(&p, "{\"event\":\"mess", 14);
	pp_ntfy_reset(&p);
	pp_ntfy_feed(&p, "{\"event\":\"keepalive\"}\n", 22);
	CHECK(E.n == 1 && E.ev[0].type == PP_NTFY_KEEPALIVE);
	static char big[PP_NTFY_LINE_MAX + 100];
	memset(big, 'x', sizeof(big));
	pp_ntfy_feed(&p, big, sizeof(big));
	pp_ntfy_feed(&p, "\n{\"event\":\"open\"}\n", 18);
	CHECK(E.n == 2 && E.ev[1].type == PP_NTFY_OPEN && p.bad == 1);
	unsigned char out[16];
	CHECK_EQ(pp_base64_decode("aGVq", 4, out), 3);
	CHECK(!memcmp(out, "hej", 3));
	CHECK_EQ(pp_base64_decode("aGU=", 4, out), 2);
	CHECK_EQ(pp_base64_decode("a*", 2, out), -1);
	/* Trasig escape och trasig base64: raden räknas som fel, ingen händelse. */
	memset(&E, 0, sizeof(E));
	pp_ntfy_init(&p, on_ev, NULL);
	const char *bad = "{\"event\":\"message\",\"message\":\"\\u12\"}\n"
			  "{\"event\":\"message\",\"message\":\"**\",\"encoding\":\"base64\"}\n";
	pp_ntfy_feed(&p, bad, strlen(bad));
	CHECK_EQ(E.n, 0);
	CHECK_EQ(p.bad, 2);
}

/* --- protokollet --- */

static struct {
	char app[8][PP_APPID_MAX];
	bool high[8];
	int n, topics;
} W;

static int fake_wake(void *data, const char *app, bool high)
{
	(void)data;
	if (W.n < 8) {
		snprintf(W.app[W.n], PP_APPID_MAX, "%s", app);
		W.high[W.n] = high;
	}
	W.n++;
	return 0;
}

static void fake_topics(void *data)
{
	(void)data;
	W.topics++;
}

static struct pp_srv S;
static uint64_t T;

static int client(void)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv))
		return -1;
	CHECK_EQ(pp_srv_add(&S, sv[0]), 0);
	return sv[1];
}

/* Skicka en rad och läs svaret (pkpush i samma tråd: svaret finns direkt). */
static const char *cmd(int fd, const char *line)
{
	static char buf[PP_REPLY_MAX + 1];
	send(fd, line, strlen(line), MSG_NOSIGNAL);
	for (int i = 0; i < PP_CLIENTS; i++)
		if (S.cl[i].fd >= 0)
			pp_srv_ready(&S, S.cl[i].fd, T);
	ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
	buf[n > 0 ? n : 0] = 0;
	return buf;
}

/* Nästa paket som väntar, "" om inget. len: dess längd. */
static const char *next(int fd, ssize_t *len)
{
	static char buf[PP_REPLY_MAX + 1];
	ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
	buf[n > 0 ? n : 0] = 0;
	if (len)
		*len = n;
	return buf;
}

static void test_srv(void)
{
	struct pp_state st = { 0 };
	snprintf(st.path, sizeof(st.path), "%s/srv.json", tmpdir);
	memset(&W, 0, sizeof(W));
	T = 1000000;
	FILE *devnull = fopen("/dev/null", "w");
	pp_srv_init(&S, &st, "", devnull);
	S.wake = fake_wake;
	S.topics = fake_topics;
	int a = client(), b = client();
	CHECK_STR(cmd(a, "register org.ex.chatt"), "fel ingen server");
	S.server = "https://ntfy.example.org";
	CHECK_STR(cmd(a, "register"), "fel register APPID");
	CHECK_STR(cmd(a, "register a/b"), "fel register APPID");
	char want[256];
	const char *r = cmd(a, "register org.ex.chatt");
	snprintf(want, sizeof(want), "ok https://ntfy.example.org/%s?up=1", st.r[0].topic);
	CHECK(!strcmp(r, want));
	CHECK_EQ(W.topics, 1);
	CHECK(!strcmp(cmd(a, "register org.ex.chatt"), want)); /* samma, ingen ny uppkoppling */
	CHECK_EQ(W.topics, 1);
	CHECK_STR(cmd(b, "register org.ex.post"), "ok https://ntfy.example.org/up");
	CHECK_EQ(W.topics, 2);
	struct stat sb;
	CHECK(stat(st.path, &sb) == 0); /* sparad */
	r = cmd(a, "list");
	CHECK_STR(r, "ok 2\norg.ex.chatt\thttps://ntfy.example.org/up");
	CHECK(strstr(r, "\norg.ex.post\t"));
	CHECK_STR(cmd(a, "hopp"), "fel okänt kommando");
	CHECK_STR(cmd(a, "listen org.ex.okänd"), "fel listen APPID");
	CHECK_STR(cmd(a, "listen org.ex.okand"), "fel org.ex.okand är inte registrerad");
	CHECK_STR(cmd(a, "status"), "ok ström=av appar=2 köade=0");

	/* Ingen lyssnar: köas, och skalet väcker appen (hög vid prioritet 4-5). */
	char chatt[PP_TOPIC_MAX], post[PP_TOPIC_MAX];
	snprintf(chatt, sizeof(chatt), "%s", st.r[0].topic);
	snprintf(post, sizeof(post), "%s", st.r[1].topic);
	pp_srv_message(&S, chatt, 3, "ett", 3, T);
	pp_srv_message(&S, chatt, 5, "tv\0a", 4, T + 1);
	pp_srv_message(&S, post, 3, "post", 4, T + 2);
	pp_srv_message(&S, "upokäntämne", 3, "x", 1, T);
	CHECK_EQ(W.n, 3);
	CHECK(!strcmp(W.app[0], "org.ex.chatt") && !W.high[0] && W.high[1] && !strcmp(W.app[2], "org.ex.post"));
	CHECK_STR(cmd(a, "status"), "ok ström=av appar=2 köade=3");
	/* listen: 'ok', sedan det som väntat, i ordning, byte för byte. */
	CHECK(!strcmp(cmd(a, "listen org.ex.chatt"), "ok"));
	ssize_t n;
	CHECK(!strcmp(next(a, &n), "push 3\nett"));
	const char *p2 = next(a, &n);
	CHECK(n == 11 && !memcmp(p2, "push 5\ntv\0a", 11));
	CHECK(!strcmp(next(a, NULL), ""));
	CHECK_STR(cmd(b, "status"), "ok ström=av appar=2 köade=1"); /* posten väntar kvar */
	/* Lyssnar: direkt dit, och skalet får ändå wake (en fryst app läser inte sin socket). */
	pp_srv_message(&S, chatt, 4, "nu", 2, T + 3);
	CHECK(!strcmp(next(a, NULL), "push 4\nnu"));
	CHECK_EQ(W.n, 4);
	CHECK(W.high[3]);
	CHECK(!strcmp(next(b, NULL), "")); /* b lyssnar inte på chatt */
	/* Två lyssnare på samma app: båda får det. */
	int c = client();
	CHECK(!strcmp(cmd(c, "listen org.ex.chatt"), "ok"));
	pp_srv_message(&S, chatt, 3, "båda", 5, T + 4);
	CHECK(!strcmp(next(a, NULL), "push 3\nbåda"));
	CHECK(!strcmp(next(c, NULL), "push 3\nbåda"));
	/* Lyssnaren går: köas igen. */
	close(c);
	close(a);
	for (int i = 0; i < PP_CLIENTS; i++)
		if (S.cl[i].fd >= 0)
			pp_srv_ready(&S, S.cl[i].fd, T);
	pp_srv_message(&S, chatt, 3, "sen", 3, T + 5);
	CHECK_STR(cmd(b, "status"), "ok ström=av appar=2 köade=2");
	/* Efter PP_QUEUE_S slängs det som väntat. */
	T += (uint64_t)PP_QUEUE_S * 1000000 + 10;
	CHECK_STR(cmd(b, "status"), "ok ström=av appar=2 köade=0");
	/* unregister: borta ur listan, kön och lyssnarna; strömmen kopplas upp igen. */
	pp_srv_message(&S, post, 3, "p", 1, T);
	CHECK_STR(cmd(b, "status"), "ok ström=av appar=2 köade=1");
	CHECK(!strcmp(cmd(b, "unregister org.ex.post"), "ok"));
	CHECK_EQ(W.topics, 3);
	CHECK_STR(cmd(b, "unregister org.ex.post"), "fel org.ex.post är inte registrerad");
	CHECK_STR(cmd(b, "status"), "ok ström=av appar=1 köade=0");
	/* Full kö: den äldsta slängs. */
	for (int i = 0; i < PP_QUEUE_MAX + 5; i++)
		pp_srv_message(&S, chatt, 3, "k", 1, T);
	CHECK(S.nq == PP_QUEUE_MAX);
	/* För många anslutningar. */
	int fds[PP_CLIENTS];
	int got = 0;
	for (int i = 0; i < PP_CLIENTS; i++) {
		int sv[2];
		socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv);
		if (pp_srv_add(&S, sv[0])) {
			CHECK_STR(next(sv[1], NULL), "fel för många");
			close(sv[1]);
			fds[i] = -1;
		} else {
			fds[i] = sv[1];
			got++;
		}
	}
	CHECK_EQ(got, PP_CLIENTS - 1); /* b är redan ansluten */
	for (int i = 0; i < PP_CLIENTS; i++)
		if (fds[i] >= 0)
			close(fds[i]);
	close(b);
	pp_srv_finish(&S);
	CHECK_EQ(S.nq, 0);
	fclose(devnull);
	unlink(st.path);
}

/* --- wake till ett falskt skal --- */

static void test_wake(void)
{
	int sv[2];
	CHECK_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv), 0);
	char reply[128], got[64];
	send(sv[1], "ok kör Chatt", strlen("ok kör Chatt"), 0); /* svaret ligger redan och väntar */
	CHECK_EQ(pp_wake_exchange(sv[0], "org.ex.chatt", true, reply, sizeof(reply)), 0);
	CHECK(!strcmp(reply, "ok kör Chatt"));
	ssize_t n = recv(sv[1], got, sizeof(got) - 1, MSG_DONTWAIT);
	got[n > 0 ? n : 0] = 0;
	CHECK(!strcmp(got, "wake org.ex.chatt hög"));
	send(sv[1], "fel ingen app med push=x", 24, 0);
	CHECK_EQ(pp_wake_exchange(sv[0], "x", false, reply, sizeof(reply)), -1);
	n = recv(sv[1], got, sizeof(got) - 1, MSG_DONTWAIT);
	got[n > 0 ? n : 0] = 0;
	CHECK(!strcmp(got, "wake x"));
	/* Inget svar: ger upp efter PP_WAKE_REPLY_MS. */
	uint64_t t = now_us();
	CHECK_EQ(pp_wake_exchange(sv[0], "x", false, reply, sizeof(reply)), -1);
	CHECK(now_us() - t >= PP_WAKE_REPLY_MS * 900ULL);
	CHECK_STR(reply, "inget svar");
	close(sv[0]);
	close(sv[1]);
	/* Inget skal: fel, ingen krasch. */
	char path[256];
	snprintf(path, sizeof(path), "%s/inget-skal.sock", tmpdir);
	FILE *devnull = fopen("/dev/null", "w");
	CHECK_EQ(pp_wake_send(path, "x", false, devnull), -1);
	CHECK_EQ(pp_wake_send("", "x", false, devnull), 0); /* avstängt */
	fclose(devnull);
}

/* --- falsk ntfy-server --- */

enum { R_STREAM, R_FORBIDDEN };

struct resp {
	int kind;
	const char *parts[6]; /* skrivs med 50 ms emellan */
	int hold_ms;          /* sedan: håll öppet så länge, stäng */
};

/* Barnet: en anslutning per svar i tur och ordning. Varje begäran (första raden och om den hade
 * en Authorization) skrivs som en rad på rfd. */
static void serve(int lfd, int rfd, const struct resp *r, int n)
{
	for (int i = 0; i < n; i++) {
		int c = accept(lfd, NULL, NULL);
		if (c < 0)
			_exit(1);
		char req[4096];
		size_t len = 0;
		while (len < sizeof(req) - 1 && !memmem(req, len, "\r\n\r\n", 4)) {
			ssize_t k = read(c, req + len, sizeof(req) - 1 - len);
			if (k <= 0)
				break;
			len += (size_t)k;
		}
		req[len] = 0;
		char line[4200];
		int l = snprintf(line, sizeof(line), "%.*s auth=%s\n", (int)strcspn(req, "\r"), req,
				 strstr(req, "Authorization: Bearer tk_test") ? "ja" : "nej");
		if (write(rfd, line, (size_t)l) < 0)
			_exit(1);
		if (r[i].kind == R_FORBIDDEN) {
			const char *h = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
			if (write(c, h, strlen(h)) < 0)
				_exit(1);
		} else {
			const char *h = "HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\nConnection: close\r\n\r\n";
			if (write(c, h, strlen(h)) < 0)
				_exit(1);
			for (int k = 0; k < 6 && r[i].parts[k]; k++) {
				usleep(50000);
				if (write(c, r[i].parts[k], strlen(r[i].parts[k])) < 0)
					break;
			}
		}
		/* Håll öppet, men inte efter att klienten gått (servern tar en anslutning i taget). */
		struct pollfd p = { c, POLLIN, 0 };
		char junk[256];
		for (uint64_t end = now_us() + (uint64_t)r[i].hold_ms * 1000; now_us() < end;)
			if (poll(&p, 1, 20) > 0 && read(c, junk, sizeof(junk)) <= 0)
				break;
		close(c);
	}
	_exit(0);
}

/* Lyssna på 127.0.0.1, en ledig port. -1 om det inte går. */
static int tcp_listen(int *port)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t len = sizeof(a);
	if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 4) ||
	    getsockname(fd, (struct sockaddr *)&a, &len)) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	*port = ntohs(a.sin_port);
	return fd;
}

static pid_t start_server(const struct resp *r, int n, int *port, int *rfd)
{
	int lfd = tcp_listen(port), p[2];
	if (lfd < 0 || pipe2(p, O_CLOEXEC))
		return -1;
	pid_t pid = fork();
	if (pid == 0) {
		close(p[0]);
		serve(lfd, p[1], r, n);
	}
	close(lfd);
	close(p[1]);
	fcntl(p[0], F_SETFL, O_NONBLOCK);
	*rfd = p[0];
	return pid;
}

/* Begäranden servern sett hittills, en per rad. */
static char reqs[8192];
static void read_reqs(int rfd)
{
	size_t len = strlen(reqs);
	ssize_t n = read(rfd, reqs + len, sizeof(reqs) - 1 - len);
	if (n > 0)
		reqs[len + (size_t)n] = 0;
}

static struct {
	char topic[8][PP_TOPIC_MAX], body[8][64];
	int prio[8], n;
} M;

static void on_stream_msg(void *data, const char *topic, int prio, const char *body, size_t len)
{
	(void)data;
	if (M.n < 8) {
		snprintf(M.topic[M.n], PP_TOPIC_MAX, "%s", topic);
		snprintf(M.body[M.n], 64, "%.*s", (int)len, body);
		M.prio[M.n] = prio;
	}
	M.n++;
}

#define STREAM_UNTIL(s, cond, ms)                                                         \
	do {                                                                              \
		uint64_t _end = now_us() + (uint64_t)(ms) * 1000;                         \
		while (!(cond) && now_us() < _end) {                                      \
			int _t = pp_stream_timeout_ms(s, now_us());                       \
			pp_stream_poll(s, NULL, 0, _t < 0 || _t > 20 ? 20 : _t);          \
			pp_stream_step(s, now_us());                                      \
		}                                                                         \
	} while (0)

static void test_stream(void)
{
	const struct resp script[] = {
		/* 1: open, ett meddelande i två bitar, keepalive, servern stänger. */
		{ R_STREAM,
		  { "{\"id\":\"o1\",\"event\":\"open\",\"topic\":\"x\"}\n",
		    "{\"id\":\"m1\",\"event\":\"message\",\"topic\":\"upAAAAAAAAAAAAAA\",\"pri",
		    "ority\":4,\"message\":\"hej\"}\n", "{\"id\":\"k1\",\"event\":\"keepalive\"}\n" },
		  0 },
		/* 2: ny anslutning med since=m1; open och sedan tyst längre än keepalive-tiden. */
		{ R_STREAM, { "{\"id\":\"o2\",\"event\":\"open\"}\n" }, 3000 },
		/* 3: 403 (fel token). */
		{ R_FORBIDDEN, { 0 }, 0 },
		/* 4: efter väntan: uppe igen. */
		{ R_STREAM, { "{\"id\":\"o4\",\"event\":\"open\"}\n", "{\"id\":\"m2\",\"event\":\"message\",\"topic\":\"upAAAAAAAAAAAAAA\",\"message\":\"igen\"}\n" }, 3000 },
	};
	int port, rfd;
	reqs[0] = 0;
	pid_t pid = start_server(script, 4, &port, &rfd);
	CHECK(pid > 0);
	if (pid <= 0) {
		printf("test_stream: kunde inte lyssna på 127.0.0.1 (sandlåda?), hoppar över\n");
		return;
	}
	char tokpath[256];
	snprintf(tokpath, sizeof(tokpath), "%s/tok", tmpdir);
	write_file(tokpath, "tk_test\n", 0600);
	struct pp_conf conf;
	char text[512];
	snprintf(text, sizeof(text), "server = http://127.0.0.1:%d\ntoken_file = %s\n", port, tokpath);
	pp_conf_parse(&conf, text, NULL, stderr);
	conf.keepalive_s = 1; /* push.conf tillåter minst 10 */
	struct pp_state st = { 0 };
	snprintf(st.r[0].app, PP_APPID_MAX, "a");
	snprintf(st.r[0].topic, PP_TOPIC_MAX, "upAAAAAAAAAAAAAA");
	snprintf(st.r[1].app, PP_APPID_MAX, "b");
	snprintf(st.r[1].topic, PP_TOPIC_MAX, "upBBBBBBBBBBBBBB");
	st.n = 2;
	memset(&M, 0, sizeof(M));
	char *log = NULL;
	size_t loglen = 0;
	FILE *lf = open_memstream(&log, &loglen);
	struct pp_stream s;
	CHECK_EQ(pp_stream_init(&s, &conf, &st, on_stream_msg, NULL, lf), 0);
	CHECK(!strcmp(pp_stream_state(&s), "av"));
	CHECK_EQ(pp_stream_timeout_ms(&s, now_us()), 0); /* koppla upp direkt */

	/* 1: meddelandet kommer fram, since sparas; servern stänger: väntar 1 s. */
	STREAM_UNTIL(&s, M.n == 1 && s.state == PP_STREAM_WAIT, 3000);
	CHECK_EQ(M.n, 1);
	CHECK(!strcmp(M.topic[0], "upAAAAAAAAAAAAAA") && !strcmp(M.body[0], "hej") && M.prio[0] == 4);
	CHECK(!strcmp(st.since, "m1"));
	CHECK(!strcmp(pp_stream_state(&s), "väntar"));
	int t = pp_stream_timeout_ms(&s, now_us());
	CHECK(t > 500 && t <= 1000);
	read_reqs(rfd);
	char want[256];
	snprintf(want, sizeof(want), "GET /upAAAAAAAAAAAAAA,upBBBBBBBBBBBBBB/json?since=%lld HTTP/1.1 auth=ja\n",
		 (long long)s.start_time);
	CHECK(!strcmp(reqs, want));

	/* 2: since=m1; tyst i mer än keepalive-tiden (1 s): ned och upp direkt. */
	STREAM_UNTIL(&s, s.connects == 3, 4000);
	CHECK_EQ(s.connects, 3);
	read_reqs(rfd);
	CHECK(strstr(reqs, "GET /upAAAAAAAAAAAAAA,upBBBBBBBBBBBBBB/json?since=m1 HTTP/1.1 auth=ja\n"));
	/* 3: 403: väntar, 1 s (backoff nollställd av keepalive-återanslutningen). */
	STREAM_UNTIL(&s, s.state == PP_STREAM_WAIT, 3000);
	CHECK(s.state == PP_STREAM_WAIT);
	/* 4: uppe igen, med nästa meddelande. */
	STREAM_UNTIL(&s, M.n == 2, 4000);
	CHECK_EQ(M.n, 2);
	CHECK(!strcmp(M.body[1], "igen"));
	CHECK(!strcmp(pp_stream_state(&s), "ansluten"));
	CHECK_EQ(s.backoff_s, 1);
	/* Ämnena ändras: ned direkt (servern har inget mer att ge: väntar sedan). */
	pp_stream_topics(&s);
	CHECK_EQ(pp_stream_timeout_ms(&s, now_us()), 0);
	st.n = 0;
	pp_stream_step(&s, now_us());
	CHECK(!strcmp(pp_stream_state(&s), "av")); /* inga ämnen: ingen anslutning */
	CHECK_EQ(pp_stream_timeout_ms(&s, now_us()), -1);
	pp_stream_finish(&s);
	fclose(lf);
	CHECK(strstr(log, "HTTP 403 (token?)"));
	CHECK(strstr(log, "inget från servern på 1 s"));
	CHECK(!strstr(log, "tk_test"));
	free(log);
	int status;
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	close(rfd);
}

/* --- hela pkpush --- */

static void test_binary(const char *bin)
{
	/* Ämnet slumpas av pkpush: ett känt ämne i state-filen, så att servern kan skicka till det. */
	int port, rfd;
	char conf[256], state[256], text[512];
	snprintf(conf, sizeof(conf), "%s/bin.conf", tmpdir);
	snprintf(state, sizeof(state), "%s/bin.json", tmpdir);
	write_file(state, "{\"since\":\"\",\"apps\":[{\"app\":\"org.ex.chatt\",\"topic\":\"upCCCCCCCCCCCCCC\"}]}", 0600);
	const struct resp s2[] = {
		{ R_STREAM,
		  { "{\"id\":\"o1\",\"event\":\"open\"}\n",
		    "{\"id\":\"m1\",\"event\":\"message\",\"topic\":\"upCCCCCCCCCCCCCC\",\"message\":\"AAH/\",\"encoding\":\"base64\"}\n" },
		  1500 },
		{ R_STREAM, { "{\"id\":\"o2\",\"event\":\"open\"}\n" }, 3000 },
	};
	reqs[0] = 0;
	pid_t srv = start_server(s2, 2, &port, &rfd);
	if (srv <= 0) {
		printf("test_binary: kunde inte lyssna på 127.0.0.1 (sandlåda?), hoppar över\n");
		return;
	}
	snprintf(text, sizeof(text), "server = http://127.0.0.1:%d\nwake_sock =\n", port);
	write_file(conf, text, 0644);
	int sv[2];
	CHECK_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv), 0);
	pid_t pid = fork();
	if (pid == 0) {
		char fdarg[16];
		snprintf(fdarg, sizeof(fdarg), "%d", sv[0]);
		fcntl(sv[0], F_SETFD, 0);
		int null = open("/dev/null", O_WRONLY);
		if (!getenv("PKPUSH_LOG"))
			dup2(null, 2);
		execl(bin, bin, "--conf", conf, "--state", state, "--socket", "", "--fd", fdarg, (char *)NULL);
		_exit(127);
	}
	close(sv[0]);
	int fd = sv[1];
	char buf[512];
	/* listen före meddelandet (det kommer 50 ms efter open): annars köas det och kommer efter 'ok'. */
	send(fd, "listen org.ex.chatt", 19, 0);
	struct pollfd p = { fd, POLLIN, 0 };
	CHECK(poll(&p, 1, 3000) == 1);
	ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
	buf[n > 0 ? n : 0] = 0;
	CHECK(!strcmp(buf, "ok"));
	CHECK(poll(&p, 1, 3000) == 1);
	n = recv(fd, buf, sizeof(buf), 0);
	CHECK(n == 10 && !memcmp(buf, "push 3\n\0\1\xff", 10));
	/* register: endpoint mot servern, ny ström med båda ämnena. */
	send(fd, "register org.ex.post", 20, 0);
	CHECK(poll(&p, 1, 3000) == 1);
	n = recv(fd, buf, sizeof(buf) - 1, 0);
	buf[n > 0 ? n : 0] = 0;
	char want[128];
	snprintf(want, sizeof(want), "ok http://127.0.0.1:%d/up", port);
	CHECK_STR(buf, want);
	CHECK(strstr(buf, "?up=1") != NULL);
	uint64_t end = now_us() + 3000000;
	while (now_us() < end && !strstr(reqs, "since=m1")) {
		usleep(20000);
		read_reqs(rfd);
	}
	CHECK(strstr(reqs, "GET /upCCCCCCCCCCCCCC/json?since=") != NULL);
	CHECK(strstr(reqs, "GET /upCCCCCCCCCCCCCC,up") != NULL && strstr(reqs, "/json?since=m1 ") != NULL);
	send(fd, "status", 6, 0);
	CHECK(poll(&p, 1, 3000) == 1);
	n = recv(fd, buf, sizeof(buf) - 1, 0);
	buf[n > 0 ? n : 0] = 0;
	CHECK_STR(buf, "ok ström=");
	CHECK(strstr(buf, "appar=2 köade=0"));
	/* SIGTERM: ren avslutning; registreringarna och since finns i state-filen. */
	kill(pid, SIGTERM);
	int status;
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	struct pp_state st;
	CHECK_EQ(pp_state_load(&st, state, stderr), 0);
	CHECK(st.n == 2 && !strcmp(st.r[1].app, "org.ex.post") && !strcmp(st.since, "m1"));
	close(fd);
	kill(srv, SIGTERM);
	waitpid(srv, NULL, 0);
	close(rfd);
	unlink(conf);
	unlink(state);
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "användning: test_pkpush TESTKATALOG PKPUSH\n");
		return 2;
	}
	testdir = argv[1];
	const char *t = getenv("TMPDIR");
	snprintf(tmpdir, sizeof(tmpdir), "%s/pkpush-XXXXXX", t && strlen(t) < 80 ? t : "/tmp");
	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);
	test_conf();
	test_state();
	test_ntfy();
	test_srv();
	test_wake();
	test_stream();
	test_binary(argv[2]);
	char p[256];
	const char *files[] = { "token", "tok", "srv.json", "pkpush.json.tmp" };
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", tmpdir, files[i]);
		unlink(p);
	}
	if (rmdir(tmpdir))
		fprintf(stderr, "kvar i %s: %s\n", tmpdir, strerror(errno));
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller (pkpush)\n", checks);
	return 0;
}
