/*
 * Tidslogg per tryck: input-tid (kärnan), ritning klar, flip klar. Allt CLOCK_MONOTONIC.
 * Ett tryck som landar medan en flip är på väg ritas i nästa bild; loggen följer det.
 */
#ifndef PK_TIMELOG_H
#define PK_TIMELOG_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define PK_TIMELOG_MAX 32

struct pk_timelog {
	FILE *out; /* NULL = av */
	struct {
		uint64_t t_input, t_drawn; /* t_drawn 0 = inte ritat än */
		uint64_t t_commit;         /* klientens commit, 0 = trycket gick inte till klienten */
		bool await;                /* väntar på klientens commit; ritas inte förrän den kommit */
		int x, y;
	} e[PK_TIMELOG_MAX];
	int n;
};

uint64_t pk_now_us(void);

void pk_timelog_init(struct pk_timelog *l, FILE *out);
/* Ett tryck kom in. */
void pk_timelog_input(struct pk_timelog *l, uint64_t t_input_us, int x, int y);
/*
 * Det senast loggade trycket gick till Wayland-klienten: det räknas som ritat först i bilden
 * efter klientens nästa commit. Svarar klienten inte inom en sekund släpps trycket ur loggen.
 */
void pk_timelog_await_commit(struct pk_timelog *l);
/* Klienten committade en ny bild: tryck som väntade på den får commit-tiden. */
void pk_timelog_commit(struct pk_timelog *l, uint64_t t_us);
/* Bilden med alla hittills inkomna tryck är ritad och flippen begärd. */
void pk_timelog_drawn(struct pk_timelog *l, uint64_t t_us);
/* Flippen landade: skriv ut och glöm de ritade trycken. */
void pk_timelog_flip(struct pk_timelog *l, uint64_t t_flip_us);

#endif
