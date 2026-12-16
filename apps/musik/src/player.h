/*
 * Uppspelning via libmpv: bara ljud (vid=no), ingen OSD, ingen konfig från användaren
 * (config=no), ljud ut via ALSA "default". mpv skapas först vid första uppspelningen, så att
 * appen är liten tills något spelas.
 */
#ifndef MU_PLAYER_H
#define MU_PLAYER_H

#include <stdbool.h>

#include "app.h"

struct mu_player;

/* ao = mpv:s ljudutgång ("alsa"; "null" för mätning utan ljudkort). */
struct mu_player *mu_player_new(const char *ao);
void mu_player_free(struct mu_player *p);
/* Läs i poll; -1 innan mpv startats. */
int mu_player_fd(const struct mu_player *p);

/* -1 om libmpv inte går att ladda eller starta, eller spellistan inte tas emot. */
int mu_player_play(struct mu_player *p, char *const *urls, int n, int start);
void mu_player_toggle(struct mu_player *p);
void mu_player_prev(struct mu_player *p);
void mu_player_next(struct mu_player *p);
void mu_player_seek(struct mu_player *p, double frac);

/* Töm mpv:s händelser (efter att fd blivit läsbar). true om now ändrats; strängarna i now
 * gäller till nästa anrop. */
bool mu_player_events(struct mu_player *p, struct mu_now *now);
/* Spelad tid i s, 0 om inget spelas. */
double mu_player_time(struct mu_player *p);

#endif
