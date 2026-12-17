#include "ntfy.h"

#include <stdlib.h>
#include <string.h>

#include "json.h"

void pp_ntfy_init(struct pp_ntfy *p, pp_ntfy_cb cb, void *data)
{
	*p = (struct pp_ntfy){ .cb = cb, .data = data };
}

void pp_ntfy_reset(struct pp_ntfy *p)
{
	p->len = 0;
	p->skipping = false;
}

long pp_base64_decode(const char *in, size_t len, unsigned char *out)
{
	unsigned acc = 0;
	int bits = 0;
	long n = 0;
	for (size_t i = 0; i < len; i++) {
		char c = in[i];
		int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
			c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
		if (c == '=')
			break;
		if (v < 0)
			return -1;
		acc = acc << 6 | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[n++] = (unsigned char)(acc >> bits);
		}
	}
	return n;
}

/* Strängen i token i som den står i JSON-texten (för id och ämne: inga escape-tecken i dem). */
static void raw(const struct mu_json *j, int i, char *out, size_t size)
{
	out[0] = 0;
	if (i >= 0 && j->t[i].type == JSMN_STRING)
		snprintf(out, size, "%.*s", j->t[i].end - j->t[i].start, j->s + j->t[i].start);
}

/*
 * Meddelandets text, avkodad. mu_json_str gör styrtecken till mellanslag (för visning); här
 * behövs exakt det som skickades, så escape-sekvenserna avkodas för hand. -1 vid fel.
 */
static long unescape(const char *s, size_t len, char *out)
{
	size_t n = 0;
	for (size_t i = 0; i < len; i++) {
		if (s[i] != '\\') {
			out[n++] = s[i];
			continue;
		}
		if (++i == len)
			return -1;
		switch (s[i]) {
		case '"': case '\\': case '/': out[n++] = s[i]; break;
		case 'b': out[n++] = '\b'; break;
		case 'f': out[n++] = '\f'; break;
		case 'n': out[n++] = '\n'; break;
		case 'r': out[n++] = '\r'; break;
		case 't': out[n++] = '\t'; break;
		case 'u': {
			if (i + 4 >= len || strspn((char[5]){ s[i + 1], s[i + 2], s[i + 3], s[i + 4], 0 }, "0123456789abcdefABCDEF") != 4)
				return -1;
			unsigned cp = (unsigned)strtoul((char[5]){ s[i + 1], s[i + 2], s[i + 3], s[i + 4], 0 }, NULL, 16);
			i += 4;
			/* Ett surrogatpar: \uD8xx\uDCxx. */
			if (cp >= 0xd800 && cp < 0xdc00 && i + 6 < len && s[i + 1] == '\\' && s[i + 2] == 'u') {
				unsigned lo = (unsigned)strtoul((char[5]){ s[i + 3], s[i + 4], s[i + 5], s[i + 6], 0 }, NULL, 16);
				if (lo >= 0xdc00 && lo < 0xe000) {
					cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
					i += 6;
				}
			}
			if (cp < 0x80) {
				out[n++] = (char)cp;
			} else if (cp < 0x800) {
				out[n++] = (char)(0xc0 | cp >> 6);
				out[n++] = (char)(0x80 | (cp & 0x3f));
			} else if (cp < 0x10000) {
				out[n++] = (char)(0xe0 | cp >> 12);
				out[n++] = (char)(0x80 | (cp >> 6 & 0x3f));
				out[n++] = (char)(0x80 | (cp & 0x3f));
			} else {
				out[n++] = (char)(0xf0 | cp >> 18);
				out[n++] = (char)(0x80 | (cp >> 12 & 0x3f));
				out[n++] = (char)(0x80 | (cp >> 6 & 0x3f));
				out[n++] = (char)(0x80 | (cp & 0x3f));
			}
			break;
		}
		default: return -1;
		}
	}
	return (long)n;
}

static void line(struct pp_ntfy *p, const char *s, size_t len)
{
	while (len && (s[len - 1] == '\r' || s[len - 1] == ' '))
		len--;
	if (!len)
		return;
	struct mu_json j;
	if (mu_json_parse(&j, s, len)) {
		p->bad++;
		return;
	}
	char id[64], topic[128], event[32], enc[16];
	raw(&j, mu_json_get(&j, 0, "id"), id, sizeof(id));
	raw(&j, mu_json_get(&j, 0, "topic"), topic, sizeof(topic));
	raw(&j, mu_json_get(&j, 0, "event"), event, sizeof(event));
	raw(&j, mu_json_get(&j, 0, "encoding"), enc, sizeof(enc));
	struct pp_ntfy_event ev = { .id = id, .topic = topic, .body = "", .priority = 3 };
	ev.type = !strcmp(event, "open") ? PP_NTFY_OPEN : !strcmp(event, "keepalive") ? PP_NTFY_KEEPALIVE :
		  !strcmp(event, "message") ? PP_NTFY_MESSAGE : PP_NTFY_OTHER;
	int pr = (int)mu_json_num(&j, mu_json_get(&j, 0, "priority"), 3);
	ev.priority = pr >= 1 && pr <= 5 ? pr : 3;
	char *body = NULL;
	int m = mu_json_get(&j, 0, "message");
	if (ev.type == PP_NTFY_MESSAGE && m >= 0 && j.t[m].type == JSMN_STRING) {
		size_t mlen = (size_t)(j.t[m].end - j.t[m].start);
		body = malloc(mlen + 4);
		long n = body ? unescape(j.s + j.t[m].start, mlen, body) : -1;
		if (n >= 0 && !strcmp(enc, "base64"))
			n = pp_base64_decode(body, (size_t)n, (unsigned char *)body);
		if (n < 0) {
			p->bad++;
			free(body);
			mu_json_free(&j);
			return;
		}
		body[n] = 0;
		ev.body = body;
		ev.body_len = (size_t)n;
	}
	mu_json_free(&j);
	p->cb(p->data, &ev);
	free(body);
}

void pp_ntfy_feed(struct pp_ntfy *p, const char *buf, size_t len)
{
	while (len) {
		const char *nl = memchr(buf, '\n', len);
		size_t take = nl ? (size_t)(nl - buf) : len;
		if (!p->skipping && p->len + take <= sizeof(p->line)) {
			memcpy(p->line + p->len, buf, take);
			p->len += take;
		} else if (!p->skipping) {
			p->skipping = true;
			p->bad++;
		}
		if (nl) {
			if (!p->skipping)
				line(p, p->line, p->len);
			p->len = 0;
			p->skipping = false;
			take++;
		}
		buf += take;
		len -= take;
	}
}
