/*
 * Loggbuffert: rader samlas i minnet och skrivs högst var 5:e s, bara när loopen är ledig. En
 * write() mot en upptagen eMMC kan stå i hundratals ms; den får aldrig hamna mellan tryck och flip.
 * Full buffert: de äldsta raderna slängs och räknas, och nästa skrivning börjar med antalet.
 */
#ifndef PK_LOGBUF_H
#define PK_LOGBUF_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define PK_LOGBUF_SIZE 16384
#define PK_LOGBUF_PERIOD_US 5000000
#define PK_LOGBUF_QUIET_US 200000 /* så länge efter senaste input skrivs inget */

typedef ssize_t (*pk_log_write)(int fd, const void *buf, size_t n);

struct pk_logbuf {
	int fd;
	pk_log_write write; /* write(2); testerna räknar anrop */
	char buf[PK_LOGBUF_SIZE];
	size_t len;
	unsigned dropped; /* slängda rader sedan senaste skrivningen */
	uint64_t last;    /* senaste skrivningen */
};

/* fn NULL = write(2). */
void pk_logbuf_init(struct pk_logbuf *b, int fd, pk_log_write fn);
/* En obuffrad FILE som lägger allt den får i bufferten; skriver aldrig själv. NULL vid fel. */
FILE *pk_logbuf_file(struct pk_logbuf *b);
void pk_logbuf_add(struct pk_logbuf *b, const char *s, size_t n);
/*
 * Mikrosekunder tills bufferten får skrivas, 0 = nu, -1 = inget att skriva. Tidigast 5 s efter
 * förra skrivningen och 200 ms efter senaste input (last_input_us, 0 = ingen än).
 */
int64_t pk_logbuf_wait(const struct pk_logbuf *b, uint64_t now_us, uint64_t last_input_us);
/* Skriv allt nu (loopen är ledig, eller vid avslut). */
void pk_logbuf_flush(struct pk_logbuf *b, uint64_t now_us);
/*
 * Vid krasch (SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL) skrivs a och b (b får vara NULL) med
 * write(2), sedan dör processen av samma signal. Kraschmeddelandet ska inte ligga kvar i minnet.
 */
void pk_logbuf_on_crash(struct pk_logbuf *a, struct pk_logbuf *b);

#endif
