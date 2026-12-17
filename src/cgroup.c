#include "cgroup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int pk_cg_own(const char *proc_file, const char *mount, char *out, size_t size)
{
	FILE *f = fopen(proc_file, "re");
	if (!f)
		return -1;
	char line[PK_CG_PATH_MAX];
	int ret = -1;
	while (ret && fgets(line, sizeof(line), f)) {
		if (strncmp(line, "0::/", 4))
			continue;
		line[strcspn(line, "\n")] = 0;
		/* '0::/' = roten: ingen snedstreck sist. */
		const char *p = line[4] ? line + 3 : "";
		ret = snprintf(out, size, "%s%s", mount, p) < (int)size ? 0 : -1;
	}
	fclose(f);
	return ret;
}

static int write_str(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC); /* som echo >: cgroupfs bryr sig inte */
	if (fd < 0)
		return -1;
	size_t len = strlen(text);
	int ret = write(fd, text, len) == (ssize_t)len ? 0 : -1;
	int e = errno;
	close(fd);
	errno = e;
	return ret;
}

static int app_path(const struct pk_cgroup *cg, int i, const char *file, char *out, size_t size)
{
	int n = file ? snprintf(out, size, "%s/app-%d/%s", cg->root, i, file) : snprintf(out, size, "%s/app-%d", cg->root, i);
	return n < (int)size ? 0 : -1;
}

/* Tina och ta bort app-* i root; de som har processer kvar står kvar, tinade. */
static void sweep(struct pk_cgroup *cg, const char *why)
{
	DIR *d = opendir(cg->root);
	if (!d)
		return;
	char path[PK_CG_PATH_MAX + 288]; /* root, namnet (högst 255) och filen */
	for (struct dirent *de; (de = readdir(d));) {
		if (strncmp(de->d_name, "app-", 4))
			continue;
		snprintf(path, sizeof(path), "%s/%s/cgroup.freeze", cg->root, de->d_name);
		write_str(path, "0");
		snprintf(path, sizeof(path), "%s/%s", cg->root, de->d_name);
		if (rmdir(path) && cg->log)
			fprintf(cg->log, "pekskal: %s: %s står kvar (%s), tinad\n", why, path, strerror(errno));
	}
	closedir(d);
}

int pk_cg_init(struct pk_cgroup *cg, const char *root, FILE *log)
{
	memset(cg, 0, sizeof(*cg));
	cg->log = log;
	if (root && !*root) {
		if (log)
			fprintf(log, "pekskal: inga cgroups (--cgroup \"\"): apparna fryses inte när skärmen släcks\n");
		return -1;
	}
	if (root)
		snprintf(cg->root, sizeof(cg->root), "%s", root);
	else if (pk_cg_own("/proc/self/cgroup", PK_CG_MOUNT, cg->root, sizeof(cg->root))) {
		if (log)
			fprintf(log, "pekskal: ingen cgroup v2 för skalet: apparna fryses inte när skärmen släcks\n");
		return -1;
	}
	if (access(cg->root, W_OK)) {
		if (log)
			fprintf(log, "pekskal: %s går inte att skriva i (%s): apparna fryses inte när skärmen släcks\n",
				cg->root, strerror(errno));
		return -1;
	}
	cg->ok = true;
	/* Med controllers på i root kan apparna inte läggas i barnen så länge skalet självt står i
	 * root (no internal processes): de startas då ändå, men fryses inte. */
	char path[PK_CG_PATH_MAX + 32], ctl[256] = "";
	snprintf(path, sizeof(path), "%s/cgroup.subtree_control", cg->root);
	FILE *f = fopen(path, "re");
	if (f && fgets(ctl, sizeof(ctl), f) && ctl[0] != '\n' && log)
		fprintf(log, "pekskal: %s har controllers på (%s): apparna går kanske inte att flytta dit\n", path,
			strtok(ctl, "\n"));
	if (f)
		fclose(f);
	sweep(cg, "cgroup från förra skalet");
	if (log)
		fprintf(log, "pekskal: apparnas cgroups under %s\n", cg->root);
	return 0;
}

void pk_cg_finish(struct pk_cgroup *cg)
{
	if (cg->ok)
		sweep(cg, "avslut");
	cg->ok = false;
}

int pk_cg_app_dir(struct pk_cgroup *cg, int i, char *out, size_t size)
{
	if (!cg->ok || app_path(cg, i, NULL, out, size))
		return -1;
	if (mkdir(out, 0755) && errno != EEXIST) {
		if (cg->log)
			fprintf(cg->log, "pekskal: %s: %s, appen fryses inte\n", out, strerror(errno));
		return -1;
	}
	return 0;
}

int pk_cg_freeze(struct pk_cgroup *cg, int i, bool frozen)
{
	char path[PK_CG_PATH_MAX + 64];
	if (!cg->ok || app_path(cg, i, "cgroup.freeze", path, sizeof(path)))
		return -1;
	if (write_str(path, frozen ? "1" : "0")) {
		if (cg->log)
			fprintf(cg->log, "pekskal: %s: %s\n", path, strerror(errno));
		return -1;
	}
	return 0;
}

void pk_cg_remove(struct pk_cgroup *cg, int i)
{
	char path[PK_CG_PATH_MAX + 64];
	if (cg->ok && !app_path(cg, i, NULL, path, sizeof(path)))
		rmdir(path);
}

int pk_cg_enter(const char *dir)
{
	char path[PK_CG_PATH_MAX + 64];
	size_t n = strlen(dir);
	if (n + sizeof("/cgroup.procs") > sizeof(path))
		return -1;
	memcpy(path, dir, n);
	memcpy(path + n, "/cgroup.procs", sizeof("/cgroup.procs"));
	return write_str(path, "0");
}
