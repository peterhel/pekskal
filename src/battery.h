/*
 * Batteriet i skalet: hemmets batterifält och notisen när det blir lågt.
 * - vid start letas batteriet (type = Battery med capacity) och laddarna (andra typer med online)
 *   upp i power_supply-katalogen; inget batteri = inget fält och ingen läsning;
 * - läses var PK_BAT_POLL_US (inte i varje bildruta): capacity, status, voltage_ocv eller
 *   voltage_now, charge_now och laddarnas online. Fältet ritas bara om när något som syns ändras;
 * - laddsymbolen bara när någon laddare har online = 1 (utan laddare i sysfs: status Charging).
 *   Laddarens och statusens övergångar loggas;
 * - mätaren kan fastna (plattans axp288_fuel_gauge stod på 7 % i timmar medan voltage_ocv låg
 *   på 4,21 V och charge_now på 0, och visade 7 % med laddaren i): medan voltage_ocv (annars
 *   voltage_now) finns visas i stället en uppskattning ur spänningen (OCV-kurva för en
 *   Li-ion-cell, medelvärde över PK_BAT_AVG_US, i steg om 5 med hysteres) som '~80 %', om
 *   capacity har stått still i mer än PK_BAT_STUCK_US (inte under status Full), eller direkt om
 *   charge_now är 0 eller uppskattningen skiljer mer än PK_BAT_FAR från capacity (cap_since
 *   börjar om med skalet). Det gäller vid urladdning som vid laddning; under laddning är
 *   spänningen förhöjd, så uppskattningen hamnar hellre lite högt. Laddsymbolen som vanligt.
 *   Det loggas när uppskattningen börjar och slutar; den slutar när capacity rör sig igen
 *   och inget av det direkta gäller;
 * - under PK_BAT_LOW % utan laddare: fältet rött och en notis, en gång; under PK_BAT_CRIT % en
 *   notis till. Laddare i, eller nivån tillbaka på PK_BAT_REARM %, nollställer.
 * - medan skärmen är av (pk_battery_set_asleep) visas ingen notis och den tänder inte skärmen: den
 *   sparas och visas när skärmen tänds. Då är 30 s-läsningen batteriets enda timer.
 * - batteriskyddet (pk_battery_guard_load, pk_battery_set_guard): ett tak för laddningen, av, 80
 *   eller 90 %, sparat i guard_path ('av', '80' eller '90'; saknas filen är det av). Det styr
 *   laddaren med constant_charge_voltage (den första laddaren som har filen, AXP288:s
 *   axp288_charger):
 *   - 90 %: constant_charge_voltage = PK_BAT_GUARD_CV (4,1 V, hårdvarans lägsta steg, ~90 %);
 *   - 80 %: samma tak, och en regulator: med laddaren i och skattningen (nedan) på PK_BAT_GUARD_HOLD
 *     eller mer sätts constant_charge_current till PK_BAT_GUARD_CC (lägsta) och input_current_limit
 *     till PK_BAT_GUARD_ILIM, så att plattan drivs från laddaren men batteriet knappt laddas; under
 *     PK_BAT_GUARD_RESUME släpps det. Högst en ändring per PK_BAT_GUARD_GAP_US;
 *   - av (och laddaren ur, och vid avslut): värdena tillbaka.
 *   Ett värde läses alltid precis innan det sänks, och det är det som skrivs tillbaka (kärnan
 *   sätter input_current_limit efter laddartypen när laddaren ansluts, så ett värde från starten
 *   kan vara fel). De sänkta värdenas gamla står i guard_state (en fil i /run): ett skal som dött
 *   med skyddet på läser dem vid start. Vid varje läsning kontrolleras att de sänkta värdena står
 *   kvar; har kärnan satt nya (laddaren i igen, omstart av drivrutinen) blir de de gamla och
 *   sänks på nytt. Skattningen är voltage_ocv (AXP288 räknar själv bort strömmen genom cellens
 *   inre resistans), annars voltage_now minus current_now gånger PK_BAT_GUARD_MOHM medan det
 *   laddar, genom OCV-kurvan. Kurvan är allmän för Li-ion: runt 80 % är den ungefär 12 mV per
 *   procent, så skattningen är på ±5 procentenheter när. Batterifältet visar en sköld i stället
 *   för blixten när skyddet håller tillbaka (80: regulatorn håller; 90: laddaren i och status
 *   inte Charging). Ändringar loggas.
 * Ingen klocka här inne: tiderna kommer utifrån; main väcker pk_battery_tick vid pk_battery_deadline.
 */
#ifndef PK_BATTERY_H
#define PK_BATTERY_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "touch.h"
#include "ui_note.h"

