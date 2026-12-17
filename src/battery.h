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
/* Procent för en Li-ion-cell i vila vid uv mikrovolt (0–100). */
int pk_battery_ocv_pct(long uv);

#endif
