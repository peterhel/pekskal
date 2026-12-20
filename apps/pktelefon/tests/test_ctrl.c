/*
 * bclient.c mot en falsk ctrl_tcp-server (testet själv, TCP på 127.0.0.1 och en ledig port):
 * anslutning, reginfo och listcalls, meddelanden i bitar och flera i samma läsning, kommandon ut, avbrott och
 * ny anslutning, trasig netstring, och startskriptet när ingen svarar (körs en gång, sedan
 * ansluter klienten tätt när servern kommit upp, utan att rapportera ett avbrott emellan).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bclient.h"
#include "netstr.h"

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
	int ups, downs, msgs;
	struct pt_msg last[8];
} R;

static void on_msg(void *data, const struct pt_msg *m)
{
	(void)data;
	R.last[R.msgs++ % 8] = *m;
}

static void on_link(void *data, bool up)
{
	(void)data;
	if (up)
		R.ups++;
	else
		R.downs++;
}

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* En runda: klientens fd:er, och lyssnaren om lfd >= 0 (ny anslutning i *conn). */
static void pump_once(struct pt_bclient *c, int lfd, int *conn)
{
	struct pollfd fds[3] = {
		{ .fd = pt_bclient_fd(c), .events = pt_bclient_events(c) },
		{ .fd = pt_bclient_timer_fd(c), .events = POLLIN },
		{ .fd = lfd, .events = POLLIN },
	};
	poll(fds, 3, 20);
	if (fds[0].revents || fds[1].revents)
		pt_bclient_dispatch(c);
	if (lfd >= 0 && (fds[2].revents & POLLIN) && conn && *conn < 0)
		*conn = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
}

#define PUMP_UNTIL(c, lfd, conn, cond, ms)                                     \
	do {                                                                   \
		for (long _end = now_ms() + (ms); !(cond) && now_ms() < _end;) \
			pump_once(c, lfd, conn);                               \
	} while (0)

static int listener(int *port)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(*port),
				  .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	socklen_t len = sizeof(sa);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) || listen(fd, 4) ||
	    getsockname(fd, (struct sockaddr *)&sa, &len)) {
		perror("listener");
		exit(2);
	}
	*port = ntohs(sa.sin_port);
	return fd;
}

/* Läs ett helt kommando från klienten (högst ms). */
static int read_cmd(struct pt_bclient *c, int conn, char *out, size_t n, int ms)
{
	static struct pt_ns ns;
	const char *msg;
	size_t len;
	for (long end = now_ms() + ms; now_ms() < end;) {
		if (pt_ns_next(&ns, &msg, &len) == 1) {
			snprintf(out, n, "%s", msg);
			return 0;
		}
		pump_once(c, -1, NULL);
		char buf[512];
		ssize_t r = recv(conn, buf, sizeof(buf), MSG_DONTWAIT);
		if (r > 0)
			pt_ns_feed(&ns, buf, r);
	}
	return -1;
}

static void put(int conn, const char *s)
{
	send(conn, s, strlen(s), MSG_NOSIGNAL);
}

static void put_ns(int conn, const char *json)
{
	char *s = pt_ns_encode(json, strlen(json), NULL);
	put(conn, s);
	free(s);
}

