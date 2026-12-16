#include "proto.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "json.h"

int mu_playlist_add(struct mu_playlist *l, const char *name, const char *sub, const char *url, const char *src)
{
	if (l->n == l->cap) {
		int cap = l->cap ? l->cap * 2 : 16;
		struct mu_entry *v = realloc(l->v, cap * sizeof(*v));
		if (!v)
			return -1;
		l->v = v;
		l->cap = cap;
	}
	struct mu_entry *e = &l->v[l->n];
	e->name = strdup(name ? name : "");
	e->sub = strdup(sub ? sub : "");
	e->url = strdup(url ? url : "");
	e->src = strdup(src ? src : "");
	if (!e->name || !e->sub || !e->url || !e->src) {
		free(e->name);
		free(e->sub);
		free(e->url);
		free(e->src);
		return -1;
	}
	l->n++;
	return 0;
}

void mu_playlist_clear(struct mu_playlist *l)
{
	for (int i = 0; i < l->n; i++) {
		free(l->v[i].name);
		free(l->v[i].sub);
		free(l->v[i].url);
		free(l->v[i].src);
	}
	free(l->v);
	*l = (struct mu_playlist){ 0 };
}

static void put_list(FILE *f, const struct mu_playlist *l)
{
	fputc('[', f);
	for (int i = 0; i < l->n; i++) {
		const struct mu_entry *e = &l->v[i];
		fputs(i ? ",{\"name\":" : "{\"name\":", f);
		mu_json_put_str(f, e->name);
		fputs(",\"sub\":", f);
		mu_json_put_str(f, e->sub);
		fputs(",\"url\":", f);
		mu_json_put_str(f, e->url);
		fputs(",\"src\":", f);
		mu_json_put_str(f, e->src);
		fputc('}', f);
	}
	fputc(']', f);
}

/* Det som skrivits till f (open_memstream(out, …)), NULL om något gick fel. *out sätts först
 * av fclose. */
static char *done(FILE *f, char **out)
{
	bool bad = ferror(f);
	if (fclose(f) || bad) {
		free(*out);
		return NULL;
	}
	return *out;
}

char *mu_playlist_json(const struct mu_playlist *l)
{
	char *out = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&out, &n);
	if (!f)
		return NULL;
	put_list(f, l);
	return done(f, &out);
}

static int parse_list(const struct mu_json *j, int arr, struct mu_playlist *out)
{
	if (arr < 0 || j->t[arr].type != JSMN_ARRAY)
		return -1;
	int k = arr + 1, r = 0;
	for (int i = 0; i < j->t[arr].size && !r; i++, k = mu_json_skip(j, k)) {
		char *name = mu_json_str(j, mu_json_get(j, k, "name"));
		char *sub = mu_json_str(j, mu_json_get(j, k, "sub"));
		char *url = mu_json_str(j, mu_json_get(j, k, "url"));
		char *src = mu_json_str(j, mu_json_get(j, k, "src"));
		r = name && url && *url ? mu_playlist_add(out, name, sub, url, src) : -1;
		free(name);
		free(sub);
		free(url);
		free(src);
	}
	return r;
}

int mu_playlist_parse(const char *json, size_t len, struct mu_playlist *out)
{
	struct mu_json j;
	if (mu_json_parse(&j, json, len))
		return -1;
	int r = parse_list(&j, 0, out);
	mu_json_free(&j);
	return r;
}

static const struct {
	const char *name;
	enum mu_op op;
} ops[] = {
	{ "play", MU_OP_PLAY },     { "pause", MU_OP_PAUSE }, { "resume", MU_OP_RESUME },
	{ "toggle", MU_OP_TOGGLE }, { "next", MU_OP_NEXT },   { "prev", MU_OP_PREV },
	{ "seek", MU_OP_SEEK },     { "stop", MU_OP_STOP },   { "volume", MU_OP_VOLUME },
	{ "state", MU_OP_STATE },   { "subscribe", MU_OP_SUBSCRIBE }, { "release", MU_OP_RELEASE },
};

/* Ett tal som är hela s. */
static int number(const char *s, double *v)
{
	char *end;
	errno = 0;
	*v = strtod(s, &end);
	return *s && !errno && !*end && *v == *v ? 0 : -1;
}

int mu_cmd_parse(const char *line, struct mu_cmd *c, const char **err)
{
	*c = (struct mu_cmd){ 0 };
	size_t w = strcspn(line, " ");
	const char *arg = line[w] ? line + w + 1 : NULL;
	size_t i = 0;
	while (i < sizeof(ops) / sizeof(ops[0]) && (strlen(ops[i].name) != w || memcmp(ops[i].name, line, w)))
		i++;
	if (i == sizeof(ops) / sizeof(ops[0])) {
		*err = "okänt kommando";
		return -1;
	}
	c->op = ops[i].op;
	bool wants_arg = c->op == MU_OP_PLAY || c->op == MU_OP_SEEK || c->op == MU_OP_VOLUME;
	if (wants_arg != (arg != NULL)) {
		*err = wants_arg ? "argument saknas" : "kommandot tar inga argument";
		return -1;
	}
	if (c->op == MU_OP_SEEK || c->op == MU_OP_VOLUME) {
		if (number(arg, &c->num) || c->num < 0 || (c->op == MU_OP_VOLUME && c->num > 100)) {
			*err = c->op == MU_OP_SEEK ? "seek SEK (>= 0)" : "volume 0-100";
			return -1;
		}
		return 0;
	}
	if (c->op != MU_OP_PLAY)
		return 0;
	/* play LISTA INDEX: indexet efter sista mellanslaget, listan före. */
	const char *sp = strrchr(arg, ' ');
	double idx;
	if (!sp || number(sp + 1, &idx) || idx != (int)idx) {
		*err = "play LISTA INDEX";
		return -1;
	}
	if (mu_playlist_parse(arg, sp - arg, &c->list) || !c->list.n) {
		mu_playlist_clear(&c->list);
		*err = "trasig spellista";
		return -1;
	}
	if (idx < 0 || idx >= c->list.n) {
		mu_playlist_clear(&c->list);
		*err = "index utanför listan";
		return -1;
	}
	c->index = (int)idx;
	return 0;
}

