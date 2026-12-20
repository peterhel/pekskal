/*
 * Telefonens tillstånd utan Wayland, ljud och socketar: knappsatsens nummer, samtalet (ett i
 * taget) och förbindelsen med baresip. Händelserna från baresip (ctrl.h) och trycken i appen
 * ändrar det; main.c ritar det, sätter på ringsignalen medan call == PT_C_INCOMING och tiden
 * medan PT_C_ACTIVE, och ber skalet visa appen när ett samtal kommer in.
 */
#ifndef PT_PHONE_H
#define PT_PHONE_H

#include <stdbool.h>

#include "ctrl.h"

#define PT_DIAL_MAX 32
#define PT_DTMF_SHOW 20 /* så många av de senast skickade DTMF-tecknen visas */

enum pt_call { PT_C_IDLE, PT_C_INCOMING, PT_C_OUTGOING, PT_C_ACTIVE };
enum pt_link { PT_L_CONNECTING, PT_L_DOWN, PT_L_UP };
enum pt_reg { PT_R_UNKNOWN, PT_R_OK, PT_R_FAIL };

struct pt_phone {
	char dial[PT_DIAL_MAX]; /* knappsatsens nummer; står kvar efter samtalet (ring igen) */
	enum pt_call call;
	char id[96];     /* baresips id för samtalet; tomt tills CALL_OUTGOING för ett utgående */
	char number[64]; /* den andra partens nummer */
	char name[96];   /* och namn, om baresip vet det */
	bool remote_ringing; /* utgående: det ringer hos den andra (CALL_RINGING) */
	long t0;         /* ms (CLOCK_MONOTONIC) när samtalet kopplades */
	bool muted, dtmf_open;
	char dtmf[PT_DTMF_SHOW + 1];
	enum pt_link link;
	enum pt_reg reg;
	char note[320]; /* rad på knappsatsen efter ett samtal eller fel; töms vid nästa tryck */
	int others;     /* andra samtal som baresip håller (listcalls, ett inkommande under samtalet) */
	char hung[96];  /* id för samtalet appen lade på: dess CALL_CLOSED gäller inget av de andra */
};

void pt_phone_init(struct pt_phone *p);

/* Knappsatsen: lägg till ett tecken (0-9 * # +), ta bort det sista. true om numret ändrades. */
bool pt_phone_key(struct pt_phone *p, char c);
bool pt_phone_del(struct pt_phone *p);
/* Ring numret på knappsatsen: true (samtalet visas som utgående) om det finns ett nummer och
 * inget samtal pågår; main skickar då dial. */
bool pt_phone_dial(struct pt_phone *p);
/* Svara: samtalet visas som pågående direkt (ringsignalen tystnar), main skickar accept. */
void pt_phone_answer(struct pt_phone *p, long now);
/* Lägg på eller avvisa: samtalet försvinner direkt med note på knappsatsen; CALL_CLOSED för det
 * kommer sedan och gäller inget samtal. */
void pt_phone_hangup(struct pt_phone *p, const char *note);
/* Mikrofonen av/på: visas direkt, svaret på mute rättar om baresip säger annat. */
void pt_phone_mute(struct pt_phone *p);
/* DTMF-tecken skickat under samtalet: visas. */
void pt_phone_dtmf(struct pt_phone *p, char c);

/* Samtalets id till accept och hangup när baresip har flera samtal (annars gäller kommandot
 * baresips aktuella samtal, och NULL: inga params). */
const char *pt_phone_target(const struct pt_phone *p);

/*
 * En händelse eller ett svar från baresip. now = ms. true om något som syns ändrades. Svaret på
 * listcalls (efter varje anslutning) visar ett samtal som redan finns, om appen inte visar något:
 * ett pågående före ett utgående före ett inkommande, med tiden räknad från baresips.
 */
bool pt_phone_msg(struct pt_phone *p, const struct pt_msg *m, long now);
/* Förbindelsen kom upp (true) eller gick inte att få (false). Ett pågående samtal syns inte längre
 * (baresip kan ha dött med det). */
bool pt_phone_link(struct pt_phone *p, bool up);

#endif