static void test_basic(void)
{
	int port = 0, lfd = listener(&port), conn = -1;
	struct pt_bclient *c = pt_bclient_new("127.0.0.1", port, NULL, (struct pt_bclient_cb){ NULL, on_msg, on_link });
	CHECK(c && !pt_bclient_up(c));
	CHECK(pt_bclient_send(c, "dial", "1", NULL) == -1);
	PUMP_UNTIL(c, lfd, &conn, R.ups == 1 && conn >= 0, 2000);
	CHECK(R.ups == 1 && conn >= 0 && pt_bclient_up(c));
	char cmd[512] = "";
	CHECK(read_cmd(c, conn, cmd, sizeof(cmd), 1000) == 0);
	CHECK(!strcmp(cmd, "{\"command\":\"reginfo\",\"token\":\"reginfo\"}"));
	CHECK(read_cmd(c, conn, cmd, sizeof(cmd), 1000) == 0);
	CHECK(!strcmp(cmd, "{\"command\":\"listcalls\",\"token\":\"listcalls\"}"));

	/* Ett svar i tre bitar, sedan två händelser i samma sändning. */
	const char *resp = "{\"response\":true,\"ok\":true,\"data\":\"> sip:x@y OK\",\"token\":\"reginfo\"}";
	char *s = pt_ns_encode(resp, strlen(resp), NULL);
	size_t l = strlen(s);
	put(conn, (char[]){ s[0], s[1], 0 });
	PUMP_UNTIL(c, -1, NULL, false, 100);
	CHECK(R.msgs == 0);
	char mid[256];
	snprintf(mid, sizeof(mid), "%.*s", (int)(l - 3), s + 2);
	put(conn, mid);
	PUMP_UNTIL(c, -1, NULL, false, 100);
	CHECK(R.msgs == 0);
	put(conn, s + l - 1);
	free(s);
	PUMP_UNTIL(c, -1, NULL, R.msgs == 1, 1000);
	CHECK(R.msgs == 1 && R.last[0].kind == PT_MSG_RESPONSE && R.last[0].ok && !strcmp(R.last[0].token, "reginfo"));
	char two[1024];
	const char *e1 = "{\"event\":true,\"class\":\"call\",\"type\":\"CALL_INCOMING\",\"id\":\"i1\",\"peeruri\":\"sip:1@x\"}";
	const char *e2 = "{\"event\":true,\"class\":\"call\",\"type\":\"CALL_CLOSED\",\"id\":\"i1\",\"param\":\"bye\"}";
	snprintf(two, sizeof(two), "%zu:%s,%zu:%s,", strlen(e1), e1, strlen(e2), e2);
	put(conn, two);
	PUMP_UNTIL(c, -1, NULL, R.msgs == 3, 1000);
	CHECK(R.msgs == 3 && R.last[1].ev == PT_EV_CALL_INCOMING && R.last[2].ev == PT_EV_CALL_CLOSED &&
	      !strcmp(R.last[2].param, "bye"));
	/* Något som inte är JSON hoppas över; förbindelsen står kvar. */
	put_ns(conn, "inte json");
	put_ns(conn, e1);
	PUMP_UNTIL(c, -1, NULL, R.msgs == 4, 1000);
	CHECK(R.msgs == 4 && pt_bclient_up(c));

	/* Kommandon ut. */
	CHECK(pt_bclient_send(c, "dial", "0123", "dial") == 0);
	CHECK(read_cmd(c, conn, cmd, sizeof(cmd), 1000) == 0);
	CHECK(!strcmp(cmd, "{\"command\":\"dial\",\"params\":\"0123\",\"token\":\"dial\"}"));
	CHECK(pt_bclient_send(c, "sndcode", "#", NULL) == 0);
	CHECK(read_cmd(c, conn, cmd, sizeof(cmd), 1000) == 0);
	CHECK(!strcmp(cmd, "{\"command\":\"sndcode\",\"params\":\"#\"}"));

	/* baresip stänger: avbrott, och en ny anslutning inom ett par sekunder. */
	close(conn);
	conn = -1;
	PUMP_UNTIL(c, -1, NULL, R.downs == 1, 1000);
	CHECK(R.downs == 1 && !pt_bclient_up(c));
	PUMP_UNTIL(c, lfd, &conn, R.ups == 2 && conn >= 0, 3000);
	CHECK(R.ups == 2 && conn >= 0);
	CHECK(read_cmd(c, conn, cmd, sizeof(cmd), 1000) == 0 && strstr(cmd, "reginfo"));
	CHECK(read_cmd(c, conn, cmd, sizeof(cmd), 1000) == 0 && strstr(cmd, "listcalls"));

	/* Trasig netstring: förbindelsen stängs och tas upp igen. */
	put(conn, "12x:");
	PUMP_UNTIL(c, -1, NULL, R.downs == 2, 1000);
	CHECK(R.downs == 2);
	close(conn);
	conn = -1;
	PUMP_UNTIL(c, lfd, &conn, R.ups == 3 && conn >= 0, 3000);
	CHECK(R.ups == 3);
	pt_bclient_free(c);
	close(conn);
	close(lfd);
}

static void test_start(void)
{
	char dir[256], script[300], mark[300];
	const char *t = getenv("TMPDIR");
	snprintf(dir, sizeof(dir), "%s/pktelefon-ctrl-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(dir))
		exit(2);
	snprintf(script, sizeof(script), "%s/start.sh", dir);
	snprintf(mark, sizeof(mark), "%s/startad", dir);
	FILE *f = fopen(script, "w");
	fprintf(f, "#!/bin/sh\necho x >> '%s'\n", mark);
	fclose(f);
	chmod(script, 0755);

	/* En ledig port som ingen lyssnar på än. */
	int port = 0, lfd = listener(&port), conn = -1;
	close(lfd);
	memset(&R, 0, sizeof(R));
	struct pt_bclient *c = pt_bclient_new("127.0.0.1", port, script, (struct pt_bclient_cb){ NULL, on_msg, on_link });
	struct stat st;
	PUMP_UNTIL(c, -1, NULL, stat(mark, &st) == 0, 2000);
	CHECK(stat(mark, &st) == 0 && st.st_size == 2); /* en gång */
	/* baresip "startar": servern kommer upp efter 600 ms, och klienten ansluter tätt. */
	PUMP_UNTIL(c, -1, NULL, false, 600);
	lfd = listener(&port);
	long t0 = now_ms();
	PUMP_UNTIL(c, lfd, &conn, R.ups == 1, 2000);
	CHECK(R.ups == 1 && now_ms() - t0 < 500);
	CHECK(R.downs == 0); /* inget avbrott medan baresip startade */
	CHECK(stat(mark, &st) == 0 && st.st_size == 2);
	pt_bclient_free(c);
	close(conn);
	close(lfd);

	/* Ingen kommer upp: avbrottet rapporteras, och skriptet körs inte oftare än var 5:e sekund. */
	unlink(mark);
	memset(&R, 0, sizeof(R));
	c = pt_bclient_new("127.0.0.1", port, script, (struct pt_bclient_cb){ NULL, on_msg, on_link });
	PUMP_UNTIL(c, -1, NULL, R.downs == 1, 7000);
	CHECK(R.downs == 1 && R.ups == 0);
	PUMP_UNTIL(c, -1, NULL, false, 1500);
	CHECK(stat(mark, &st) == 0 && st.st_size == 2 * 2); /* den första och en efter 5 s */
	CHECK(R.downs == 1);
	pt_bclient_free(c);
	char rm[400];
	snprintf(rm, sizeof(rm), "rm -rf '%s'", dir);
	if (system(rm))
		fprintf(stderr, "kunde inte ta bort %s\n", dir);
}

int main(void)
{
	test_basic();
	test_start();
	printf("test_ctrl: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
