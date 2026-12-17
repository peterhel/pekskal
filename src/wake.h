/*
 * Väckning från pkpush (apps/pkpush): ett push-meddelande har kommit till en app med
 * '|push=APPID' i applistan, och appen lyssnar inte själv på pkpush (den sover, är fryst eller
 * kör inte). pkpush skickar 'wake APPID [hög]' till skalet (ctl.h), som
 * - tinar appen (thaw: viloläget fryser apparna när skärmen är av; NULL = inget att tina),
 * - tänder skärmen om meddelandet har hög prioritet och skärmen är av (som ett kort tryck på
 *   strömknappen); det som visas ändras inte,
 * - startar appen i bakgrunden om den inte kör (den visas inte förrän någon trycker på rutan).
 * pkpush håller meddelandet tills appen ansluter och lyssnar.
 */
#ifndef PK_WAKE_H
#define PK_WAKE_H

#include <stdbool.h>
#include <stdint.h>

struct pk_app;
struct pk_power;

struct pk_wake {
	struct pk_app *app;
	struct pk_power *power; /* NULL = ingen skärm att tända */
	void (*thaw)(void *data, int app); /* appens index; NULL = inget att tina */
	void *thaw_data;
};

enum pk_wake_result {
	PK_WAKE_NO_APP,  /* ingen app har push=APPID */
	PK_WAKE_RUNNING, /* kör (eller startar, eller stängs) redan: tinad */
	PK_WAKE_STARTED, /* startad i bakgrunden */
	PK_WAKE_FAILED,  /* kör inte och gick inte att starta */
};

/* Väck appen med push-id push. *app: dess index (-1 om ingen). */
enum pk_wake_result pk_wake(struct pk_wake *w, const char *push, bool high, uint64_t now_us, int *app);

#endif
