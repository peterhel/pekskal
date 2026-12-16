/*
 * Applistans bevakning: inotify på katalogerna där listorna ligger (IN_CLOSE_WRITE, IN_MOVED_TO,
 * IN_MOVED_FROM, IN_DELETE), filtrerat på filens namn, så att en lista som skrivs, byts ut med
 * rename eller tas bort märks men inte annat i katalogen. Omläsningen väntar
 * PK_APPWATCH_DEBOUNCE_MS efter den senaste ändringen: en editor som skriver i flera steg, eller
 * båda listorna efter varandra, ger en omläsning. Ingen klocka här inne: tiderna kommer utifrån.
 * En katalog som inte finns bevakas inte (en rad i loggen).
 */
#ifndef PK_APPWATCH_H
#define PK_APPWATCH_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define PK_APPWATCH_MAX 2
#define PK_APPWATCH_DEBOUNCE_MS 300
#define PK_APPWATCH_NAME_MAX 256

struct pk_appwatch {
	int fd; /* inotify, -1 = ingen */
	int n;
	struct {
		int wd;
		char name[PK_APPWATCH_NAME_MAX];
	} w[PK_APPWATCH_MAX];
	uint64_t due; /* när listan ska läsas om, 0 = ingen ändring väntar */
	FILE *log;
};

/* inotify-fd:n (icke-blockerande); -1 vid fel. */
int pk_appwatch_init(struct pk_appwatch *w, FILE *log /* NULL = ingen loggning */);
/* Bevaka filen path (absolut). -1 om katalogen inte går att bevaka eller listan är full. */
int pk_appwatch_add(struct pk_appwatch *w, const char *path);
/* Läs allt på fd:n. 1 om en bevakad fil ändrats (due flyttas fram), 0 om inte, -1 vid fel. */
int pk_appwatch_read(struct pk_appwatch *w, uint64_t now_us);
/* true en gång när ändringarna lagt sig: läs om listan nu. */
bool pk_appwatch_due(struct pk_appwatch *w, uint64_t now_us);
/* När pk_appwatch_due blir sann, 0 = ingen ändring väntar. */
uint64_t pk_appwatch_deadline(const struct pk_appwatch *w);
void pk_appwatch_finish(struct pk_appwatch *w);

#endif
