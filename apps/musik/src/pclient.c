#include "pclient.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SPAWN_EVERY_MS 5000 /* startas inte oftare; så länge efter en start provas det tätt */
#define RETRY_FAST_MS 100
#define RETRY_SLOW_MS 2000

struct mu_pclient {
	char *sock, *spelare, *ao;
	struct mu_pclient_cb cb;
	int fd, tfd;
	bool lost; /* rapporterat, och ingen förbindelse sedan dess */
	long spawned; /* ms, 0 = aldrig */
};

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void arm(struct mu_pclient *c, int ms)
{
	struct itimerspec it = { .it_value = { ms / 1000, (ms % 1000) * 1000000L } };
	timerfd_settime(c->tfd, 0, &it, NULL);
}

/* Två gånger fork: pkspelare får en egen session och blir ingens barn, så att varken skalets
 * kill(-pid) för appen eller pkmusiks slut når den. */
static void spawn(struct mu_pclient *c)
{
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			/* stderr blir kvar (loggen); stdin och stdout håller inga rör öppna. */
			int nul = open("/dev/null", O_RDWR);
			if (nul >= 0) {
				dup2(nul, 0);
				dup2(nul, 1);
			}
			close_range(3, ~0U, 0);
			execl(c->spelare, c->spelare, "--socket", c->sock, "--ao", c->ao, (char *)NULL);
			dprintf(2, "pkmusik: kan inte starta %s: %s\n", c->spelare, strerror(errno));
			_exit(127);
		}
		_exit(0);
	}
	waitpid(pid, NULL, 0);
	fprintf(stderr, "pkmusik: startade %s\n", c->spelare);
}

static void report_lost(struct mu_pclient *c)
{
	if (c->lost)
		return;
	c->lost = true;
	if (c->cb.lost)
		c->cb.lost(c->cb.data);
}

static void connected(struct mu_pclient *c, int fd)
{
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	fcntl(fd, F_SETFL, O_NONBLOCK);
	c->fd = fd;
	c->lost = false;
	arm(c, 0);
	mu_pclient_send(c, "subscribe");
}

static void try_connect(struct mu_pclient *c)
{
	const char *inh = getenv("PKSPELARE_SOCKET");
	if (inh && *inh) {
		int fd = atoi(inh);
		unsetenv("PKSPELARE_SOCKET"); /* bara första gången, och inte till barn */
		if (fd > 2) {
			connected(c, fd);
			return;
		}
	}
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int fd = -1, err = ENAMETOOLONG;
	if (strlen(c->sock) < sizeof(a.sun_path)) {
		strcpy(a.sun_path, c->sock);
		fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
			connected(c, fd);
			return;
		}
		err = errno;
		if (fd >= 0)
			close(fd);
	}
	long now = now_ms();
	if ((err == ENOENT || err == ECONNREFUSED) && c->spelare && (!c->spawned || now - c->spawned >= SPAWN_EVERY_MS)) {
		spawn(c);
		c->spawned = now;
	}
	/* Nyss startad: den behöver en stund på sig innan spelaren sägs inte svara. */
	bool starting = c->spawned && now - c->spawned < SPAWN_EVERY_MS;
	if (!starting && !c->lost) {
		fprintf(stderr, "pkmusik: pkspelare (%s): %s\n", c->sock, strerror(err));
		report_lost(c);
	}
	arm(c, starting ? RETRY_FAST_MS : RETRY_SLOW_MS);
}

static void disconnect(struct mu_pclient *c)
{
	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
	/* Inte rapporterat än: pkspelare avslutar sig (release, tomgång) och en ny tar socketen.
	 * Först om ett nytt försök inte når någon sägs spelaren inte svara (try_connect). */
	fprintf(stderr, "pkmusik: förbindelsen med pkspelare bröts, ansluter igen\n");
	arm(c, RETRY_FAST_MS); /* inte härifrån: send → disconnect → connect → send … */
}

struct mu_pclient *mu_pclient_new(const char *sock, const char *spelare, const char *ao, struct mu_pclient_cb cb)
{
	struct mu_pclient *c = calloc(1, sizeof(*c));
	if (!c)
		return NULL;
	c->cb = cb;
	c->fd = -1;
	c->sock = strdup(sock);
	c->spelare = spelare ? strdup(spelare) : NULL;
	c->ao = strdup(ao);
	c->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (!c->sock || (spelare && !c->spelare) || !c->ao || c->tfd < 0) {
		mu_pclient_free(c);
		return NULL;
	}
	/* Första försöket från loopen: inget (anslutning, start av pkspelare) före första bilden. */
	arm(c, 1);
	return c;
}

void mu_pclient_free(struct mu_pclient *c)
{
	if (!c)
		return;
	if (c->fd >= 0)
		close(c->fd);
	if (c->tfd >= 0)
		close(c->tfd);
	free(c->sock);
	free(c->spelare);
	free(c->ao);
	free(c);
}

int mu_pclient_fd(const struct mu_pclient *c)
{
	return c->fd;
}

int mu_pclient_timer_fd(const struct mu_pclient *c)
{
	return c->tfd;
}

bool mu_pclient_connected(const struct mu_pclient *c)
{
	return c->fd >= 0;
}

static void line(struct mu_pclient *c, const char *l)
{
	if (l[0] == '{') {
		struct mu_state s;
		if (mu_state_parse(l, strlen(l), &s) == 0 && c->cb.state)
			c->cb.state(c->cb.data, &s);
		mu_state_clear(&s);
	} else if (strncmp(l, "ok", 2)) {
		/* pkspelares fel är fasta texter, aldrig adresser. */
		fprintf(stderr, "pkmusik: pkspelare: %s\n", l);
	}
}

void mu_pclient_dispatch(struct mu_pclient *c)
{
	uint64_t ticks;
	if (read(c->tfd, &ticks, sizeof(ticks)) > 0 && c->fd < 0)
		try_connect(c);
	while (c->fd >= 0) {
		ssize_t n = recv(c->fd, NULL, 0, MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT);
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		char *buf = n > 0 && n < MU_MSG_MAX ? malloc(n + 1) : NULL;
		if (n > 0 && buf)
			n = recv(c->fd, buf, n, MSG_DONTWAIT);
		if (n <= 0 || !buf) {
			free(buf);
			disconnect(c);
			return;
		}
		buf[n] = 0;
		for (char *l = buf, *next; l; l = next) {
			next = strchr(l, '\n');
			if (next)
				*next++ = 0;
			if (*l)
				line(c, l);
		}
		free(buf);
	}
}

int mu_pclient_send(struct mu_pclient *c, const char *l)
{
	if (c->fd < 0)
		return -1;
	if (send(c->fd, l, strlen(l), MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)strlen(l))
		return 0;
	if (errno != EAGAIN && errno != EMSGSIZE && errno != ENOBUFS)
		disconnect(c);
	return -1;
}
