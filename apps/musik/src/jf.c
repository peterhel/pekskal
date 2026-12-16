#include "jf.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSMN_STATIC
#define JSMN_STRICT
#include "jsmn.h"

#define CLIENT "Client=\"pkmusik\", Device=\"pekskal\", DeviceId=\"pkmusik\", Version=\"1\""

static char *fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
static char *fmt(const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	char *s;
	int r = vasprintf(&s, f, ap);
	va_end(ap);
	return r < 0 ? NULL : s;
}

char *mu_jf_albums_url(const struct mu_conf *c)
{
	return fmt("%s/Items?userId=%s&IncludeItemTypes=MusicAlbum&Recursive=true"
		   "&SortBy=SortName&SortOrder=Ascending&EnableImages=false&EnableUserData=false",
		   c->jellyfin_url, c->jellyfin_user_id);
}

char *mu_jf_tracks_url(const struct mu_conf *c, const char *album_id)
{
	return fmt("%s/Items?userId=%s&ParentId=%s&IncludeItemTypes=Audio&Recursive=true"
		   "&SortBy=ParentIndexNumber,IndexNumber,SortName&SortOrder=Ascending"
		   "&EnableImages=false&EnableUserData=false",
		   c->jellyfin_url, c->jellyfin_user_id, album_id);
}

/* Servern skickar originalet om det ryms (format och bithastighet), annars mp3 i MAX_BITRATE. */
char *mu_jf_stream_url(const struct mu_conf *c, const char *track_id)
{
	return fmt("%s/Audio/%s/universal?UserId=%s&api_key=%s&DeviceId=pkmusik"
		   "&Container=mp3,opus,ogg,flac,m4a,aac&AudioCodec=mp3&TranscodingContainer=mp3"
		   "&TranscodingProtocol=http&MaxStreamingBitrate=%d",
		   c->jellyfin_url, track_id, c->jellyfin_user_id, c->jellyfin_token,
		   MU_JF_MAX_BITRATE);
}

char *mu_jf_auth_header(const struct mu_conf *c)
{
	return fmt("Authorization: MediaBrowser " CLIENT ", Token=\"%s\"", c->jellyfin_token);
}

/* ---- JSON ---- */

struct json {
	const char *s;
	jsmntok_t *t;
	int n;
};

static int tokenize(struct json *j, const char *s, size_t len)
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

/* Index efter token i och allt under den (utan rekursion: barnen ligger inom dess byte). */
static int skip(const struct json *j, int i)
{
	int k = i + 1;
	while (k < j->n && j->t[k].start < j->t[i].end)
		k++;
	return k;
}

static bool is(const struct json *j, int i, const char *str)
{
	size_t len = strlen(str);
	return j->t[i].type == JSMN_STRING && (size_t)(j->t[i].end - j->t[i].start) == len &&
	       !memcmp(j->s + j->t[i].start, str, len);
}

/* Värdets index för nyckeln key i objektet obj, -1 om den saknas. */
static int get(const struct json *j, int obj, const char *key)
{
	if (obj < 0 || j->t[obj].type != JSMN_OBJECT)
		return -1;
	int k = obj + 1;
	for (int i = 0; i < j->t[obj].size && k + 1 < j->n; i++) {
		if (is(j, k, key))
			return k + 1;
		k = skip(j, k + 1);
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

/* Strängen i token i, avkodad till UTF-8 (malloc). Styrtecken blir mellanslag. NULL om fel typ. */
static char *str(const struct json *j, int i)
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

/* Jellyfin-id:n är hex (med eller utan bindestreck). Allt annat släpps, det hamnar i adresser. */
static bool valid_id(const char *s)
{
	if (!s || !*s)
		return false;
	for (; *s; s++)
		if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '-'))
			return false;
	return true;
}

static int items(struct json *j, const char *json, size_t len)
{
	if (tokenize(j, json, len))
		return -1;
	int arr = get(j, 0, "Items");
	if (arr < 0 || j->t[arr].type != JSMN_ARRAY) {
		free(j->t);
		return -1;
	}
	return arr;
}

/* Strängarna i en array ihop med ", " (malloc). */
static char *joined(const struct json *j, int arr)
{
	if (arr < 0 || j->t[arr].type != JSMN_ARRAY)
		return NULL;
	char *out = NULL;
	size_t n = 0;
	FILE *m = open_memstream(&out, &n);
	if (!m)
		return NULL;
	int k = arr + 1, first = 1;
	for (int i = 0; i < j->t[arr].size; i++) {
		char *s = str(j, k);
		if (s && *s) {
			fprintf(m, "%s%s", first ? "" : ", ", s);
			first = 0;
		}
		free(s);
		k = skip(j, k);
	}
	fclose(m);
	return out;
}

static int parse(const char *json, size_t len, struct mu_list *out, bool tracks)
{
	struct json j;
	int arr = items(&j, json, len);
	if (arr < 0)
		return -1;
	int r = 0, k = arr + 1;
	for (int i = 0; i < j.t[arr].size && !r; i++, k = skip(&j, k)) {
		char *name = str(&j, get(&j, k, "Name")), *id = str(&j, get(&j, k, "Id"));
		char *sub = tracks ? joined(&j, get(&j, k, "Artists")) : NULL;
		if (!sub || !*sub) {
			free(sub);
			sub = str(&j, get(&j, k, "AlbumArtist"));
		}
		if (name && valid_id(id)) {
			int idx = get(&j, k, "IndexNumber");
			char *title = NULL;
			if (tracks && idx >= 0 && j.t[idx].type == JSMN_PRIMITIVE) {
				int num = atoi(json + j.t[idx].start);
				if (num > 0 && asprintf(&title, "%d. %s", num, name) < 0)
					title = NULL;
			}
			r = mu_list_add(out, title ? title : name, sub, id);
			free(title);
		}
		free(name);
		free(id);
		free(sub);
	}
	free(j.t);
	return r;
}

int mu_jf_parse_albums(const char *json, size_t len, struct mu_list *out)
{
	return parse(json, len, out, false);
}

int mu_jf_parse_tracks(const char *json, size_t len, struct mu_list *out)
{
	return parse(json, len, out, true);
}
