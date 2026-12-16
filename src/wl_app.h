/*
 * Kopplingen mellan gränssnittet (hem, tangentbord) och Wayland-klienten:
 * - app-ytan ligger i pk_ui_app_area, mellan textraden och tangentbordet, så tangentbordet syns
 *   alltid under appen;
 * - appen visas när klienten mappar och när app-rutan trycks (om en klient är mappad); medan den
 *   visas är textraden en Hem-zon som döljer den;
 * - tangenttryck går till klienten när appen visas, annars till hemmets textrad;
 * - tryck som går till klienten loggas: input → klientens nästa commit → flip;
 * - finns ingen klient startar app-rutan kommandot (pk_app_set_command) och är markerad tills
 *   appen visar något, högst PK_APP_LAUNCH_MS.
 */
#ifndef PK_WL_APP_H
#define PK_WL_APP_H

#include <stdbool.h>

#include "timelog.h"
#include "ui_shell.h"
#include "wl_launch.h"
#include "wl_server.h"

#define PK_APP_LAUNCH_MS 5000

struct pk_app {
	struct pk_ui *ui;
	struct pk_wl *wl;
	struct pk_timelog *log; /* NULL = ingen loggning */
	bool shown;
	bool key_sent; /* tangenten i det pågående trycket gick till klienten */
	const char *cmd; /* NULL = app-rutan startar inget */
	struct pk_launch_user user;
	pid_t pid;      /* startad app som lever, 0 = ingen */
	bool launching; /* startad men har inte visat något än */
	int launch_ms;  /* så länge app-rutan är markerad (PK_APP_LAUNCH_MS) */
	struct wl_event_source *launch_timer;
};

/* Allokera app-ytan, skicka configure och sätt callbacks i ui och wl. -1 vid fel. */
int pk_app_init(struct pk_app *a, struct pk_ui *ui, struct pk_wl *wl, struct pk_timelog *log);
/* Vad app-rutan startar och som vem (se pk_launch_user). -1 om användaren inte går att använda. */
int pk_app_set_command(struct pk_app *a, const char *cmd, const char *user);
/* Släpp timern (före pk_wl_destroy). En startad app får leva vidare; den tappar sin server. */
void pk_app_finish(struct pk_app *a);
/* Skörda döda barn (SIGCHLD; anropas också före varje poll). */
void pk_app_reap(struct pk_app *a);
/* Visa eller dölj appen (med Hem-zonen i textraden). */
void pk_app_show(struct pk_app *a, bool show);
/* En pekhändelse från skärmen: klienten först, annars gränssnittet. */
void pk_app_touch(struct pk_app *a, const struct pk_touch_event *ev);

#endif
