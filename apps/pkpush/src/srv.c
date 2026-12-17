#include "srv.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

void pp_srv_init(struct pp_srv *s, struct pp_state *st, const char *server, FILE *log)
{
	*s = (struct pp_srv){ .st = st, .server = server ? server : "", .log = log ? log : stderr };
	for (int i = 0; i < PP_CLIENTS; i++)
		s->cl[i].fd = -1;
}

static void reply(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void reply(int fd, const char *fmt, ...)
{
	char buf[PP_REPLY_MAX];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n >= (int)sizeof(buf))
		n = sizeof(buf) - 1;
	send(fd, buf, (size_t)n, MSG_DONTWAIT | MSG_NOSIGNAL);
}

int pp_srv_add(struct pp_srv *s, int fd)
{
	for (int i = 0; i < PP_CLIENTS; i++) {
		if (s->cl[i].fd < 0) {
			s->cl[i].fd = fd;
			s->cl[i].listen[0] = 0;
			return 0;
		}
	}
	reply(fd, "fel för många anslutningar");
	close(fd);
	return -1;
}

static void drop(struct pp_srv *s, int i)
{
	close(s->cl[i].fd);
	s->cl[i].fd = -1;
	s->cl[i].listen[0] = 0;
}

static void unqueue(struct pp_srv *s, int k)
{
	free(s->q[k].body);
	memmove(&s->q[k], &s->q[k + 1], (size_t)(s->nq - k - 1) * sizeof(s->q[0]));
	s->nq--;
}

/* Ingen timer: gamla meddelanden slängs när kön ändå rörs. */
static void expire(struct pp_srv *s, uint64_t now_us)
{
	while (s->nq && now_us > s->q[0].t_us && now_us - s->q[0].t_us > (uint64_t)PP_QUEUE_S * 1000000) {
		fprintf(s->log, "pkpush: %s lyssnade inte på %d s, meddelandet slängs\n", s->q[0].app, PP_QUEUE_S);
		unqueue(s, 0);
	}
}

/* Ett paket till lyssnaren. false om det inte gick fram (fullt, eller den har gått). */
static bool send_push(int fd, int prio, const char *body, size_t len)
{
	char *pkt = malloc(len + 16);
	if (!pkt)
		return false;
	int h = snprintf(pkt, 16, "push %d\n", prio);
	memcpy(pkt + h, body, len);
	ssize_t n = send(fd, pkt, (size_t)h + len, MSG_DONTWAIT | MSG_NOSIGNAL);
	free(pkt);
	return n == (ssize_t)((size_t)h + len);
}

/* Till alla som lyssnar på app. Antal som fick det. */
static int deliver(struct pp_srv *s, const char *app, int prio, const char *body, size_t len)
{
	int got = 0;
	for (int i = 0; i < PP_CLIENTS; i++)
		if (s->cl[i].fd >= 0 && !strcmp(s->cl[i].listen, app))
			got += send_push(s->cl[i].fd, prio, body, len);
	return got;
}

void pp_srv_message(struct pp_srv *s, const char *topic, int prio, const char *body, size_t len, uint64_t now_us)
{
	int r = pp_state_find_topic(s->st, topic);
	if (r < 0) {
		fprintf(s->log, "pkpush: meddelande på ett okänt ämne, slängs\n");
		return;
	}
	const char *app = s->st->r[r].app;
	expire(s, now_us);
	bool high = prio >= PP_HIGH_PRIO;
	if (!deliver(s, app, prio, body, len)) {
		if (s->nq == PP_QUEUE_MAX) {
			fprintf(s->log, "pkpush: kön är full, %s:s äldsta meddelande slängs\n", s->q[0].app);
			unqueue(s, 0);
		}
		struct pp_msg *m = &s->q[s->nq];
		*m = (struct pp_msg){ .prio = prio, .t_us = now_us, .body = malloc(len + 1), .len = len };
		if (!m->body) {
			fprintf(s->log, "pkpush: slut på minne, meddelandet till %s slängs\n", app);
			return;
		}
		memcpy(m->body, body, len);
		snprintf(m->app, sizeof(m->app), "%s", app);
		s->nq++;
		fprintf(s->log, "pkpush: %s lyssnar inte, meddelandet köas (%d i kön)\n", app, s->nq);
	}
	/* Också när den lyssnar: en fryst app läser inte sin socket förrän den tinats. */
	if (s->wake && s->wake(s->wake_data, app, high))
		fprintf(s->log, "pkpush: kunde inte väcka %s\n", app);
}

