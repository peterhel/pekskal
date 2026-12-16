/*
 * http.c mot en lyssnande socket på 127.0.0.1 som tar emot anslutningar men aldrig svarar
 * (inget nät utanför maskinen). Avbrutna hämtningar ska stänga sina anslutningar och aldrig
 * nå done.
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "http.h"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static int dones;

static void done(void *data, unsigned tag, const char *body, size_t len, const char *err)
{
	(void)data, (void)tag, (void)body, (void)len, (void)err;
	dones++;
}

static int open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	int n = 0;
	while (d && readdir(d))
		n++;
	if (d)
		closedir(d);
	return n;
}

/* Kör curl och ta emot anslutningar en stund. */
static void pump(struct mu_http *h, int lsock, int *conns, int nconns, int *got)
{
	for (int i = 0; i < 50; i++) {
		struct pollfd fds[17];
		int t, n = mu_http_fds(h, fds, 16, &t);
		fds[n] = (struct pollfd){ .fd = lsock, .events = POLLIN };
		poll(fds, n + 1, 10);
		int c;
		while (*got < nconns && (c = accept(lsock, NULL, NULL)) >= 0)
			conns[(*got)++] = c;
		mu_http_run(h);
	}
}

int main(void)
{
	int ls = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t al = sizeof(a);
	if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) || listen(ls, 8) ||
	    getsockname(ls, (struct sockaddr *)&a, &al))
		return 2;
	char url[64];
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/Items", ntohs(a.sin_port));

	struct mu_http *h = mu_http_new(done, NULL);
	CHECK(h != NULL);
	int conns[8], got = 0;
	for (unsigned i = 0; i < 3; i++)
		CHECK(mu_http_get(h, i, url, "X-Test: 1") == 0);
	CHECK(mu_http_pending(h) == 3);
	pump(h, ls, conns, 8, &got);
	CHECK(got == 3);       /* tre anslutningar väntar på svar */
	CHECK(dones == 0);
	int before = open_fds();
	mu_http_cancel_all(h);
	CHECK(mu_http_pending(h) == 0);
	CHECK(dones == 0);     /* avbrutna hämtningar når aldrig done */
	CHECK(open_fds() == before - 3); /* curl:s tre sockets är stängda */
	/* Andra sidan ser att anslutningarna stängts (EOF). */
	int eof = 0;
	for (int i = 0; i < got; i++) {
		char b[512];
		struct pollfd p = { .fd = conns[i], .events = POLLIN };
		poll(&p, 1, 1000);
		while (read(conns[i], b, sizeof(b)) > 0)
			;
		eof += read(conns[i], b, sizeof(b)) == 0;
		close(conns[i]);
	}
	CHECK(eof == got);

	/* Efter avbrottet fungerar en ny hämtning som vanligt (här: servern stänger utan svar). */
	got = 0;
	CHECK(mu_http_get(h, 9, url, NULL) == 0);
	pump(h, ls, conns, 1, &got);
	CHECK(got == 1);
	close(conns[0]);
	for (int i = 0; i < 100 && !dones; i++) {
		struct pollfd fds[16];
		int t, n = mu_http_fds(h, fds, 16, &t);
		poll(fds, n, 10);
		mu_http_run(h);
	}
	CHECK(dones == 1); /* med ett fel, men den kom fram */
	mu_http_free(h);
	close(ls);
	printf("test_http: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
