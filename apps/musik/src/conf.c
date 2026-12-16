#include "conf.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static char *trim(char *s, char *end)
{
	while (s < end && isspace((unsigned char)*s))
		s++;
	while (end > s && isspace((unsigned char)end[-1]))
		end--;
	*end = 0;
	return s;
}

static int set(char **dst, const char *v)
{
	char *s = strdup(v);
	if (!s)
		return -1;
	free(*dst);
	*dst = s;
	return 0;
}

static int set_dir(char **dst, const char *v, const char *home)
{
	if (v[0] != '~' || (v[1] && v[1] != '/'))
		return set(dst, v);
	char *s;
	if (asprintf(&s, "%s%s", home ? home : "", v + 1) < 0)
		return -1;
	free(*dst);
	*dst = s;
	return 0;
}

static int line(struct mu_conf *c, char *s, char *end, const char *home)
{
	/* Kommentar bara när # står först på raden: i värden (URL-fragment, nycklar) hör det till. */
	char *first = s;
	while (first < end && isspace((unsigned char)*first))
		first++;
	if (first < end && *first == '#')
		return 0;
	char *eq = memchr(s, '=', end - s);
	if (!eq)
		return 0;
	char *key = trim(s, eq), *val = trim(eq + 1, end);
	if (!*val)
		return 0;
	if (!strcmp(key, "jellyfin_url")) {
		size_t n = strlen(val);
		while (n > 1 && val[n - 1] == '/')
			val[--n] = 0;
		return set(&c->jellyfin_url, val);
	}
	if (!strcmp(key, "jellyfin_user_id"))
		return set(&c->jellyfin_user_id, val);
	if (!strcmp(key, "jellyfin_token"))
		return set(&c->jellyfin_token, val);
	if (!strcmp(key, "music_dir"))
		return set_dir(&c->music_dir, val, home);
	if (!strcmp(key, "spelare_start")) {
		c->no_spawn = !strcmp(val, "nej") || !strcmp(val, "no") || !strcmp(val, "0");
		return 0;
	}
	if (!strcmp(key, "radio")) {
		char *bar = strchr(val, '|');
		if (!bar)
			return 0;
		char *name = trim(val, bar), *url = trim(bar + 1, bar + 1 + strlen(bar + 1));
		if (!*name || !*url)
			return 0;
		return mu_list_add(&c->radio, name, "", url);
	}
	return 0;
}

int mu_conf_parse(struct mu_conf *c, const char *text, const char *home)
{
	char *buf = strdup(text);
	if (!buf)
		return -1;
	int r = 0;
	for (char *s = buf; *s && !r;) {
		char *nl = strchr(s, '\n');
		char *end = nl ? nl : s + strlen(s);
		r = line(c, s, end, home);
		s = nl ? nl + 1 : end;
	}
	free(buf);
	if (!r && !c->music_dir)
		r = set_dir(&c->music_dir, "~/Musik", home);
	return r;
}

int mu_conf_load(struct mu_conf *c, const char *path, const char *home)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return mu_conf_parse(c, "", home);
	struct stat st;
	if (fstat(fileno(f), &st) == 0 && (st.st_mode & 077)) {
		c->readable_by_others = true;
		fprintf(stderr, "pkmusik: varning: %s kan läsas av andra än ägaren (läge %03o) och kan "
				"innehålla nycklar; chmod 600 %s\n", path, (unsigned)(st.st_mode & 0777), path);
	}
	char *text = NULL;
	size_t n = 0;
	FILE *m = open_memstream(&text, &n);
	if (!m) {
		fclose(f);
		return -1;
	}
	char buf[4096];
	size_t got;
	while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
		fwrite(buf, 1, got, m);
	fclose(f);
	if (fclose(m)) {
		free(text);
		return -1;
	}
	int r = mu_conf_parse(c, text, home);
	free(text);
	return r;
}

void mu_conf_free(struct mu_conf *c)
{
	free(c->jellyfin_url);
	free(c->jellyfin_user_id);
	free(c->jellyfin_token);
	free(c->music_dir);
	mu_list_clear(&c->radio);
	*c = (struct mu_conf){ 0 };
}

bool mu_conf_jellyfin_ok(const struct mu_conf *c)
{
	return c->jellyfin_url && c->jellyfin_user_id && c->jellyfin_token;
}
