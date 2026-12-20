/*
 * Repaint-fönster: när något är skadat målas det inte direkt, utan R ms före nästa vblank, så att
 * det som hinner komma (klientens commit efter ett tryck) följer med i samma flip. Vblank-tid och
 * period skattas ur flippens tidsstämplar. Ingen klocka här inne: tiderna kommer utifrån, så att
 * tester kan köra med en falsk klocka. main håller timern (timerfd).
 */
#ifndef PK_REPAINT_H
#define PK_REPAINT_H

#include <stdint.h>
#include <stdio.h>

#define PK_REPAINT_DEFAULT_MS 6
#define PK_REPAINT_PERIOD_US 16667 /* 60 Hz tills flipparna säger annat */
#define PK_REPAINT_STATS 100       /* bildrutor per rad i statistiken */

struct pk_repaint {
	int64_t window_us;   /* R; 0 = måla direkt som förr */
	int64_t period_us;
	uint64_t last_vblank; /* 0 = ingen flip än */
	uint64_t target;      /* vblank den senaste målningen siktade på */
	FILE *out;            /* statistikrad, NULL = tyst */
	int frames, missed;
	uint64_t first_flip;          /* den första räknade bildrutans flip */
	uint64_t paint_sum, paint_max; /* målningstid, mikrosekunder */
	int paints;
};

void pk_repaint_init(struct pk_repaint *r, int window_ms, FILE *out);
/*
 * Det finns skada och ingen flip på väg. 0 = måla nu, annars mikrosekunder att vänta.
 * Ligger nu redan inom fönstret (närmare vblank än R) målas det direkt, som utan fönster:
 * det hinner ofta till samma vblank och blir aldrig senare än förr.
 */
int64_t pk_repaint_delay(struct pk_repaint *r, uint64_t now_us);
/* Målningen sker nu: kom ihåg vilken vblank den siktar på. */
void pk_repaint_painted(struct pk_repaint *r, uint64_t now_us);
/* Målningen tog us mikrosekunder (för statistiken). */
void pk_repaint_paint_time(struct pk_repaint *r, uint64_t us);
/* En flip landade vid t_us: uppdatera vblank och period, räkna missar och skriv statistik
 * (missar, bilder/s över de PK_REPAINT_STATS bildrutorna, pauser inräknade, och målningstiden). */
void pk_repaint_flip(struct pk_repaint *r, uint64_t t_us);

#endif
