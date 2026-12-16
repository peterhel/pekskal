#include "jf.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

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

static int items(struct mu_json *j, const char *json, size_t len)
{
	if (mu_json_parse(j, json, len))
		return -1;
	int arr = mu_json_get(j, 0, "Items");
	if (arr < 0 || j->t[arr].type != JSMN_ARRAY) {
		mu_json_free(j);
		return -1;
	}
	return arr;
}

/* Strängarna i en array ihop med ", " (malloc). */
static char *joined(const struct mu_json *j, int arr)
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
		char *s = mu_json_str(j, k);
		if (s && *s) {
			fprintf(m, "%s%s", first ? "" : ", ", s);
			first = 0;
		}
		free(s);
		k = mu_json_skip(j, k);
	}
	fclose(m);
	return out;
}

static int parse(const char *json, size_t len, struct mu_list *out, bool tracks)
{
	struct mu_json j;
	int arr = items(&j, json, len);
	if (arr < 0)
		return -1;
	int r = 0, k = arr + 1;
	for (int i = 0; i < j.t[arr].size && !r; i++, k = mu_json_skip(&j, k)) {
		char *name = mu_json_str(&j, mu_json_get(&j, k, "Name"));
		char *id = mu_json_str(&j, mu_json_get(&j, k, "Id"));
		char *sub = tracks ? joined(&j, mu_json_get(&j, k, "Artists")) : NULL;
		if (!sub || !*sub) {
			free(sub);
			sub = mu_json_str(&j, mu_json_get(&j, k, "AlbumArtist"));
		}
		if (name && valid_id(id)) {
			int idx = mu_json_get(&j, k, "IndexNumber");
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
	mu_json_free(&j);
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
