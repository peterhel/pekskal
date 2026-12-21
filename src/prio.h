/*
 * CPU- och I/O-prioritet. Skalet går före tar/gzip och eMMC-köer; apparna det startar går som
 * vanliga processer.
 *
 * uclamp_min: schedutil klockar annars ner skalets korta målningsskurar (på plattan tog samma
 * blit 9–10 ms i stället för 5,5 ms). Med uclamp_min 1024 går skalets tråd på full frekvens när
 * den kör; med skärmen av sänks den till 0 så att vilan inte kostar batteri.
 */
#ifndef PK_PRIO_H
#define PK_PRIO_H

#include <stdio.h>

#define PK_PRIO_DEFAULT_NICE -10
#define PK_PRIO_UCLAMP_MIN 1024 /* 0..1024 */

/* nice, ioprio best-effort 0 och uclamp_min PK_PRIO_UCLAMP_MIN. Varje fel blir en rad i log; skalet går
 * ändå. */
void pk_prio_raise(int nice, FILE *log);
/* I barnet före exec: nice 0, ioprio som en vanlig process (följer nice) och uclamp_min 0. */
void pk_prio_reset(void);
/* uclamp_min för den egna tråden. 0 eller -errno (ENOSYS utan CONFIG_UCLAMP_TASK, EINVAL, EPERM);
 * första felet i processen blir en rad i log, sedan inga fler. */
int pk_prio_uclamp(int min, FILE *log);
/* Den egna trådens uclamp_min, -1 vid fel. */
int pk_prio_uclamp_get(void);
/* Processens ioprio som ioprio_get(2) ger den, -1 vid fel. */
int pk_prio_io(void);

#endif
