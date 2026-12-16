#include "http.h"

#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

/* Ett albumsvar för några tusen album är någon MB; mer än så är fel. */
#define MAX_BODY (32L << 20)

struct xfer {
	unsigned tag;
	char *buf;
	size_t len, cap;
	struct curl_slist *hdrs;
	char err[CURL_ERROR_SIZE];
};

struct mu_http {
	CURLM *multi;
	mu_http_done done;
	void *data;
};

struct mu_http *mu_http_new(mu_http_done done, void *data)
{
	if (curl_global_init(CURL_GLOBAL_DEFAULT))
		return NULL;
	struct mu_http *h = calloc(1, sizeof(*h));
	if (!h)
		return NULL;
	h->multi = curl_multi_init();
	if (!h->multi) {
		free(h);
		return NULL;
	}
	h->done = done;
	h->data = data;
	return h;
}

static void finish(struct mu_http *h, CURL *e, CURLcode res)
{
	struct xfer *x;
	curl_easy_getinfo(e, CURLINFO_PRIVATE, (char **)&x);
	long code = 0;
	curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &code);
	curl_multi_remove_handle(h->multi, e);
	curl_easy_cleanup(e);
	if (h->done) {
		char msg[64];
		const char *err = NULL;
		if (res != CURLE_OK) {
			err = x->err[0] ? x->err : curl_easy_strerror(res);
		} else if (code != 200) {
			snprintf(msg, sizeof(msg), "HTTP %ld", code);
			err = msg;
		}
		h->done(h->data, x->tag, x->buf ? x->buf : "", x->len, err);
	}
	curl_slist_free_all(x->hdrs);
	free(x->buf);
	free(x);
}

void mu_http_cancel_all(struct mu_http *h)
{
	mu_http_done done = h->done;
	h->done = NULL;
	CURL **all = curl_multi_get_handles(h->multi);
	for (int i = 0; all && all[i]; i++)
		finish(h, all[i], CURLE_ABORTED_BY_CALLBACK);
	curl_free(all);
	h->done = done;
}

int mu_http_pending(struct mu_http *h)
{
	CURL **all = curl_multi_get_handles(h->multi);
	int n = 0;
	while (all && all[n])
		n++;
	curl_free(all);
	return n;
}

void mu_http_free(struct mu_http *h)
{
	if (!h)
		return;
	mu_http_cancel_all(h);
	curl_multi_cleanup(h->multi);
	free(h);
	curl_global_cleanup();
}

static size_t on_data(char *p, size_t size, size_t n, void *userdata)
{
	struct xfer *x = userdata;
	size_t len = size * n;
	if (x->len + len + 1 > x->cap) {
		size_t cap = x->cap ? x->cap : 16384;
		while (cap < x->len + len + 1)
			cap *= 2;
		if (cap > MAX_BODY)
			return 0; /* avbryter överföringen */
		char *b = realloc(x->buf, cap);
		if (!b)
			return 0;
		x->buf = b;
		x->cap = cap;
	}
	memcpy(x->buf + x->len, p, len);
	x->len += len;
	x->buf[x->len] = 0;
	return len;
}

int mu_http_get(struct mu_http *h, unsigned tag, const char *url, const char *hdr)
{
	struct xfer *x = calloc(1, sizeof(*x));
	CURL *e = curl_easy_init();
	if (!x || !e)
		goto fail;
	x->tag = tag;
	if (hdr && !(x->hdrs = curl_slist_append(NULL, hdr)))
		goto fail;
	curl_easy_setopt(e, CURLOPT_URL, url);
	curl_easy_setopt(e, CURLOPT_HTTPHEADER, x->hdrs);
	curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_data);
	curl_easy_setopt(e, CURLOPT_WRITEDATA, x);
	curl_easy_setopt(e, CURLOPT_PRIVATE, x);
	curl_easy_setopt(e, CURLOPT_ERRORBUFFER, x->err);
	curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 10L);
	curl_easy_setopt(e, CURLOPT_TIMEOUT, 60L);
	curl_easy_setopt(e, CURLOPT_USERAGENT, "pkmusik/1");
	if (curl_multi_add_handle(h->multi, e) != CURLM_OK)
		goto fail;
	return 0;
fail:
	if (e)
		curl_easy_cleanup(e);
	if (x)
		curl_slist_free_all(x->hdrs);
	free(x);
	return -1;
}

int mu_http_fds(struct mu_http *h, struct pollfd *fds, int max, int *timeout_ms)
{
	long t = -1;
	curl_multi_timeout(h->multi, &t);
	*timeout_ms = (int)t;
	struct curl_waitfd w[16];
	unsigned n = 0;
	if (max > 16)
		max = 16;
	if (curl_multi_waitfds(h->multi, w, max, &n) != CURLM_OK)
		return 0;
	for (unsigned i = 0; i < n; i++) {
		short ev = 0;
		if (w[i].events & CURL_WAIT_POLLIN)
			ev |= POLLIN;
		if (w[i].events & CURL_WAIT_POLLPRI)
			ev |= POLLPRI;
		if (w[i].events & CURL_WAIT_POLLOUT)
			ev |= POLLOUT;
		fds[i] = (struct pollfd){ .fd = w[i].fd, .events = ev };
	}
	return (int)n;
}

void mu_http_run(struct mu_http *h)
{
	int running;
	curl_multi_perform(h->multi, &running);
	CURLMsg *m;
	int left;
	while ((m = curl_multi_info_read(h->multi, &left)))
		if (m->msg == CURLMSG_DONE)
			finish(h, m->easy_handle, m->data.result);
}
