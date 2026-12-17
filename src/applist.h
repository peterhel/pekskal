/*
 * Applistan: en app per rad, 'Namn|kommando' med valfria fält efter, i valfri ordning: '|#rrggbb'
 * (rutans färg), '|landscape' (appen visas alltid liggande, se wl_app.h), '|stående' (alltid
 * stående; utan någon av dem följer appen plattan), '|ljud' (appen vill
 * ha ljudkortet: pkspelare släpps när den startas, se wl_app.h), '|mus' (pek blir mus, se
 * pk_wl_set_mouse), '|bakgrund' (appen fryses inte när skärmen släcks), '|vaken' (medan appen kör blir det
 * ingen suspend, se sleep.h; t.ex. en telefon som ska ta emot samtal), '|icon=VÄRDE' (en PNG-sökväg eller ett ikonnamn, se icon.h), '|kat=TEXT'
 * pk_wl_set_mouse), '|bakgrund' (appen fryses inte när skärmen släcks), '|väck' (appen får visa sig själv
 * med xdg_activation utan giltig token, t.ex. telefonen vid ett samtal, se wake.h), '|icon=VÄRDE' (en PNG-sökväg eller ett ikonnamn, se icon.h), '|kat=TEXT'
 * (kategorin på hemmet, fri text, t.ex. spel eller verktyg; saknas den hamnar appen i Övrigt) och
 * '|push=APPID' (appens id hos pkpush, apps/pkpush: ett push-meddelande väcker eller startar appen,
 * se wake.h; A-Z a-z 0-9 . _ -).
 * Tomma rader och rader som börjar med '#' hoppas över tyst; felaktiga rader hoppas över med en
 * rad på stderr. Läses från /etc/pekskal/apps.conf och sedan appanvändarens
 * ~/.config/pekskal/apps.conf (en app med samma namn ersätts på sin plats, nya läggs sist), eller
 * bara från --apps FIL. Ingen lista alls: en ruta 'Terminal|foot'.
 */
#ifndef PK_APPLIST_H
#define PK_APPLIST_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define PK_APPLIST_MAX 32
#define PK_APP_NAME_MAX 48
#define PK_APP_CMD_MAX 256
#define PK_APP_ICON_MAX 256
#define PK_APP_CAT_MAX 32
#define PK_APP_PUSH_MAX 64
#define PK_APPLIST_FILE_MAX 65536
#define PK_APPLIST_SYSTEM "/etc/pekskal/apps.conf"
#define PK_APPLIST_USER ".config/pekskal/apps.conf" /* under appanvändarens hem */

struct pk_app_def {
	char name[PK_APP_NAME_MAX];
	char cmd[PK_APP_CMD_MAX];
	bool has_color;
	uint32_t color; /* 0xrrggbb */
	bool landscape;
	bool portrait; /* '|stående' */
	bool audio; /* '|ljud' */
	bool mouse; /* '|mus' */
	bool background; /* '|bakgrund' */
	bool awake; /* '|vaken' */
	bool wake; /* '|väck' */
	char icon[PK_APP_ICON_MAX]; /* "" = ingen ikon */
	char cat[PK_APP_CAT_MAX];   /* '|kat=…' som det står; "" = ingen (Övrigt) */
	char push[PK_APP_PUSH_MAX]; /* '|push=APPID', "" = ingen */
};

struct pk_applist {
	struct pk_app_def a[PK_APPLIST_MAX];
	int n;
};

/* Lägg till raderna i text; src (filnamn) står i felraderna på err. Antal godtagna rader. */
int pk_applist_parse(struct pk_applist *l, const char *text, const char *src, FILE *err);
/* Samma från en fil. -1 med errno om den inte gick att läsa; orsaken skrivs på err utom när
 * filen saknas (ENOENT). En fil större än PK_APPLIST_FILE_MAX läses inte alls (EFBIG). */
int pk_applist_load(struct pk_applist *l, const char *path, FILE *err);
/* En app: 'Namn|cmd'. Namnet blir kommandots första ord utan katalog (--app foot → 'foot').
 * -1 (tom lista, en rad på err) om cmd inte ryms i PK_APP_CMD_MAX. */
int pk_applist_single(struct pk_applist *l, const char *cmd, FILE *err);
/* Standardlistan: 'Terminal|foot'. */
void pk_applist_default(struct pk_applist *l);

#endif
