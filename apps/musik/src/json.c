/* jsmn:s kod finns här, en gång; json.h tar bara med dess deklarationer. */
#define JSMN_STRICT
#include "jsmn.h"

#include "json.h"

#include <stdlib.h>
#include <string.h>

int mu_json_parse(struct mu_json *j, const char *s, size_t len)
{
	jsmn_parser p;
	jsmn_init(&p);
	int n = jsmn_parse(&p, s, len, NULL, 0);
	if (n < 1)
		return -1;
	j->t = malloc(n * sizeof(*j->t));
	if (!j->t)
		return -1;
	jsmn_init(&p);
	if (jsmn_parse(&p, s, len, j->t, n) != n) {
		free(j->t);
		return -1;
	}
	j->s = s;
	j->n = n;
	return 0;
}

/* Utan rekursion: barnen ligger inom tokens byte. */
int mu_json_skip(const struct mu_json *j, int i)
{
	int k = i + 1;
	while (k < j->n && j->t[k].start < j->t[i].end)
		k++;
	return k;
}

static bool is(const struct mu_json *j, int i, const char *str)
{
	size_t len = strlen(str);
	return j->t[i].type == JSMN_STRING && (size_t)(j->t[i].end - j->t[i].start) == len &&
	       !memcmp(j->s + j->t[i].start, str, len);
}

int mu_json_get(const struct mu_json *j, int obj, const char *key)
{
	if (obj < 0 || j->t[obj].type != JSMN_OBJECT)
		return -1;
	int k = obj + 1;
	for (int i = 0; i < j->t[obj].size && k + 1 < j->n; i++) {
		if (is(j, k, key))
			return k + 1;
		k = mu_json_skip(j, k + 1);
	}
	return -1;
}

static void put_utf8(char **o, unsigned cp)
{
	unsigned char *p = (unsigned char *)*o;
	if (cp < 0x80) {
		*p++ = cp;
	} else if (cp < 0x800) {
		*p++ = 0xc0 | cp >> 6;
		*p++ = 0x80 | (cp & 0x3f);
	} else if (cp < 0x10000) {
		*p++ = 0xe0 | cp >> 12;
		*p++ = 0x80 | (cp >> 6 & 0x3f);
		*p++ = 0x80 | (cp & 0x3f);
	} else {
		*p++ = 0xf0 | cp >> 18;
		*p++ = 0x80 | (cp >> 12 & 0x3f);
		*p++ = 0x80 | (cp >> 6 & 0x3f);
		*p++ = 0x80 | (cp & 0x3f);
	}
	*o = (char *)p;
}

static int hex4(const char *s, const char *end)
{
	if (end - s < 4)
		return -1;
	int v = 0;
	for (int i = 0; i < 4; i++) {
		char c = s[i];
		int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
			: c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		if (d < 0)
			return -1;
		v = v << 4 | d;
	}
	return v;
}

char *mu_json_str(const struct mu_json *j, int i)
{
	if (i < 0 || j->t[i].type != JSMN_STRING)
		return NULL;
	const char *s = j->s + j->t[i].start, *end = j->s + j->t[i].end;
	/* \uXXXX (6 byte) blir högst 3 byte, ett par (12 byte) 4 byte: aldrig längre än källan. */
	char *out = malloc(end - s + 1), *o = out;
	if (!out)
		return NULL;
	while (s < end) {
		char c = *s++;
		if (c != '\\') {
			*o++ = (unsigned char)c < 0x20 ? ' ' : c;
			continue;
		}
		if (s == end)
			break;
		c = *s++;
		switch (c) {
		case 'n': case 't': case 'r': case 'b': case 'f': *o++ = ' '; break;
		case 'u': {
			int cp = hex4(s, end);
			if (cp < 0) {
				cp = 0xfffd;
			} else {
				s += 4;
				if (cp >= 0xd800 && cp < 0xdc00 && end - s >= 6 && s[0] == '\\' && s[1] == 'u') {
					int lo = hex4(s + 2, end);
					if (lo >= 0xdc00 && lo < 0xe000) {
						cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
						s += 6;
					}
				}
				if (cp >= 0xd800 && cp < 0xe000)
					cp = 0xfffd;
				else if (cp < 0x20)
					cp = ' ';
			}
			put_utf8(&o, cp);
			break;
		}
		default: *o++ = c; break; /* \" \\ \/ */
		}
	}
	*o = 0;
	return out;
}

void mu_json_free(struct mu_json *j)
{
	free(j->t);
	j->t = NULL;
	j->n = 0;
}

double mu_json_num(const struct mu_json *j, int i, double def)
{
	if (i < 0 || j->t[i].type != JSMN_PRIMITIVE)
		return def;
	char buf[64], *end;
	int len = j->t[i].end - j->t[i].start;
	if (len <= 0 || len >= (int)sizeof(buf))
		return def;
	memcpy(buf, j->s + j->t[i].start, len);
	buf[len] = 0;
	double v = strtod(buf, &end);
	return end == buf + len ? v : def;
}

bool mu_json_bool(const struct mu_json *j, int i, bool def)
{
	if (i < 0 || j->t[i].type != JSMN_PRIMITIVE)
		return def;
	const char *s = j->s + j->t[i].start;
	if (s[0] == 't')
		return true;
	if (s[0] == 'f')
		return false;
	return def;
}

/* Längden på den giltiga UTF-8-sekvensen i p, 0 om ogiltig. *bad = byte att ersätta med en
 * U+FFFD (den längsta början som kunde ha blivit giltig, minst 1). */
static int utf8_len(const unsigned char *p, int *bad)
{
	int n;
	unsigned char lo = 0x80, hi = 0xbf; /* tillåtet för andra byten */
	if (*p < 0xc2 || *p > 0xf4)
		n = 0;
	else if (*p < 0xe0)
		n = 2;
	else if (*p < 0xf0) {
		n = 3;
		if (*p == 0xe0)
			lo = 0xa0; /* överlång */
		else if (*p == 0xed)
			hi = 0x9f; /* surrogat */
	} else {
		n = 4;
		if (*p == 0xf0)
			lo = 0x90;
		else if (*p == 0xf4)
			hi = 0x8f; /* över U+10FFFF */
	}
	int i = 1;
	for (; i < n; i++) {
		if (p[i] < lo || p[i] > hi)
			break;
		lo = 0x80, hi = 0xbf;
	}
	*bad = i;
	return n && i == n ? n : 0;
}

void mu_json_put_str(FILE *f, const char *s)
{
	if (!s) {
		fputs("null", f);
		return;
	}
	fputc('"', f);
	for (const unsigned char *p = (const unsigned char *)s; *p;) {
		if (*p == '"' || *p == '\\')
			fprintf(f, "\\%c", *p++);
		else if (*p < 0x20)
			fprintf(f, "\\u%04x", *p++);
		else if (*p < 0x80)
			fputc(*p++, f);
		else {
			/* Ogiltig UTF-8 (en ICY-titel i Latin-1) blir U+FFFD: JSON ut är alltid giltig. */
			int bad, n = utf8_len(p, &bad);
			if (n)
				fwrite(p, 1, n, f);
			else
				fputs("\xef\xbf\xbd", f);
			p += n ? n : bad;
		}
	}
	fputc('"', f);
}
