/*
 * Jellyfin: adresser för listor och ström, och tolkning av svaren (JSON via jsmn). Nätet sköter
 * http.c; här finns bara text in och listor ut, så att det går att testa med inspelade svar.
 */
#ifndef MU_JF_H
#define MU_JF_H

#include <stddef.h>

#include "conf.h"
#include "list.h"

#define MU_JF_MAX_BITRATE 192000

/* malloc:ade strängar, NULL om minnet tar slut. Konfigen måste vara komplett. */
char *mu_jf_albums_url(const struct mu_conf *c);
char *mu_jf_tracks_url(const struct mu_conf *c, const char *album_id);
char *mu_jf_stream_url(const struct mu_conf *c, const char *track_id);
/* Huvudet som listanropen skickar (innehåller nyckeln). */
char *mu_jf_auth_header(const struct mu_conf *c);

/* Lägg till albumen i svaret i out: title = Name, sub = AlbumArtist, id = Id. -1 vid trasig JSON. */
int mu_jf_parse_albums(const char *json, size_t len, struct mu_list *out);
/* Spåren: title = "N. Name" (N = IndexNumber om det finns), sub = Artists, id = Id. */
int mu_jf_parse_tracks(const char *json, size_t len, struct mu_list *out);

#endif
