/*
 * ~/.config/pekskal/musik.conf: rader "nyckel = värde"; rader som börjar med # är kommentarer
 * (# längre in hör till värdet).
 *   jellyfin_url, jellyfin_user_id, jellyfin_token   (API-nyckel)
 *   music_dir                                       (standard ~/Musik, ~ tillåts)
 *   radio = Namn|URL                                (en rad per kanal, i filens ordning)
 *   spelare_start = nej                             (pkmusik startar aldrig pkspelare själv)
 */
#ifndef MU_CONF_H
#define MU_CONF_H

#include <stdbool.h>

#include "list.h"

struct mu_conf {
	char *jellyfin_url; /* utan avslutande / */
	char *jellyfin_user_id;
	char *jellyfin_token;
	char *music_dir;
	struct mu_list radio; /* title = namn, id = URL */
	bool no_spawn; /* spelare_start = nej */
	bool readable_by_others; /* filen har läsrätt för grupp/andra (mu_conf_load varnar) */
};

/* Tolka text. home ersätter ~ i music_dir. Okända nycklar och trasiga rader hoppas över. */
int mu_conf_parse(struct mu_conf *c, const char *text, const char *home);
/* Läs filen. Saknas den blir det bara standardvärden (0). -1 om minnet tar slut.
 * Kan grupp eller andra läsa den skrivs en varning på stderr (den kan innehålla nycklar). */
int mu_conf_load(struct mu_conf *c, const char *path, const char *home);
void mu_conf_free(struct mu_conf *c);
bool mu_conf_jellyfin_ok(const struct mu_conf *c);

#endif
