#include "localdir.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *const exts[] = { "mp3", "flac", "ogg", "opus", "m4a" };

bool mu_local_is_audio(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot || dot == name)
		return false;
	for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++)
		if (!strcasecmp(dot + 1, exts[i]))
			return true;
	return false;
}

/* Gå igenom dir: mappar till albums (om inte NULL), ljudfiler till tracks (om inte NULL). */
static int scan(const char *dir, struct mu_list *albums, struct mu_list *tracks)
{
	DIR *d = opendir(dir);
	if (!d)
		return -1;
	int r = 0;
	struct dirent *e;
	while (!r && (e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		char *path;
		if (asprintf(&path, "%s/%s", dir, e->d_name) < 0) {
			r = -1;
			break;
		}
		struct stat st;
		if (stat(path, &st) == 0) {
			if (S_ISDIR(st.st_mode) && albums) {
				r = mu_list_add(albums, e->d_name, "", path);
			} else if (S_ISREG(st.st_mode) && tracks && mu_local_is_audio(e->d_name)) {
				char *title = strdup(e->d_name);
				if (title) {
					*strrchr(title, '.') = 0;
					r = mu_list_add(tracks, title, "", path);
					free(title);
				} else {
					r = -1;
				}
			}
		}
		free(path);
	}
	closedir(d);
	return r;
}

int mu_local_albums(const char *dir, struct mu_list *out)
{
	struct mu_list loose = { 0 };
	int n0 = out->n;
	int r = scan(dir, out, &loose);
	if (!r) {
		/* Sortera bara det som lades till här. */
		struct mu_list added = { out->v + n0, out->n - n0, out->n - n0 };
		mu_list_sort(&added);
		if (loose.n && !(r = mu_list_add(out, MU_LOCAL_LOOSE, "", dir))) {
			struct mu_item it = out->v[out->n - 1];
			memmove(out->v + n0 + 1, out->v + n0, (out->n - 1 - n0) * sizeof(it));
			out->v[n0] = it;
		}
	}
	mu_list_clear(&loose);
	return r;
}

int mu_local_tracks(const char *dir, struct mu_list *out)
{
	int n0 = out->n;
	int r = scan(dir, NULL, out);
	struct mu_list added = { out->v + n0, out->n - n0, out->n - n0 };
	mu_list_sort(&added);
	return r;
}
