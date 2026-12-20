/*
 * Starta appen som Wayland-klient: fork + /bin/sh -c KOMMANDO, med ena änden av en socketpair
 * som WAYLAND_SOCKET. Skalet kör som root på plattan; barnet släpper då till en vanlig användare
 * och startas aldrig som root. Barnet ärver inga andra fd:er, har en tom signalmask och en egen
 * session (processgrupp = pid).
 */
#ifndef PK_WL_LAUNCH_H
#define PK_WL_LAUNCH_H

#include <stdbool.h>
#include <sys/types.h>

#define PK_APP_DEFAULT_USER "phablet"

struct pk_launch_user {
	bool drop; /* skalet är root: byt till uid/gid nedan */
	uid_t uid;
	gid_t gid;
	char name[64], home[256];
};

/*
 * Slå upp användaren (i skalet, före fork). Är skalet inte root sker inget byte och appen kör
 * som skalets användare. -1 om skalet är root och användaren inte finns eller är root.
 */
int pk_launch_user(struct pk_launch_user *u, const char *name);
/* I ett barn: släpp till u (grupper, gid, uid, HOME/USER/LOGNAME) om u->drop. NULL = gick (eller
 * inget att släppa), annars steget som gick fel (errno satt); då ska barnet avbryta. */
const char *pk_launch_drop(const struct pk_launch_user *u);
/* Starta cmd med fd (ena änden av en socketpair) som WAYLAND_SOCKET, i cgroup-katalogen cgroup
 * (NULL = skalets). token: XDG_ACTIVATION_TOKEN och DESKTOP_STARTUP_ID i appens miljö
 * (pk_wl_launch_token), så att den får visa sitt första fönster; NULL = inga. pid, eller -1 vid fel. */
pid_t pk_launch(const char *cmd, const struct pk_launch_user *u, int fd, const char *cgroup, const char *token);

#endif
