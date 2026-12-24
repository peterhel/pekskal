/*
 * Applistan: en app per rad, 'Namn|kommando' med valfria fält efter, i valfri ordning: '|#rrggbb'
 * (rutans färg), '|landscape' (appen visas alltid liggande, se wl_app.h), '|stående' (alltid
 * stående; utan någon av dem följer appen plattan), '|ljud' (appen vill
 * ha ljudkortet: pkspelare släpps när den startas, se wl_app.h), '|mus' (pek blir mus: svep
 * flyttar pekaren, tryck klickar; '|mus=drag' svep drar i stället, '|mus=höjd' eller '|mus=N'
 * pekaren N mm ovanför fingret, '|mus=styr' eller '|mus=styr:F' en styrplatta med faktorn F;
 * se pk_wl_set_mouse), '|bakgrund' (appen fryses inte när skärmen släcks), '|vaken' (medan appen kör blir det
 * ingen suspend, se sleep.h; t.ex. en telefon som ska ta emot samtal), '|väck' (appen får visa sig själv
 * med xdg_activation utan giltig token, t.ex. telefonen vid ett samtal, se wake.h), '|utantgb' (en stående app
 * startar med tangentbordet dolt, se wl_app.h), '|autostart' (skalet startar appen dold när det
 * själv startat, och igen om den dör, se wl_app.h; t.ex. telefonen), '|länk' (appen som öppnar länkar: 'open URL' från en app
 * via pkopen, se wake.h; '%u' i kommandot blir länken, annars läggs den sist), '|tyst' (inga
 * notiser överst för appen, 'notify' i ctl.h; rutans räknare gäller ändå), '|skala=N' (N = 2, 3
 * eller 4: appen får en appyta N gånger mindre och skalet skalar upp dess bild N gånger, se
 * pk_wl_set_scale; för spel som ändå ritar få bildpunkter), '|icon=VÄRDE' (en PNG-sökväg eller ett ikonnamn, se icon.h), '|kat=TEXT'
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
#define PK_APP_URL_MAX 480 /* 'open URL' ryms på en rad i ctl.h */
#define PK_APP_RUN_MAX (PK_APP_CMD_MAX + 4 * PK_APP_URL_MAX) /* kommandot med en citerad länk */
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
	uint8_t mouse; /* '|mus': enum pk_mouse (wl_server.h), PK_MOUSE_OFF utan */
	uint8_t mouse_arg; /* '|mus=höjd' (PK_WL_LIFT_MM) eller '|mus=N' (mm), '|mus=styr:F' (F i tiondelar), annars 0 */
	bool background; /* '|bakgrund' */
	bool awake; /* '|vaken' */
	bool wake; /* '|väck' */
	bool no_kbd; /* '|utantgb' */
	bool autostart; /* '|autostart' */
	bool link; /* '|länk' */
	bool quiet; /* '|tyst' */
	int scale;  /* '|skala=N', 0 = ingen */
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
/* Kommandot för en start: varje '%u' i cmd blir url citerad för sh ('…', ett ' blir '\''); utan
 * '%u' läggs den citerade url:en sist, efter ett mellanslag. url NULL: '%u' tas bort. -1 om det
 * inte ryms i size. */
int pk_applist_cmd(char *out, size_t size, const char *cmd, const char *url);
/* En länk som får öppnas: 1 till PK_APP_URL_MAX-1 byte, inga blanksteg eller styrtecken, och inte
 * '-' först (den blir ett argument till appen, inte en flagga). */
bool pk_applist_url_ok(const char *url);
/* Standardlistan: 'Terminal|foot'. */
void pk_applist_default(struct pk_applist *l);

#endif
