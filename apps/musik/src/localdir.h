/*
 * Lokala filer: varje mapp i music_dir är ett album, ljudfilerna i den är spåren. Ljudfiler
 * direkt i music_dir blir albumet MU_LOCAL_LOOSE. Dolda filer och mappar hoppas över.
 */
#ifndef MU_LOCALDIR_H
#define MU_LOCALDIR_H

#include <stdbool.h>

#include "list.h"

#define MU_LOCAL_LOOSE "Lösa spår"

/* mp3, flac, ogg, opus, m4a (skiftlägesokänsligt). */
bool mu_local_is_audio(const char *name);
/* Albumen sorterade (lösa spår först), id = mappens sökväg. -1 om mappen inte går att läsa. */
int mu_local_albums(const char *dir, struct mu_list *out);
/* Spåren sorterade på filnamn, title = namnet utan ändelse, id = sökvägen. */
int mu_local_tracks(const char *dir, struct mu_list *out);

#endif