char *mu_cmd_play(const struct mu_playlist *l, int index)
{
	char *out = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&out, &n);
	if (!f)
		return NULL;
	fputs("play ", f);
	put_list(f, l);
	fprintf(f, " %d", index);
	return done(f, &out);
}

static void put_key_str(FILE *f, const char *key, const char *s)
{
	fprintf(f, ",\"%s\":", key);
	mu_json_put_str(f, s);
}

char *mu_state_json(const struct mu_state *s)
{
	char *out = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&out, &n);
	if (!f)
		return NULL;
	fprintf(f, "{\"index\":%d,\"count\":%d,\"paused\":%s,\"duration\":%.3f,\"position\":%.3f,\"volume\":%d",
		s->index, s->count, s->paused ? "true" : "false", s->dur, s->pos, s->volume);
	put_key_str(f, "title", s->title);
	put_key_str(f, "sub", s->sub);
	put_key_str(f, "src", s->src);
	put_key_str(f, "media_title", s->media_title);
	put_key_str(f, "artist", s->artist);
	if (s->error) {
		put_key_str(f, "error", s->error);
		put_key_str(f, "error_title", s->error_title);
	}
	fputc('}', f);
	return done(f, &out);
}

int mu_state_parse(const char *json, size_t len, struct mu_state *out)
{
	*out = (struct mu_state){ .index = -1 };
	struct mu_json j;
	if (mu_json_parse(&j, json, len))
		return -1;
	if (j.t[0].type != JSMN_OBJECT) {
		mu_json_free(&j);
		return -1;
	}
	out->index = (int)mu_json_num(&j, mu_json_get(&j, 0, "index"), -1);
	out->count = (int)mu_json_num(&j, mu_json_get(&j, 0, "count"), 0);
	out->paused = mu_json_bool(&j, mu_json_get(&j, 0, "paused"), false);
	out->dur = mu_json_num(&j, mu_json_get(&j, 0, "duration"), 0);
	out->pos = mu_json_num(&j, mu_json_get(&j, 0, "position"), 0);
	out->volume = (int)mu_json_num(&j, mu_json_get(&j, 0, "volume"), 100);
	out->title = mu_json_str(&j, mu_json_get(&j, 0, "title"));
	out->sub = mu_json_str(&j, mu_json_get(&j, 0, "sub"));
	out->src = mu_json_str(&j, mu_json_get(&j, 0, "src"));
	out->media_title = mu_json_str(&j, mu_json_get(&j, 0, "media_title"));
	out->artist = mu_json_str(&j, mu_json_get(&j, 0, "artist"));
	out->error = mu_json_str(&j, mu_json_get(&j, 0, "error"));
	out->error_title = mu_json_str(&j, mu_json_get(&j, 0, "error_title"));
	mu_json_free(&j);
	return 0;
}

void mu_state_clear(struct mu_state *s)
{
	free(s->title);
	free(s->sub);
	free(s->src);
	free(s->media_title);
	free(s->artist);
	free(s->error);
	free(s->error_title);
	*s = (struct mu_state){ .index = -1 };
}

char *mu_saved_json(const struct mu_playlist *l, int index, double pos)
{
	char *out = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&out, &n);
	if (!f)
		return NULL;
	fprintf(f, "{\"index\":%d,\"position\":%.3f,\"list\":", index, pos);
	put_list(f, l);
	fputs("}\n", f);
	return done(f, &out);
}

int mu_saved_parse(const char *json, size_t len, struct mu_playlist *l, int *index, double *pos)
{
	struct mu_json j;
	if (mu_json_parse(&j, json, len))
		return -1;
	int r = parse_list(&j, mu_json_get(&j, 0, "list"), l);
	*index = (int)mu_json_num(&j, mu_json_get(&j, 0, "index"), -1);
	*pos = mu_json_num(&j, mu_json_get(&j, 0, "position"), 0);
	mu_json_free(&j);
	if (r || *index < 0 || *index >= l->n || !(*pos >= 0)) {
		mu_playlist_clear(l);
		return -1;
	}
	return 0;
}

int mu_sock_path(char *buf, size_t n)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char d[64];
	struct stat st;
	uid_t uid = getuid();
	if (!dir || !*dir) {
		snprintf(d, sizeof(d), "/run/user/%u", (unsigned)uid);
		if (stat(d, &st) || !S_ISDIR(st.st_mode) || st.st_uid != uid) {
			snprintf(d, sizeof(d), "/tmp/pekskal-runtime-%u", (unsigned)uid);
			if (mkdir(d, 0700) && errno != EEXIST)
				return -1;
			if (lstat(d, &st) || !S_ISDIR(st.st_mode) || st.st_uid != uid || (st.st_mode & 077))
				return -1;
		}
		dir = d;
	}
	int r = snprintf(buf, n, "%s/" MU_SOCK_NAME, dir);
	return r < 0 || (size_t)r >= n ? -1 : 0;
}

bool mu_unit_present(const char *unit_file, const char *sock)
{
	struct stat st;
	return access(unit_file, F_OK) == 0 || (stat(sock, &st) == 0 && S_ISSOCK(st.st_mode));
}
