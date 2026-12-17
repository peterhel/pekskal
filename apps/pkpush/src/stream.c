#include "stream.h"

#include <stdlib.h>
#include <string.h>

static void on_event(void *data, const struct pp_ntfy_event *ev);

int pp_stream_init(struct pp_stream *s, const struct pp_conf *conf, struct pp_state *st, pp_stream_msg_fn on_msg,
		   void *msg_data, FILE *log)
{
	*s = (struct pp_stream){ .conf = conf, .st = st, .on_msg = on_msg, .msg_data = msg_data,
				 .log = log ? log : stderr, .backoff_s = 1, .start_time = time(NULL) };
	pp_ntfy_init(&s->parser, on_event, s);
	if (conf->token_file[0])
		pp_token_read(conf->token_file, s->token, sizeof(s->token), s->log);
	if (curl_global_init(CURL_GLOBAL_DEFAULT) || !(s->multi = curl_multi_init())) {
		fprintf(s->log, "pkpush: libcurl gick inte att starta\n");
		return -1;
	}
	s->restart = true;
	return 0;
}

void pp_stream_topics(struct pp_stream *s)
{
	s->restart = true;
}

static void disconnect(struct pp_stream *s)
{
	if (s->easy) {
		curl_multi_remove_handle(s->multi, s->easy);
		curl_easy_cleanup(s->easy);
		s->easy = NULL;
	}
	curl_slist_free_all(s->hdrs);
	s->hdrs = NULL;
	pp_ntfy_reset(&s->parser);
}

static void wait_retry(struct pp_stream *s, uint64_t now_us)
{
	s->state = PP_STREAM_WAIT;
	s->next_us = now_us + (uint64_t)s->backoff_s * 1000000;
	s->backoff_s = s->backoff_s * 2 > PP_BACKOFF_MAX_S ? PP_BACKOFF_MAX_S : s->backoff_s * 2;
}

static size_t on_data(char *buf, size_t size, size_t n, void *data)
{
	struct pp_stream *s = data;
	pp_ntfy_feed(&s->parser, buf, size * n);
	return size * n;
}

static void on_event(void *data, const struct pp_ntfy_event *ev)
{
	struct pp_stream *s = data;
	switch (ev->type) {
	case PP_NTFY_OPEN:
		if (s->state != PP_STREAM_OPEN)
			fprintf(s->log, "pkpush: strömmen är uppe (%d ämnen)\n", s->st->n);
		s->state = PP_STREAM_OPEN;
		s->backoff_s = 1;
		break;
	case PP_NTFY_MESSAGE:
		if (ev->id[0] && strlen(ev->id) < sizeof(s->st->since)) {
			snprintf(s->st->since, sizeof(s->st->since), "%s", ev->id);
			pp_state_save(s->st, s->log);
		}
		if (s->on_msg)
			s->on_msg(s->msg_data, ev->topic, ev->priority, ev->body, ev->body_len);
		break;
	default:
		break;
	}
}

static int connect_stream(struct pp_stream *s, uint64_t now_us)
{
	int n = snprintf(s->url, sizeof(s->url), "%s/", s->conf->server);
	for (int i = 0; i < s->st->n && n < (int)sizeof(s->url); i++)
		n += snprintf(s->url + n, sizeof(s->url) - n, "%s%s", i ? "," : "", s->st->r[i].topic);
	if (n < (int)sizeof(s->url)) {
		if (s->st->since[0])
			n += snprintf(s->url + n, sizeof(s->url) - n, "/json?since=%s", s->st->since);
		else
			n += snprintf(s->url + n, sizeof(s->url) - n, "/json?since=%lld", (long long)s->start_time);
	}
	if (n >= (int)sizeof(s->url)) {
		fprintf(s->log, "pkpush: för många ämnen för en URL\n");
		return -1;
	}
	s->easy = curl_easy_init();
	if (!s->easy)
		return -1;
	if (s->token[0]) {
		char h[PP_TOKEN_MAX + 32];
		snprintf(h, sizeof(h), "Authorization: Bearer %s", s->token);
		s->hdrs = curl_slist_append(NULL, h);
		memset(h, 0, sizeof(h));
	}
	CURL *e = s->easy;
	s->err[0] = 0;
	curl_easy_setopt(e, CURLOPT_URL, s->url);
	curl_easy_setopt(e, CURLOPT_HTTPHEADER, s->hdrs);
	curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_data);
	curl_easy_setopt(e, CURLOPT_WRITEDATA, s);
	curl_easy_setopt(e, CURLOPT_ERRORBUFFER, s->err);
	curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(e, CURLOPT_FAILONERROR, 1L);
	curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, (long)PP_CONNECT_TIMEOUT_S);
	curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
	curl_easy_setopt(e, CURLOPT_TCP_KEEPIDLE, (long)s->conf->keepalive_s);
	curl_easy_setopt(e, CURLOPT_TCP_KEEPINTVL, 30L);
	curl_easy_setopt(e, CURLOPT_USERAGENT, "pkpush");
	curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(e, CURLOPT_REDIR_PROTOCOLS_STR, "https");
	if (curl_multi_add_handle(s->multi, e)) {
		disconnect(s);
		return -1;
	}
	s->state = PP_STREAM_CONNECTING;
	s->rx_us = now_us;
	s->connects++;
	return 0;
}

