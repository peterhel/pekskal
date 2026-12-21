/*
 * Repaint-fönster: när något är skadat målas det inte direkt, utan R ms före nästa vblank, så att
 * det som hinner komma (klientens commit efter ett tryck) följer med i samma flip. Vblank-tid och
 * period skattas ur flippens tidsstämplar. Ingen klocka här inne: tiderna kommer utifrån, så att
 * tester kan köra med en falsk klocka. main håller timern (timerfd).
 *
 * Anpassat fönster (PK_REPAINT_AUTO): R följer de senaste målningarnas tid, p90 + 1 ms inom
 * 4–12 ms, så att en målning på 7,6 ms (en app i helskärm som vrids) hinner före sin vblank och
 * en snabb målning inte väntar i onödan. Till första målningen gäller PK_REPAINT_DEFAULT_MS.
 * Varje målning räknas med den längsta commit (dmabuf-kopian) sedan förra målningen: en commit
 * strax före fönstret körs i loopen före målningen och skjuter den lika mycket.
 */
#ifndef PK_REPAINT_H
#define PK_REPAINT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define PK_REPAINT_DEFAULT_MS 6
#define PK_REPAINT_PERIOD_US 16667 /* 60 Hz tills flipparna säger annat */
#define PK_REPAINT_STATS 100       /* bildrutor per rad i statistiken */
#define PK_REPAINT_AUTO (-1)       /* window_ms: följ målningstiden */
#define PK_REPAINT_MIN_US 4000
#define PK_REPAINT_MAX_US 12000
#define PK_REPAINT_MARGIN_US 1000  /* över p90 */
#define PK_REPAINT_HIST 32         /* målningar som p90 räknas över */

struct pk_repaint {
	int64_t window_us;   /* R; 0 = måla direkt som förr */
	bool adaptive;       /* R följer målningstiden */
	uint32_t hist[PK_REPAINT_HIST]; /* senaste målningstiderna, us (ring) */
	int nhist, hist_at;
	int64_t period_us;
	uint64_t last_vblank; /* 0 = ingen flip än */
	uint64_t target;      /* vblank den senaste målningen siktade på */
	FILE *out;            /* statistikrad, NULL = tyst */
	int frames, missed;
	uint64_t first_flip;          /* den första räknade bildrutans flip */
	uint64_t paint_sum, paint_max; /* målningstid, mikrosekunder */
	int paints;
	uint64_t commit_cost;  /* längsta commit sedan förra målningen, us */
	uint64_t due;          /* när fönstret öppnar (pk_repaint_delay väntade), 0 = ingen väntan */
	uint64_t commit_t;     /* senaste commit som inte målats än, 0 = ingen */
	int npend;             /* commits sedan förra målningen */
	uint64_t shown_t;      /* commit i målningen som väntar på flip, 0 = ingen */
	/* Statistik över appens commits (skrivs med repaint-raden om det kommit några). */
	int commits, overwritten, during_flip;
	int phase[4];          /* commits 0–4, 4–8, 8–12, 12– ms före nästa vblank */
	int lats;
	uint64_t lat_sum, lat_max;   /* commit → flip */
	int lates;
	uint64_t late_sum, late_max; /* målningen startade efter fönstret */
};

/* window_ms: fast fönster, 0 = måla direkt, PK_REPAINT_AUTO = följ målningstiden. */
void pk_repaint_init(struct pk_repaint *r, int window_ms, FILE *out);
/*
 * Det finns skada och ingen flip på väg. 0 = måla nu, annars mikrosekunder att vänta.
 * Ligger nu redan inom fönstret (närmare vblank än R) målas det direkt, som utan fönster:
 * det hinner ofta till samma vblank och blir aldrig senare än förr.
 */
int64_t pk_repaint_delay(struct pk_repaint *r, uint64_t now_us);
/* Målningen sker nu: kom ihåg vilken vblank den siktar på. */
void pk_repaint_painted(struct pk_repaint *r, uint64_t now_us);
/* Målningen tog us mikrosekunder (statistiken, och fönstret om det är anpassat, med den längsta
 * commit sedan förra målningen inräknad). */
void pk_repaint_paint_time(struct pk_repaint *r, uint64_t us);
/* En flip landade vid t_us: uppdatera vblank och period, räkna missar och skriv statistik
 * (missar, bilder/s över de PK_REPAINT_STATS bildrutorna, pauser inräknade, och målningstiden). */
void pk_repaint_flip(struct pk_repaint *r, uint64_t t_us);
/* Den visade appen committade en ny bild som var klar vid t_us och kostade loopen cost_us
 * (kopian). Räknas in i fönstret och i statistiken: var i perioden commits kommer, hur många
 * som skrivs över innan de målats, och tiden från commit till flippen som visar den. */
void pk_repaint_commit(struct pk_repaint *r, uint64_t t_us, uint64_t cost_us);

#endif
