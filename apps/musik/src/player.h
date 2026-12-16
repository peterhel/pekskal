/*
 * Uppspelning via libmpv: bara ljud (vid=no), ingen OSD, ingen konfig från användaren
 * (config=no), ljud ut via ALSA "default". mpv skapas först vid första uppspelningen, så att
 * appen är liten tills något spelas.
 */
#ifndef MU_PLAYER_H
#define MU_PLAYER_H

#include <stdbool.h>

/* Det mpv rapporterar. */
struct mu_now {
	int pos; /* index i spellistan, -1 = inget */
	bool idle, paused;
	double dur;
	const char *media_title; /* NULL om okänd; för radio är det låtens namn ur strömmen */
	const char *artist;
	/* Ett spår kunde inte spelas (mpv:s END_FILE med fel): felet som text och spårets index.
	 * Bara i den rapport där det hände, annars NULL. */
	const char *error;
	int error_pos;
	/* Felet var ljudutgången (mpv:s ao-init), inte källan: nästa spår faller likadant. mpv har
	 * stoppats (spellistan tömd) i stället för att gå vidare. */
	bool ao_failed;
};

struct mu_player;

/* ao = mpv:s ljudutgång ("alsa"; "null" för mätning utan ljudkort). */
struct mu_player *mu_player_new(const char *ao);
void mu_player_free(struct mu_player *p);
/* libmpv är laddad och mpv skapad (sedan första uppspelningen, tills mu_player_free). */
bool mu_player_loaded(const struct mu_player *p);
/* Läs i poll; -1 innan mpv startats. */
int mu_player_fd(const struct mu_player *p);

/* Spela urls[start] från at s. -1 om libmpv inte går att ladda eller starta, eller spellistan
 * inte tas emot. */
int mu_player_play(struct mu_player *p, char *const *urls, int n, int start, double at);
void mu_player_toggle(struct mu_player *p);
void mu_player_pause(struct mu_player *p, bool pause);
void mu_player_prev(struct mu_player *p);
void mu_player_next(struct mu_player *p);
void mu_player_seek(struct mu_player *p, double frac);
void mu_player_seek_to(struct mu_player *p, double s);
/* Sluta spela och töm spellistan (mpv blir stilla). */
void mu_player_stop(struct mu_player *p);
/* 0–100; gäller också om mpv startas senare. */
void mu_player_volume(struct mu_player *p, int vol);

/* Töm mpv:s händelser (efter att fd blivit läsbar). true om now ändrats; strängarna i now
 * gäller till nästa anrop. */
bool mu_player_events(struct mu_player *p, struct mu_now *now);
/* Spelad tid i s, 0 om inget spelas. */
double mu_player_time(struct mu_player *p);

#endif
