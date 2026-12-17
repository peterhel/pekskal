#include "recent.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int pk_recent_rank(const struct pk_recent *r, const char *name)
{
	for (int i = 0; i < r->n; i++)
		if (!strcmp(r->name[i], name))
			return i;
	return -1;
}

void pk_recent_touch(struct pk_recent *r, const char *name)
{
	int i = pk_recent_rank(r, name);
	if (i == 0)
		return;
	if (i < 0)
		i = r->n < PK_RECENT_MAX ? r->n++ : PK_RECENT_MAX - 1;
	memmove(r->name[1], r->name[0], (size_t)i * sizeof(r->name[0]));
	snprintf(r->name[0], sizeof(r->name[0]), "%s", name);
	r->dirty = true;
}

int pk_recent_load(struct pk_recent *r, const char *path, FILE *err)
{
	FILE *f = fopen(path, "re");
	if (!f) {
		if (errno != ENOENT && err)
			fprintf(err, "pekskal: %s: %s\n", path, strerror(errno));
		return -1;
	}
	r->n = 0;
	char line[PK_APP_NAME_MAX + 2];
	while (r->n < PK_RECENT_MAX && fgets(line, sizeof(line), f)) {
		size_t len = strcspn(line, "\n");
		bool whole = line[len] == '\n' || feof(f);
		line[len] = 0;
		if (!whole) { /* för långt för ett namn: hoppa över resten av raden */
			int c;
			while ((c = fgetc(f)) != EOF && c != '\n')
				;
			continue;
		}
		if (line[0] && len < PK_APP_NAME_MAX && pk_recent_rank(r, line) < 0)
			memcpy(r->name[r->n++], line, len + 1);
	}
	fclose(f);
	r->dirty = false;
	return 0;
}

int pk_recent_save(struct pk_recent *r, const char *path, FILE *err)
{
	char dir[PATH_MAX], tmp[PATH_MAX];
	snprintf(dir, sizeof(dir), "%s", path);
	if (snprintf(tmp, sizeof(tmp), "%s.ny", path) >= (int)sizeof(tmp))
		return -1;
	const char *d = dirname(dir);
	if (mkdir(d, 0755) && errno != EEXIST) {
		if (err)
			fprintf(err, "pekskal: %s: %s\n", d, strerror(errno));
		return -1;
	}
	FILE *f = fopen(tmp, "we");
	if (!f) {
		if (err)
			fprintf(err, "pekskal: %s: %s\n", tmp, strerror(errno));
		return -1;
	}
	for (int i = 0; i < r->n; i++)
		fprintf(f, "%s\n", r->name[i]);
	bool ok = !fflush(f) && !fsync(fileno(f));
	ok = !fclose(f) && ok;
	if (!ok || rename(tmp, path)) {
		if (err)
			fprintf(err, "pekskal: %s: %s\n", path, strerror(errno));
		unlink(tmp);
		return -1;
	}
	r->dirty = false;
	return 0;
}