static void listen_app(struct pp_srv *s, int i, const char *app, uint64_t now_us)
{
	if (pp_state_find(s->st, app) < 0) {
		reply(s->cl[i].fd, "fel %s är inte registrerad", app);
		return;
	}
	snprintf(s->cl[i].listen, sizeof(s->cl[i].listen), "%s", app);
	reply(s->cl[i].fd, "ok");
	expire(s, now_us);
	for (int k = 0; k < s->nq;) {
		if (strcmp(s->q[k].app, app)) {
			k++;
			continue;
		}
		if (!send_push(s->cl[i].fd, s->q[k].prio, s->q[k].body, s->q[k].len))
			break; /* fullt: resten väntar på nästa listen */
		unqueue(s, k);
	}
}

static void list(struct pp_srv *s, int fd)
{
	char buf[PP_REPLY_MAX];
	int n = snprintf(buf, sizeof(buf), "ok %d", s->st->n);
	for (int i = 0; i < s->st->n && n < (int)sizeof(buf); i++) {
		char ep[512];
		pp_state_endpoint(s->st, i, s->server, ep, sizeof(ep));
		n += snprintf(buf + n, sizeof(buf) - n, "\n%s\t%s", s->st->r[i].app, ep);
	}
	reply(fd, "%s", buf);
}

static void run(struct pp_srv *s, int i, char *line, uint64_t now_us)
{
	int fd = s->cl[i].fd;
	char *arg = line + strcspn(line, " ");
	if (*arg)
		*arg++ = 0;
	bool need_app = !strcmp(line, "register") || !strcmp(line, "unregister") || !strcmp(line, "listen");
	if (need_app && !pp_appid_ok(arg)) {
		reply(fd, "fel %s APPID (1-63 tecken A-Z a-z 0-9 . _ -)", line);
		return;
	}
	if (!strcmp(line, "register")) {
		if (!s->server[0]) {
			reply(fd, "fel ingen server i push.conf");
			return;
		}
		bool had = pp_state_find(s->st, arg) >= 0;
		int r = pp_state_register(s->st, arg);
		if (r < 0) {
			reply(fd, "fel listan är full (%d appar)", PP_APPS_MAX);
			return;
		}
		if (!had) {
			fprintf(s->log, "pkpush: %s registrerad\n", arg);
			pp_state_save(s->st, s->log);
			if (s->topics)
				s->topics(s->topics_data);
		}
		char ep[512];
		pp_state_endpoint(s->st, r, s->server, ep, sizeof(ep));
		reply(fd, "ok %s", ep);
	} else if (!strcmp(line, "unregister")) {
		if (pp_state_unregister(s->st, arg)) {
			reply(fd, "fel %s är inte registrerad", arg);
			return;
		}
		fprintf(s->log, "pkpush: %s avregistrerad\n", arg);
		for (int k = s->nq - 1; k >= 0; k--)
			if (!strcmp(s->q[k].app, arg))
				unqueue(s, k);
		for (int k = 0; k < PP_CLIENTS; k++)
			if (!strcmp(s->cl[k].listen, arg))
				s->cl[k].listen[0] = 0;
		pp_state_save(s->st, s->log);
		if (s->topics)
			s->topics(s->topics_data);
		reply(fd, "ok");
	} else if (!strcmp(line, "listen")) {
		listen_app(s, i, arg, now_us);
	} else if (!strcmp(line, "list") && !*arg) {
		list(s, fd);
	} else if (!strcmp(line, "status") && !*arg) {
		expire(s, now_us);
		reply(fd, "ok ström=%s appar=%d köade=%d", s->stream_state ? s->stream_state(s->stream_data) : "av",
		      s->st->n, s->nq);
	} else {
		reply(fd, "fel okänt kommando (register, unregister, list, listen, status)");
	}
}

void pp_srv_ready(struct pp_srv *s, int fd, uint64_t now_us)
{
	int i = 0;
	while (i < PP_CLIENTS && s->cl[i].fd != fd)
		i++;
	if (i == PP_CLIENTS)
		return;
	char line[PP_LINE_MAX + 1];
	ssize_t n = recv(fd, line, sizeof(line) - 1, MSG_DONTWAIT);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n <= 0) {
		drop(s, i);
		return;
	}
	if (n == (ssize_t)sizeof(line) - 1) {
		reply(fd, "fel för lång rad");
		return;
	}
	line[n] = 0;
	if (memchr(line, 0, (size_t)n)) {
		reply(fd, "fel NUL i raden");
		return;
	}
	line[strcspn(line, "\n")] = 0;
	run(s, i, line, now_us);
}

void pp_srv_finish(struct pp_srv *s)
{
	for (int i = 0; i < PP_CLIENTS; i++)
		if (s->cl[i].fd >= 0)
			drop(s, i);
	while (s->nq)
		unqueue(s, s->nq - 1);
}
