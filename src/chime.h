/*
 * Notisljudet: en kort, diskret signal (två toner, PK_CHIME_MS) när en notis visas överst
 * (wake.h). Syntetiseras här, ingen fil.
 * - Spelas via ALSA default (dmix) av aplay i ett barn: fork, rättigheterna släpps till
 *   appanvändaren (samma som apparna och pktelefon, så att dmix delas), samplen på stdin från en
 *   memfd. Skalets loop blockeras aldrig; barnet skördas via SIGCHLD (pk_chime_child). Det går
 *   genom Master som allt annat ljud, med en egen lägre nivå (PK_CHIME_LEVEL). Barnet har ett
 *   alarm på PK_CHIME_MAX_S: hänger aplay (ljudprocessorn har hängt sig) dör det av sig självt.
 * - Spärrar (pk_chime_play): av i strömmenyn ('Notisljud: på/av'); högst en gång per
 *   PK_CHIME_GAP_MS; inte medan förra signalen spelar; inte under ett samtal: baresip har
 *   ljudkortets inspelning öppen, så någon pcm för inspelning på kortet som inte är 'closed'
 *   (status i /proc/asound/cardN/pcmXc/subY) räknas som samtal.
 * - Skärmen av: signalen spelas ändå (notisen väntar, skärmen tänds inte); '|tyst' och en app som
 *   syns ger ingen notis och alltså inget ljud.
 * - Inställningen sparas i path ('on' eller 'off'), som rotationslåset; saknas filen är det på.
 * Ingen klocka här inne: tiderna kommer utifrån.
 */
#ifndef PK_CHIME_H
#define PK_CHIME_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define PK_CHIME_PATH "/var/lib/pekskal/notisljud" /* inställningen, överlever omstart */
#define PK_CHIME_APLAY "/usr/bin/aplay"            /* finns den inte där: namnet i PATH */
#define PK_CHIME_RATE 48000
#define PK_CHIME_MS 300
#define PK_CHIME_SAMPLES (PK_CHIME_RATE * PK_CHIME_MS / 1000)
#define PK_CHIME_LEVEL 0.25 /* av full skala, under Master: ungefär −12 dB */
#define PK_CHIME_HZ1 880.0  /* första tonen, A5 */
#define PK_CHIME_HZ2 1320.0 /* andra, en kvint upp */
#define PK_CHIME_GAP_MS 2000
#define PK_CHIME_MAX_S 3 /* aplay dödas av sitt alarm om den inte är klar */
#define PK_CHIME_PATH_MAX 128

enum pk_chime_result {
	PK_CHIME_PLAYED,
	PK_CHIME_OFF,     /* avstängt i menyn */
	PK_CHIME_SOON,    /* mindre än PK_CHIME_GAP_MS sedan förra */
	PK_CHIME_PLAYING, /* förra spelar fortfarande */
	PK_CHIME_CALL,    /* ett samtal pågår */
	PK_CHIME_FAILED,  /* barnet gick inte att starta */
};

/* Starta uppspelningen med fd som stdin (råa S16_LE, mono, PK_CHIME_RATE): pid, -1 vid fel. */
typedef pid_t (*pk_chime_spawn_fn)(void *data, int fd);

struct pk_chime {
	bool on;
	char path[PK_CHIME_PATH_MAX];    /* "" = sparas inte */
	char capture[PK_CHIME_PATH_MAX]; /* glob för kortets inspelnings-status, "" = inget kort */
	uint64_t last;                   /* senast spelad, 0 = aldrig */
	pid_t child;                     /* aplay som spelar, 0 = ingen */
	pk_chime_spawn_fn spawn;
	void *spawn_data;
	FILE *log;
};

/* Läs inställningen ur path (NULL = sparas inte, på). spawn = pk_chime_spawn_default med
 * spawn_data NULL (kör som skalet); main sätter appanvändaren. */
void pk_chime_init(struct pk_chime *c, const char *path, FILE *log);
/* På eller av, sparat. -1 om det inte gick att spara (det gäller ändå). */
int pk_chime_set(struct pk_chime *c, bool on);
/* Kortets katalog i /proc/asound (t.ex. /proc/asound/card0), NULL = inget kort (ingen samtalskoll). */
void pk_chime_set_card(struct pk_chime *c, const char *dir);
/* Spela signalen om inget spärrar. Loggar varför inte. */
enum pk_chime_result pk_chime_play(struct pk_chime *c, uint64_t now_us);
/* Ett barn har avslutats (SIGCHLD). true om det var signalens. */
bool pk_chime_child(struct pk_chime *c, pid_t pid, int status);

/* Signalen i out (plats för max sampel): antalet, högst PK_CHIME_SAMPLES. */
size_t pk_chime_gen(int16_t *out, size_t max);
/* Någon inspelnings-pcm som matchar glob är öppen (status inte 'closed'). */
bool pk_chime_in_call(const char *glob);
/* Signalen i en memfd, läst från början: fd, -1 vid fel. */
int pk_chime_memfd(void);
/* fork + exec aplay med fd som stdin; data: struct pk_launch_user * (wl_launch.h) att släppa till,
 * NULL = kör som skalet. */
pid_t pk_chime_spawn_default(void *data, int fd);

#endif
