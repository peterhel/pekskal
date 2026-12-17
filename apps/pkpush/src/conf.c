#include "conf.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *trim(char *s)
{
	while (isspace((unsigned char)*s))
		s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

void pp_conf_parse(struct pp_conf *c, const char *text, const char *home, FILE *err)
{
	*c = (struct pp_conf){ .keepalive_s = PP_KEEPALIVE_S };
	snprintf(c->wake_sock, sizeof(c->wake_sock), "%s", PP_WAKE_SOCK);
	int line = 0;
	for (const char *s = text; *s;) {
		const char *e = strchr(s, '\n');
		if (!e)
			e = s + strlen(s);
		line++;
		char buf[1024];
		snprintf(buf, sizeof(buf), "%.*s", (int)(e - s < (long)sizeof(buf) ? e - s : (long)sizeof(buf) - 1), s);
		s = *e ? e + 1 : e;
		char *k = trim(buf);
		if (!*k || *k == '#')
			continue;
		char *eq = strchr(k, '=');
		if (!eq) {
			if (err)
				fprintf(err, "pkpush: push.conf:%d: saknar '=', hoppas över\n", line);
			continue;
		}
		*eq = 0;
		char *v = trim(eq + 1);
		k = trim(k);
		const char *why = NULL;
		if (!strcmp(k, "server")) {
			size_t n = strlen(v);
			while (n && v[n - 1] == '/')
				v[--n] = 0;
			if (strncmp(v, "https://", 8) && strncmp(v, "http://", 7))
				why = "server ska börja med https://";
			else if (n >= sizeof(c->server))
				why = "för lång server";
			else
				memcpy(c->server, v, n + 1);
		} else if (!strcmp(k, "token_file")) {
			int r = v[0] == '~' && v[1] == '/' && home ?
					snprintf(c->token_file, sizeof(c->token_file), "%s%s", home, v + 1) :
					snprintf(c->token_file, sizeof(c->token_file), "%s", v);
			if (r >= (int)sizeof(c->token_file) || (c->token_file[0] && c->token_file[0] != '/')) {
				c->token_file[0] = 0;
				why = "token_file ska vara en absolut sökväg (eller ~/…)";
			}
		} else if (!strcmp(k, "keepalive")) {
			char *end;
			long n = strtol(v, &end, 10);
			if (*end || end == v || n < 10 || n > 3600)
				why = "keepalive ska vara 10..3600 sekunder";
			else
				c->keepalive_s = (int)n;
		} else if (!strcmp(k, "wake_sock")) {
			if (strlen(v) >= sizeof(c->wake_sock) || (v[0] && v[0] != '/'))
				why = "wake_sock ska vara en absolut sökväg";
			else
				snprintf(c->wake_sock, sizeof(c->wake_sock), "%s", v);
		} else {
			why = "okänd nyckel";
		}
		if (why && err)
			fprintf(err, "pkpush: push.conf:%d: %s, hoppas över\n", line, why);
	}
}

int pp_conf_load(struct pp_conf *c, const char *path, const char *home, FILE *err)
{
	FILE *f = fopen(path, "re");
	if (!f) {
		pp_conf_parse(c, "", home, err);
		if (errno == ENOENT)
			return 0;
		if (err)
			fprintf(err, "pkpush: %s: %s\n", path, strerror(errno));
		return -1;
	}
	char buf[8192];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	pp_conf_parse(c, buf, home, err);
	return 0;
}

int pp_token_read(const char *path, char *tok, size_t size, FILE *err)
{
	tok[0] = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	struct stat st;
	const char *why = fd < 0 ? strerror(errno) : fstat(fd, &st) ? strerror(errno) :
			  !S_ISREG(st.st_mode) ? "ingen vanlig fil" :
			  st.st_uid != geteuid() ? "ägs inte av oss" :
			  st.st_mode & 077 ? "grupp eller andra har rättigheter (chmod 600)" : NULL;
	ssize_t n = why ? -1 : read(fd, tok, size - 1);
	if (fd >= 0)
		close(fd);
	if (!why && n < 0)
		why = strerror(errno);
	if (!why) {
		tok[n] = 0;
		tok[strcspn(tok, "\r\n")] = 0;
		if (!tok[0])
			why = "tom";
		else if ((size_t)n == size - 1)
			why = "för lång";
		for (const char *p = tok; !why && *p; p++)
			if ((unsigned char)*p < 0x21 || (unsigned char)*p > 0x7e)
				why = "otillåtna tecken"; /* hamnar i en HTTP-header */
	}
	if (why) {
		memset(tok, 0, size);
		if (err)
			fprintf(err, "pkpush: token-filen %s: %s; används inte\n", path, why);
		return -1;
	}
	return 0;
}
