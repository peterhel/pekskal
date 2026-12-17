/*
 * Senast använda: appnamnen i den ordning de senast visades, senaste först. Sparas som ett namn
 * per rad i PK_RECENT_PATH (skrivs till FIL.ny, fsync, rename), så att listan överlever en
 * omstart av skalet. Hur ofta den sparas bestämmer den som använder listan (wl_app: högst var
 * PK_RECENT_SAVE_MS och vid avslut). Ett namn som inte längre finns i applistan står kvar här men
 * visas inte; kommer appen tillbaka har den kvar sin plats.
 */
#ifndef PK_RECENT_H
#define PK_RECENT_H

#include <stdbool.h>
#include <stdio.h>

#include "applist.h"

#define PK_RECENT_MAX 16
#define PK_RECENT_PATH "/var/lib/pekskal/senast"
#define PK_RECENT_SAVE_MS 30000

struct pk_recent {
	char name[PK_RECENT_MAX][PK_APP_NAME_MAX];
	int n;
	bool dirty; /* ändrad sedan den lästes eller sparades */
};

/* name först; finns den redan flyttas den dit. Den äldsta faller bort när listan är full. */
void pk_recent_touch(struct pk_recent *r, const char *name);
/* Platsen i listan (0 = senast), -1 om namnet inte finns. */
int pk_recent_rank(const struct pk_recent *r, const char *name);
/* Ersätt listan med filens. 0 om den lästes, -1 om inte (en rad på err, utom när filen saknas). */
int pk_recent_load(struct pk_recent *r, const char *path, FILE *err);
/* Skriv atomärt; katalogen skapas om den saknas. dirty nollas. -1 och en rad på err vid fel. */
int pk_recent_save(struct pk_recent *r, const char *path, FILE *err);

#endif