int pp_stream_timeout_ms(const struct pp_stream *s, uint64_t now_us)
{
	uint64_t at;
	if (s->restart)
		return 0;
	if (s->state == PP_STREAM_WAIT)
		at = s->next_us;
	else if (s->state == PP_STREAM_CONNECTING || s->state == PP_STREAM_OPEN)
		at = s->rx_us + (uint64_t)s->conf->keepalive_s * 1000000;
	else
		return -1;
	return at <= now_us ? 0 : (int)((at - now_us + 999) / 1000);
}

int pp_stream_poll(struct pp_stream *s, struct curl_waitfd *extra, unsigned n, int timeout_ms)
{
	int got = 0;
	return curl_multi_poll(s->multi, extra, n, timeout_ms, &got) ? -1 : got;
}

void pp_stream_step(struct pp_stream *s, uint64_t now_us)
{
	if (s->restart) {
		s->restart = false;
		if (s->easy)
			fprintf(s->log, "pkpush: strömmen kopplas upp igen\n");
		disconnect(s);
		s->backoff_s = 1;
		s->state = PP_STREAM_OFF;
		if (s->conf->server[0] && s->st->n && connect_stream(s, now_us))
			wait_retry(s, now_us);
	}
	if (s->state == PP_STREAM_WAIT && now_us >= s->next_us && connect_stream(s, now_us))
		wait_retry(s, now_us);
	if (!s->easy)
		return;
	int running = 0;
	curl_off_t before = 0, after = 0;
	curl_easy_getinfo(s->easy, CURLINFO_SIZE_DOWNLOAD_T, &before);
	curl_multi_perform(s->multi, &running);
	if (s->easy)
		curl_easy_getinfo(s->easy, CURLINFO_SIZE_DOWNLOAD_T, &after);
	if (after != before)
		s->rx_us = now_us;
	int left;
	for (CURLMsg *m; (m = curl_multi_info_read(s->multi, &left));) {
		if (m->msg != CURLMSG_DONE)
			continue;
		long code = 0;
		curl_easy_getinfo(m->easy_handle, CURLINFO_RESPONSE_CODE, &code);
		CURLcode res = m->data.result;
		if (res == CURLE_OK)
			fprintf(s->log, "pkpush: servern stängde strömmen\n");
		else if (code >= 400)
			fprintf(s->log, "pkpush: strömmen: HTTP %ld%s\n", code,
				code == 401 || code == 403 ? " (token?)" : "");
		else
			fprintf(s->log, "pkpush: strömmen: %s\n", s->err[0] ? s->err : curl_easy_strerror(res));
		disconnect(s);
		wait_retry(s, now_us);
		fprintf(s->log, "pkpush: nytt försök om %d s\n", (int)((s->next_us - now_us) / 1000000));
		return;
	}
	if (s->easy && now_us - s->rx_us >= (uint64_t)s->conf->keepalive_s * 1000000) {
		fprintf(s->log, "pkpush: inget från servern på %d s, strömmen kopplas upp igen\n", s->conf->keepalive_s);
		disconnect(s);
		s->backoff_s = 1;
		if (connect_stream(s, now_us))
			wait_retry(s, now_us);
	}
}

const char *pp_stream_state(const struct pp_stream *s)
{
	static const char *names[] = { "av", "väntar", "ansluter", "ansluten" };
	return names[s->state];
}

void pp_stream_finish(struct pp_stream *s)
{
	disconnect(s);
	if (s->multi)
		curl_multi_cleanup(s->multi);
	s->multi = NULL;
	memset(s->token, 0, sizeof(s->token));
}
