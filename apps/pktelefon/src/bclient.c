#include "bclient.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "netstr.h"

#define START_EVERY_MS 5000 /* skriptet körs inte oftare; så länge efter en start provas det tätt */
#define RETRY_FAST_MS 200
#define RETRY_SLOW_MS 2000

struct pt_bclient {
	char *host, *start;
	int port;
	struct pt_bclient_cb cb;
	int fd, tfd;
	bool connecting, up;
	bool lost; /* rapporterat, och ingen förbindelse sedan dess */
	long started; /* ms, 0 = aldrig */
	pid_t child; /* skriptet, tills det avslutats */
	struct pt_ns ns;
};

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void arm(struct pt_bclient *c, int ms)
{
	struct itimerspec it = { .it_value = { ms / 1000, (ms % 1000) * 1000000L } };
	timerfd_settime(c->tfd, 0, &it, NULL);
}

static void run_start(struct pt_bclient *c)
{
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		/* Egen session: baresip som skriptet lämnar i bakgrunden når inte appens grupp-kill. */
		setsid();
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 1);
		}
		execl("/bin/sh", "sh", "-c", "exec \"$0\"", c->start, (char *)NULL);
		_exit(127);
	}
	c->child = pid;
	c->started = now_ms();
	fprintf(stderr, "pktelefon: baresip svarar inte, kör %s\n", c->start);
}

static void reap(struct pt_bclient *c)
{
	int st;
	if (c->child > 0 && waitpid(c->child, &st, WNOHANG) == c->child) {
		if (!WIFEXITED(st) || WEXITSTATUS(st))
			fprintf(stderr, "pktelefon: %s slutade med status %d\n", c->start,
				WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
		c->child = 0;
	}
}

static void drop(struct pt_bclient *c)
{
	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
	c->connecting = false;
	pt_ns_reset(&c->ns);
	if (c->up)
		fprintf(stderr, "pktelefon: förbindelsen med baresip bröts\n");
	c->up = false;
}

static void failed(struct pt_bclient *c)
{
	bool was_up = c->up;
	drop(c);
	long now = now_ms();
	bool had = c->started, expired = !had || now - c->started >= START_EVERY_MS;
	if (c->start && expired)
		run_start(c);
	/* Det första försöket efter att skriptet körts är inget avbrott: baresip startar. Ett är det
	 * när en förbindelse bröts, när ingen svarat inom START_EVERY_MS efter en start, eller när
	 * inget skript finns. */
	if (!c->lost && (was_up || !c->start || (had && expired))) {
		c->lost = true;
		c->cb.link(c->cb.data, false);
	}
	bool fast = c->started && now_ms() - c->started < START_EVERY_MS;
	arm(c, fast ? RETRY_FAST_MS : RETRY_SLOW_MS);
}

static void connected(struct pt_bclient *c)
{
	c->connecting = false;
	c->up = true;
	c->lost = false;
	fprintf(stderr, "pktelefon: ansluten till baresip\n");
	c->cb.link(c->cb.data, true);
	pt_bclient_send(c, "reginfo", NULL, PT_TOK_REGINFO);
	if (c->up)
		pt_bclient_send(c, "listcalls", NULL, PT_TOK_LISTCALLS);
}

static void try_connect(struct pt_bclient *c)
{
	struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(c->port) };
	if (inet_pton(AF_INET, c->host, &sa.sin_addr) != 1) {
		fprintf(stderr, "pktelefon: ogiltig adress %s\n", c->host);
		failed(c);
		return;
	}
	c->fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (c->fd < 0) {
		failed(c);
		return;
	}
	if (connect(c->fd, (struct sockaddr *)&sa, sizeof(sa)) == 0)
		connected(c);
	else if (errno == EINPROGRESS)
		c->connecting = true;
	else
		failed(c);
}

struct pt_bclient *pt_bclient_new(const char *host, int port, const char *start, struct pt_bclient_cb cb)
{
	struct pt_bclient *c = calloc(1, sizeof(*c));
	if (!c)
		return NULL;
	c->host = strdup(host);
	c->start = start && *start ? strdup(start) : NULL;
	c->port = port;
	c->cb = cb;
	c->fd = -1;
	c->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (!c->host || (start && *start && !c->start) || c->tfd < 0) {
		pt_bclient_free(c);
		return NULL;
	}
	arm(c, 1);
	return c;
}

void pt_bclient_free(struct pt_bclient *c)
{
	if (!c)
		return;
	if (c->fd >= 0)
		close(c->fd);
	if (c->tfd >= 0)
		close(c->tfd);
	reap(c);
	pt_ns_free(&c->ns);
	free(c->host);
	free(c->start);
	free(c);
}

int pt_bclient_fd(const struct pt_bclient *c)
{
	return c->fd;
}

short pt_bclient_events(const struct pt_bclient *c)
{
	return c->connecting ? POLLOUT : POLLIN;
}

int pt_bclient_timer_fd(const struct pt_bclient *c)
{
	return c->tfd;
}

bool pt_bclient_up(const struct pt_bclient *c)
{
	return c->up;
}

static void read_msgs(struct pt_bclient *c)
{
	char buf[4096];
	for (;;) {
		ssize_t n = recv(c->fd, buf, sizeof(buf), MSG_DONTWAIT);
		if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
			failed(c);
			return;
		}
		if (n < 0)
			break;
		if (pt_ns_feed(&c->ns, buf, n)) {
			failed(c);
			return;
		}
	}
	const char *msg;
	size_t len;
	int r;
	while ((r = pt_ns_next(&c->ns, &msg, &len)) == 1) {
		struct pt_msg m;
		if (pt_ctrl_parse(msg, len, &m)) {
			fprintf(stderr, "pktelefon: kan inte tolka ett meddelande från baresip (%zu byte)\n", len);
			continue;
		}
		c->cb.msg(c->cb.data, &m);
		if (c->fd < 0)
			return; /* callbacken kan ha stängt */
	}
	if (r < 0) {
		fprintf(stderr, "pktelefon: trasig netstring från baresip\n");
		failed(c);
	}
}

void pt_bclient_dispatch(struct pt_bclient *c)
{
	uint64_t ticks;
	reap(c);
	if (read(c->tfd, &ticks, sizeof(ticks)) > 0 && c->fd < 0)
		try_connect(c);
	if (c->fd < 0)
		return;
	struct pollfd p = { .fd = c->fd, .events = pt_bclient_events(c) };
	if (poll(&p, 1, 0) <= 0)
		return;
	if (c->connecting) {
		int err = 0;
		socklen_t len = sizeof(err);
		if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &len) || err)
			failed(c);
		else
			connected(c);
		return;
	}
	read_msgs(c);
}

int pt_bclient_send(struct pt_bclient *c, const char *cmd, const char *params, const char *token)
{
	if (!c->up)
		return -1;
	size_t len;
	char *s = pt_ctrl_cmd(cmd, params, token, &len);
	if (!s)
		return -1;
	ssize_t n = send(c->fd, s, len, MSG_NOSIGNAL);
	free(s);
	if (n != (ssize_t)len) {
		/* Ett kommando är litet; går det inte i ett svep är förbindelsen trasig. */
		failed(c);
		return -1;
	}
	return 0;
}
