#include "state.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#include "json.h"

bool pp_appid_ok(const char *s)
{
	size_t n = strlen(s);
	if (!n || n >= PP_APPID_MAX)
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '.' && *s != '_' && *s != '-')
			return false;
	return true;
}

static bool topic_ok(const char *s)
{
	if (strncmp(s, "up", 2) || strlen(s) != 2 + PP_TOPIC_RAND)
		return false;
	for (s += 2; *s; s++)
		if (!isalnum((unsigned char)*s))
			return false;
	return true;
}

static bool id_ok(const char *s)
{
	if (strlen(s) >= PP_ID_MAX)
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-')
			return false;
	return true;
}

int pp_state_load(struct pp_state *s, const char *path, FILE *err)
{
	*s = (struct pp_state){ 0 };
	if (!path || !*path)
		return 0;
	snprintf(s->path, sizeof(s->path), "%s", path);
	FILE *f = fopen(path, "re");
	if (!f) {
		if (errno == ENOENT)
			return 0;
		if (err)
			fprintf(err, "pkpush: %s: %s\n", path, strerror(errno));
		return -1;
	}
	static char buf[16384];
	size_t len = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	struct mu_json j;
	if (len == sizeof(buf) - 1 || mu_json_parse(&j, buf, len)) {
		if (err)
			fprintf(err, "pkpush: %s: trasig eller för stor, börjar tomt\n", path);
		return -1;
	}
	char *since = mu_json_str(&j, mu_json_get(&j, 0, "since"));
	if (since && id_ok(since))
		snprintf(s->since, sizeof(s->since), "%s", since);
	free(since);
	int apps = mu_json_get(&j, 0, "apps");
	if (apps >= 0 && j.t[apps].type == JSMN_ARRAY) {
		int k = apps + 1;
		for (int e = 0; e < j.t[apps].size; e++, k = mu_json_skip(&j, k)) {
			char *app = mu_json_str(&j, mu_json_get(&j, k, "app"));
			char *topic = mu_json_str(&j, mu_json_get(&j, k, "topic"));
			if (app && topic && pp_appid_ok(app) && topic_ok(topic) && pp_state_find(s, app) < 0 &&
			    s->n < PP_APPS_MAX) {
				snprintf(s->r[s->n].app, PP_APPID_MAX, "%s", app);
				snprintf(s->r[s->n].topic, PP_TOPIC_MAX, "%s", topic);
				s->n++;
			} else if (err) {
				fprintf(err, "pkpush: %s: registrering %d hoppas över\n", path, e);
			}
			free(app);
			free(topic);
		}
	}
	mu_json_free(&j);
	return 0;
}

int pp_state_save(struct pp_state *s, FILE *err)
{
	if (!s->path[0])
		return 0;
	char tmp[sizeof(s->path) + 8];
	snprintf(tmp, sizeof(tmp), "%s.tmp", s->path);
	/* Ämnena är hemliga: bara vi får läsa filen. */
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f && fd >= 0)
		close(fd);
	if (f) {
		fprintf(f, "{\"since\":");
		mu_json_put_str(f, s->since);
		fprintf(f, ",\"apps\":[");
		for (int i = 0; i < s->n; i++) {
			fprintf(f, "%s{\"app\":", i ? "," : "");
			mu_json_put_str(f, s->r[i].app);
			fprintf(f, ",\"topic\":");
			mu_json_put_str(f, s->r[i].topic);
			fprintf(f, "}");
		}
		fprintf(f, "]}\n");
	}
	if (!f || fflush(f) || fsync(fileno(f)) || fclose(f) || rename(tmp, s->path)) {
		if (err)
			fprintf(err, "pkpush: kan inte spara %s: %s\n", s->path, strerror(errno));
		unlink(tmp);
		return -1;
	}
	return 0;
}

int pp_state_find(const struct pp_state *s, const char *app)
{
	for (int i = 0; i < s->n; i++)
		if (!strcmp(s->r[i].app, app))
			return i;
	return -1;
}

int pp_state_find_topic(const struct pp_state *s, const char *topic)
{
	for (int i = 0; i < s->n; i++)
		if (!strcmp(s->r[i].topic, topic))
			return i;
	return -1;
}

int pp_state_register(struct pp_state *s, const char *app)
{
	if (!pp_appid_ok(app))
		return -1;
	int i = pp_state_find(s, app);
	if (i >= 0)
		return i;
	if (s->n == PP_APPS_MAX)
		return -1;
	/* Ämnet är hemligheten: den som känner det kan skicka till appen. 62^14 ≈ 2^83. */
	static const char abc[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	unsigned char rnd[PP_TOPIC_RAND];
	char topic[PP_TOPIC_MAX] = "up";
	do {
		for (size_t got = 0; got < sizeof(rnd);) {
			ssize_t n = getrandom(rnd + got, sizeof(rnd) - got, 0);
			if (n < 0 && errno != EINTR)
				return -1;
			got += n > 0 ? (size_t)n : 0;
		}
		for (int k = 0; k < PP_TOPIC_RAND; k++)
			topic[2 + k] = abc[rnd[k] % 62]; /* 256 % 62 = 8: en liten slagsida, ofarlig */
		topic[2 + PP_TOPIC_RAND] = 0;
	} while (pp_state_find_topic(s, topic) >= 0);
	struct pp_reg *r = &s->r[s->n];
	snprintf(r->app, sizeof(r->app), "%s", app);
	snprintf(r->topic, sizeof(r->topic), "%s", topic);
	return s->n++;
}

int pp_state_unregister(struct pp_state *s, const char *app)
{
	int i = pp_state_find(s, app);
	if (i < 0)
		return -1;
	memmove(&s->r[i], &s->r[i + 1], (size_t)(s->n - i - 1) * sizeof(s->r[0]));
	s->n--;
	return 0;
}

void pp_state_endpoint(const struct pp_state *s, int i, const char *server, char *out, size_t size)
{
	snprintf(out, size, "%s/%s?up=1", server, s->r[i].topic);
}
