/*
 * Väckning från pkpush (apps/pkpush): ett push-meddelande har kommit till en app med
 * '|push=APPID' i applistan, och appen lyssnar inte själv på pkpush (den sover, är fryst eller
 * kör inte). pkpush skickar 'wake APPID [hög]' till skalet (ctl.h), som
 * - tinar appen (thaw: viloläget fryser apparna när skärmen är av; NULL = inget att tina),
 * - tänder skärmen om meddelandet har hög prioritet och skärmen är av (som ett kort tryck på
 *   strömknappen); det som visas ändras inte,
 * - startar appen i bakgrunden om den inte kör (den visas inte förrän någon trycker på rutan).
 * pkpush håller meddelandet tills appen ansluter och lyssnar.
 *
 * Aktivering (xdg_activation_v1, wl_server.h): en app som kör men inte visas, t.ex. telefonen
 * (Linphone) med '|bakgrund' när ett samtal kommer, ber om att få visa sitt fönster. Med en
 * betrodd token, eller utan för en app med '|väck' i applistan, tinas den, tänds skärmen om den är
 * av (som ett kort tryck på strömknappen) och appen visas (pk_app_show). Annars händer inget. Allt
 * loggas på stderr. Med startnyckeln (XDG_ACTIVATION_TOKEN, wl_launch.h) visas en app som startar
 * bara om den fortfarande är vald (laddaren visas): Hem under starten, eller en start i bakgrunden,
 * gäller, utom för en app med '|väck'.
 *
 * Länkar (pkopen, 'open URL' i ctl.h): en app ber skalet öppna en länk. Den går till appen med
 * '|länk' i applistan (den första), som startas med länken och visas (pk_app_open); kör den
 * stängs den först och startas sedan med länken. Är skärmen av tänds den (som ett kort tryck).
 *
 * Notiser ('notify APP|RUBRIK|TEXT' i ctl.h, från pknotis i apps/pknotis): APP är appens namn i
 * applistan (först exakt, sedan utan hänsyn till versaler) eller dess push-id. Appens ruta får en
 * oläst till (pk_home_set_tile_unread) och en notis överst (ui_toast.h) med rutans ikon, utom:
 * - appen visas (eller dess laddare) och skärmen är på: ingenting, den syns ju redan;
 * - appen har '|tyst': bara rutans räknare.
 * Skärmen tänds inte: med den av väntar notisen tills den tänds (som batteriets). Notisljudet
 * (chime.h) spelas när notisen visas eller väntar, alltså också med skärmen av. Den app som
 * visas när skärmen släcks får ingen oläst, men notisen väntar. Tryck på notisen gör som ett
 * tryck på rutan (visar eller startar appen); när appen visas nollas räknaren.
 */
#ifndef PK_WAKE_H
#define PK_WAKE_H

#include <stdbool.h>
#include <stdint.h>

struct pk_app;
struct pk_chime;
struct pk_power;
struct pk_toast;

struct pk_wake {
	struct pk_app *app;
	struct pk_power *power; /* NULL = ingen skärm att tända */
	struct pk_toast *toast; /* NULL = inga notiser överst, bara räknaren */
	struct pk_chime *chime; /* notisljudet (chime.h) när en notis visas eller väntar; NULL = inget */
	void (*thaw)(void *data, int app); /* appens index; NULL = inget att tina */
	void *thaw_data;
};

enum pk_wake_result {
	PK_WAKE_NO_APP,  /* ingen app har push=APPID */
	PK_WAKE_RUNNING, /* kör (eller startar, eller stängs) redan: tinad */
	PK_WAKE_STARTED, /* startad i bakgrunden */
	PK_WAKE_FAILED,  /* kör inte och gick inte att starta */
};

enum pk_open_result {
	PK_OPEN_NO_APP,  /* ingen app har '|länk' */
	PK_OPEN_STARTED, /* startad med länken, visas när den mappar */
	PK_OPEN_RESTART, /* kör: stängs och startas med länken */
	PK_OPEN_FAILED,  /* gick inte att starta */
};

enum pk_notify_result {
	PK_NOTIFY_NO_APP,  /* ingen app heter så eller har det push-id:t */
	PK_NOTIFY_SHOWN,   /* visas överst */
	PK_NOTIFY_HELD,    /* skärmen är av: visas när den tänds */
	PK_NOTIFY_QUIET,   /* '|tyst' (eller inga notiser): bara räknaren */
	PK_NOTIFY_VISIBLE, /* appen syns: ingenting */
	PK_NOTIFY_FAILED,  /* slut på minne */
};

/* En notis till appen name (namn eller push-id). Bara app och rubrik loggas. *app: index (-1 om ingen). */
enum pk_notify_result pk_wake_notify(struct pk_wake *w, const char *name, const char *title, const char *text,
				     uint64_t now_us, int *app);

/* Öppna url (pk_applist_url_ok) i appen med '|länk'. *app: dess index (-1 om ingen). */
enum pk_open_result pk_wake_open(struct pk_wake *w, const char *url, uint64_t now_us, int *app);

/* Väck appen med push-id push. *app: dess index (-1 om ingen). */
enum pk_wake_result pk_wake(struct pk_wake *w, const char *push, bool high, uint64_t now_us, int *app);

/* Klienten c vill visas (pk_wl_activate_cb). true = den visas nu (eller visades redan), eller när
 * fönstret kommer (en start med startnyckeln). */
struct wl_client;
bool pk_wake_activate(struct pk_wake *w, struct wl_client *c, bool trusted, bool launch, uint64_t now_us);

#endif
