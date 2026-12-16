/*
 * Kopplingen mellan gränssnittet (hem, tangentbord) och Wayland-klienten:
 * - app-ytan ligger i pk_ui_app_area, mellan textraden och tangentbordet, så tangentbordet syns
 *   alltid under appen;
 * - appen visas när klienten mappar och när app-rutan trycks (om en klient är mappad); medan den
 *   visas är textraden en Hem-zon som döljer den;
 * - tangenttryck går till klienten när appen visas, annars till hemmets textrad;
 * - tryck som går till klienten loggas: input → klientens nästa commit → flip.
 */
#ifndef PK_WL_APP_H
#define PK_WL_APP_H

#include <stdbool.h>

#include "timelog.h"
#include "ui_shell.h"
#include "wl_server.h"

struct pk_app {
	struct pk_ui *ui;
	struct pk_wl *wl;
	struct pk_timelog *log; /* NULL = ingen loggning */
	bool shown;
	bool key_sent; /* tangenten i det pågående trycket gick till klienten */
};

/* Allokera app-ytan, skicka configure och sätt callbacks i ui och wl. -1 vid fel. */
int pk_app_init(struct pk_app *a, struct pk_ui *ui, struct pk_wl *wl, struct pk_timelog *log);
/* Visa eller dölj appen (med Hem-zonen i textraden). */
void pk_app_show(struct pk_app *a, bool show);
/* En pekhändelse från skärmen: klienten först, annars gränssnittet. */
void pk_app_touch(struct pk_app *a, const struct pk_touch_event *ev);

#endif
