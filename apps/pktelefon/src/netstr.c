#include "netstr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *pt_ns_encode(const char *s, size_t n, size_t *out_len)
{
	char head[24];
	int h = snprintf(head, sizeof(head), "%zu:", n);
	char *out = malloc(h + n + 2);
	if (!out)
		return NULL;
	memcpy(out, head, h);
	memcpy(out + h, s, n);
	out[h + n] = ',';
	out[h + n + 1] = 0;
	if (out_len)
		*out_len = h + n + 1;
	return out;
}

static void drop_used(struct pt_ns *d)
{
	if (!d->used)
		return;
	memmove(d->buf, d->buf + d->used, d->len - d->used);
	d->len -= d->used;
	d->used = 0;
}

int pt_ns_feed(struct pt_ns *d, const char *data, size_t n)
{
	drop_used(d);
	if (d->len + n + 1 > d->cap) {
		size_t cap = d->cap ? d->cap : 1024;
		while (cap < d->len + n + 1)
			cap *= 2;
		char *b = realloc(d->buf, cap);
		if (!b)
			return -1;
		d->buf = b;
		d->cap = cap;
	}
	memcpy(d->buf + d->len, data, n);
	d->len += n;
	return 0;
}

int pt_ns_next(struct pt_ns *d, const char **msg, size_t *n)
{
	drop_used(d);
	size_t len = 0, i = 0;
	for (; i < d->len && d->buf[i] != ':'; i++) {
		if (d->buf[i] < '0' || d->buf[i] > '9' || i >= 6)
			return -1;
		len = len * 10 + (d->buf[i] - '0');
	}
	if (i == d->len)
		return 0;
	if (i == 0 || len > PT_NS_MAX)
		return -1;
	size_t start = i + 1;
	if (d->len < start + len + 1)
		return 0;
	if (d->buf[start + len] != ',')
		return -1;
	d->buf[start + len] = 0; /* kommat blir avslutningen */
	*msg = d->buf + start;
	*n = len;
	d->used = start + len + 1;
	return 1;
}

void pt_ns_reset(struct pt_ns *d)
{
	d->len = d->used = 0;
}

void pt_ns_free(struct pt_ns *d)
{
	free(d->buf);
	*d = (struct pt_ns){ 0 };
}
