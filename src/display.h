/*
 * Skärmen: två buffertar (front visas, back ritas i) och page flip.
 * Två backends med samma API: KMS (riktig panel) och headless (minne, för tester).
 */
#ifndef PK_DISPLAY_H
#define PK_DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#include "fb.h"

struct pk_display;

/* Anropas när en flip är klar. t_us = flip-tiden i CLOCK_MONOTONIC, mikrosekunder. */
typedef void (*pk_flip_cb)(void *data, uint64_t t_us);

/*
 * Öppna DRM-enheten, ta master, välj första anslutna connector och dess föredragna mode,
 * skapa två dumb buffers och gör modeset. NULL vid fel (orsaken på stderr).
 */
struct pk_display *pk_display_open_kms(const char *card_path);
/* Två buffertar i minnet, w x h. flip byter direkt och anropar pk_flip_cb innan den returnerar. */
struct pk_display *pk_display_open_headless(int w, int h);

/* Återställer CRTC, släpper master och frigör allt. Väntar ut en flip som är på väg. */
void pk_display_close(struct pk_display *d);

int pk_display_width(const struct pk_display *d);
int pk_display_height(const struct pk_display *d);
/* Panelens storlek i mm enligt connectorn; 0 om den inte vet (headless: alltid 0). */
void pk_display_mm(const struct pk_display *d, int *w_mm, int *h_mm);

void pk_display_set_flip_cb(struct pk_display *d, pk_flip_cb cb, void *data);

/* Bufferten att rita i. Får bara röras när ingen flip är på väg. */
struct pk_fb *pk_display_back(struct pk_display *d);
/* Bufferten som visas (för PPM-dump i tester). */
struct pk_fb *pk_display_front(struct pk_display *d);

/* Be om flip till back vid nästa vblank. -1 vid fel, och när skärmen är av. */
int pk_display_flip(struct pk_display *d);
bool pk_display_flip_pending(const struct pk_display *d);

/*
 * Skärmen av (DPMS off) eller på igen. Bara när ingen flip är på väg (-1 annars, eller vid fel).
 * Det som visades före av visas igen efter på; inga flippar medan den är av.
 */
int pk_display_set_power(struct pk_display *d, bool on);
bool pk_display_on(const struct pk_display *d);

/* fd att polla efter flip-händelser; -1 för headless. */
int pk_display_fd(const struct pk_display *d);
/* Läs DRM-händelser (kör pk_flip_cb). Anropas när fd:n är läsbar. */
int pk_display_dispatch(struct pk_display *d);

#endif
