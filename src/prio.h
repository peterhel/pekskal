/*
 * CPU- och I/O-prioritet. Skalet går före tar/gzip och eMMC-köer; apparna det startar går som
 * vanliga processer.
 */
#ifndef PK_PRIO_H
#define PK_PRIO_H

#include <stdio.h>

#define PK_PRIO_DEFAULT_NICE -10

/* nice och ioprio best-effort 0. Varje fel blir en rad i log; skalet går ändå. */
void pk_prio_raise(int nice, FILE *log);
/* I barnet före exec: nice 0 och ioprio som en vanlig process (följer nice). */
void pk_prio_reset(void);
/* Processens ioprio som ioprio_get(2) ger den, -1 vid fel. */
int pk_prio_io(void);

#endif
