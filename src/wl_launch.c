#include "wl_launch.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cgroup.h"
#include "prio.h"

int pk_launch_user(struct pk_launch_user *u, const char *name)
{
	memset(u, 0, sizeof(*u));
	if (geteuid() != 0) {
		/* Inget att släppa: appen kör som vi. */
		u->uid = getuid();
		u->gid = getgid();
		return 0;
	}
	struct passwd *pw = getpwnam(name);
	if (!pw || pw->pw_uid == 0 || pw->pw_gid == 0) {
		fprintf(stderr, "pekskal: appanvändaren %s finns inte eller är root; startar ingen app\n", name);
		return -1;
	}
	u->drop = true;
	u->uid = pw->pw_uid;
	u->gid = pw->pw_gid;
	snprintf(u->name, sizeof(u->name), "%s", pw->pw_name);
	snprintf(u->home, sizeof(u->home), "%s", pw->pw_dir);
	return 0;
}

const char *pk_launch_drop(const struct pk_launch_user *u)
{
	if (!u || !u->drop)
		return NULL;
	if (initgroups(u->name, u->gid))
		return "initgroups";
	if (setgid(u->gid))
		return "setgid";
	if (setuid(u->uid))
		return "setuid";
	if (setuid(0) == 0 || getuid() != u->uid || geteuid() != u->uid || getegid() != u->gid) {
		errno = EPERM;
		return "rättigheterna släpptes inte";
	}
	setenv("HOME", u->home, 1);
	setenv("USER", u->name, 1);
	setenv("LOGNAME", u->name, 1);
	return NULL;
}

/*
 * I barnet: skriv orsaken och avbryt. Appen startas aldrig halvfärdig. Rakt på fd 2: skalets
 * stderr är en loggbuffert i minnet, och barnets kopia av den skrivs aldrig.
 */
static void die(const char *what)
{
	dprintf(STDERR_FILENO, "pekskal: appen startas inte: %s: %s\n", what, strerror(errno));
	_exit(127);
}

/* XDG_RUNTIME_DIR: /run/user/<uid> om den är användarens, annars en egen 0700-katalog. */
static void runtime_dir(uid_t uid)
{
	char path[64];
	struct stat st;
	snprintf(path, sizeof(path), "/run/user/%u", (unsigned)uid);
	if (stat(path, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == uid) {
		setenv("XDG_RUNTIME_DIR", path, 1);
		return;
	}
	snprintf(path, sizeof(path), "/tmp/pekskal-runtime-%u", (unsigned)uid);
	if (mkdir(path, 0700) && errno != EEXIST)
		die(path);
	if (lstat(path, &st) || !S_ISDIR(st.st_mode) || st.st_uid != uid || (st.st_mode & 077)) {
		errno = EPERM;
		die(path);
	}
	setenv("XDG_RUNTIME_DIR", path, 1);
}

static void child(const char *cmd, const struct pk_launch_user *u, int fd, const char *cgroup, const char *token)
{
	/* Först in i appens cgroup (som root), så att allt appen startar hamnar där. Går det inte
	 * startas appen ändå: den fryses bara inte. */
	if (cgroup && pk_cg_enter(cgroup))
		dprintf(STDERR_FILENO, "pekskal: %s: %s, appen fryses inte\n", cgroup, strerror(errno));
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	static const int sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGCHLD, SIGPIPE };
	for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
		signal(sigs[i], SIG_DFL);
	/* Egen session och processgrupp: × når hela appen med kill(-pid, …), även det sh startar. */
	setsid();
	pk_prio_reset(); /* skalets nice -10 och ioprio ärvs inte av appen */

	/* Socketen blir fd 3 (dup2 tar bort CLOEXEC); allt annat över 2 stängs, även det som
	 * skulle ha glömt CLOEXEC. */
	if (fd == 3) {
		if (fcntl(3, F_SETFD, 0))
			die("fcntl");
	} else if (dup2(fd, 3) < 0) {
		die("dup2");
	}
	if (close_range(4, ~0U, 0)) {
		for (int i = 4; i < 1024; i++)
			close(i);
	}

	const char *why = pk_launch_drop(u);
	if (why)
		die(why);
	if (geteuid() == 0 || getuid() == 0) {
		errno = EPERM;
		die("vägrar starta appen som root");
	}
	runtime_dir(geteuid());
	setenv("WAYLAND_SOCKET", "3", 1);
	unsetenv("WAYLAND_DISPLAY");
	/* GTK 4 läser XDG_ACTIVATION_TOKEN, GTK 3 DESKTOP_STARTUP_ID; båda tar bort den efteråt. */
	if (token) {
		setenv("XDG_ACTIVATION_TOKEN", token, 1);
		setenv("DESKTOP_STARTUP_ID", token, 1);
	} else {
		unsetenv("XDG_ACTIVATION_TOKEN");
		unsetenv("DESKTOP_STARTUP_ID");
	}
	const char *home = getenv("HOME");
	if (!home || chdir(home))
		if (chdir("/")) {
			/* ingen katalog alls: kör där vi är */
		}
	execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
	die("/bin/sh");
}

pid_t pk_launch(const char *cmd, const struct pk_launch_user *u, int fd, const char *cgroup, const char *token)
{
	fflush(NULL); /* inget buffrat ska skrivas två gånger */
	pid_t pid = fork();
	if (pid < 0) {
		fprintf(stderr, "pekskal: fork: %s\n", strerror(errno));
		return -1;
	}
	if (pid == 0)
		child(cmd, u, fd, cgroup, token);
	return pid;
}