#define PK_BAT_ROOT "/sys/class/power_supply"
#define PK_BAT_POLL_US 30000000ULL
#define PK_BAT_STUCK_US (30 * 60 * 1000000ULL)
#define PK_BAT_AVG_US 60000000ULL
#define PK_BAT_FAR 30  /* capacity och spänningen skiljer mer än så: uppskattningen direkt */
#define PK_BAT_HYST 4 /* uppskattningen byts först när den skiljer så mycket från den som visas */
#define PK_BAT_LOW 15
#define PK_BAT_CRIT 5
#define PK_BAT_REARM 20
#define PK_BAT_CHARGERS 4
#define PK_BAT_SAMPLES 8
#define PK_BAT_PATH_MAX 256
#define PK_BAT_GUARD_PATH "/var/lib/pekskal/batteriskydd" /* inställningen, överlever omstart */
#define PK_BAT_GUARD_STATE "/run/pekskal-batteriskydd"    /* de sänkta värdenas gamla */
#define PK_BAT_GUARD_CV 4100000   /* µV: taket för 80 och 90 % */
#define PK_BAT_GUARD_CC 200000    /* µA: AXP288:s lägsta laddström, när 80 % håller */
#define PK_BAT_GUARD_ILIM 500000  /* µA: in från laddaren när 80 % håller */
#define PK_BAT_GUARD_HOLD 80
#define PK_BAT_GUARD_RESUME 75
#define PK_BAT_GUARD_GAP_US 60000000ULL
#define PK_BAT_GUARD_MOHM 150     /* cellens inre resistans för voltage_now under laddning */
#define PK_BAT_GUARD_KNOBS 3      /* constant_charge_voltage, constant_charge_current, input_current_limit */

struct pk_ui;
struct pk_home;

struct pk_battery {
	struct pk_home *home;
	struct pk_note note;
	char dir[PK_BAT_PATH_MAX]; /* batteriets katalog, "" = inget batteri */
	char charger[PK_BAT_CHARGERS][PK_BAT_PATH_MAX];
	int ncharger;
	int capacity;        /* senast lästa, -1 = inte läst */
	uint64_t cap_since;  /* sedan dess har capacity stått still */
	char status[24];     /* som i sysfs, "" = okänt */
	int online;          /* någon laddare online: 1, ingen 0, -1 = inte läst */
	struct { uint64_t t; long uv; } sample[PK_BAT_SAMPLES]; /* spänningen, äldst först */
	int nsample;
	int est;             /* uppskattningen som visas, -1 = ingen */
	int pct;             /* det som visas, -1 = inget */
	bool charging;
	int warned;          /* 0, PK_BAT_LOW eller PK_BAT_CRIT: notisen har visats */
	uint64_t next;       /* nästa läsning */
	bool asleep;         /* skärmen är av */
	char held[PK_NOTE_TEXT_MAX]; /* notisen som kom medan skärmen var av, "" = ingen */
	FILE *log;
	/* Batteriskyddet. */
	int guard;           /* 0 = av, 80 eller 90 */
	char guard_path[PK_BAT_PATH_MAX];  /* "" = sparas inte */
	char guard_state[PK_BAT_PATH_MAX]; /* "" = sparas inte */
	char ctl[PK_BAT_PATH_MAX];         /* laddaren som styrs, "" = ingen: skyddet gör ingenting */
	bool low[PK_BAT_GUARD_KNOBS];      /* värdet är sänkt av skalet */
	long back[PK_BAT_GUARD_KNOBS];     /* det skrivs tillbaka då */
	bool holding;        /* 80 %: regulatorn håller tillbaka laddningen */
	uint64_t held_at;    /* senaste ändringen, 0 = ingen */
	int gest;            /* skattningen för skyddet, -1 = ingen */
};

/* Notisen under textraden; leta upp batteriet och laddarna under root och läs första gången. */
int pk_battery_init(struct pk_battery *b, struct pk_ui *ui, const char *root, FILE *log, uint64_t now_us);
/* Skärmen släcks (en synlig notis göms) eller tänds (en sparad notis visas). */
void pk_battery_set_asleep(struct pk_battery *b, bool asleep, uint64_t now_us);
/* Pekhändelse: true om notisen tog den. */
bool pk_battery_touch(struct pk_battery *b, const struct pk_touch_event *ev);
/* När pk_battery_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_battery_deadline(const struct pk_battery *b);
void pk_battery_tick(struct pk_battery *b, uint64_t now_us);
/* Batteriskyddet: inställningen ur path, de gamla värdena ur state om ett skal dog med skyddet
 * på (NULL = sparas inte), och laddaren sätts efter inställningen. */
void pk_battery_guard_load(struct pk_battery *b, const char *path, const char *state, uint64_t now_us);
/* 0 (av), 80 eller 90, sparat; laddaren sätts direkt. -1 om pct är något annat eller om det inte
 * gick att spara (det gäller ändå). */
int pk_battery_set_guard(struct pk_battery *b, int pct, uint64_t now_us);
/* Skalet avslutas: laddarens värden tillbaka. */
void pk_battery_finish(struct pk_battery *b);
/* Procent för en Li-ion-cell i vila vid uv mikrovolt (0–100). */
int pk_battery_ocv_pct(long uv);

#endif
