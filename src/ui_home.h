/*
 * Hemmet i PK_SURF_BG: en textrad överst med det som skrivits, och under den en dashboard som
 * rullar (vyn: från textraden till tangentbordet, eller till skärmens nederkant när hemmet visas
 * utan tangentbord, pk_home_set_bottom). Uppifrån och ned:
 *   'Spelas just nu'  rutorna som kör, en rad med större rutor (PK_HOME_BIG_MM); tom = ingen rubrik;
 *   'Senast använda'  de senast visade som inte kör (pk_home_set_recent), högst en rad och
 *                     PK_HOME_RECENT_MAX;
 *   en rubrik per kategori (pk_home_set_tile_cat, första bokstaven versal; ingen = 'Övrigt', sist),
 *                     i den ordning kategorierna först förekommer bland rutorna, med ett rutnät av
 *                     alla rutor i den, i rutornas ordning.
 * Varje ruta har namnet under sig. Ruta i (tile[i]) är en app; den kan synas på flera ställen.
 *
 * Ryms allt i vyn verkar ett tryck på DOWN, som förut. Annars rullar ett finger som rör sig mer än
 * PK_HOME_DRAG_MM vyn (utan tröghet) och är inget tryck; ett tryck markerar rutan på DOWN och
 * verkar på UP. Rullning flyttar vyns pixlar och ritar bara remsan som blir synlig; skadan är vyn,
 * aldrig textraden eller tangentbordet. Tryck på en använd ruta anropar on_app med dess index.
 *
 * Medan en app visas är textraden '< Hem' till vänster (on_app(PK_HOME_HOME)), appens namn i
 * mitten och '×' till höger (on_app(PK_HOME_CLOSE)). Annars har textraden längst till höger ett
 * volymfält (högtalare och procent) när det finns en mixer; tryck på det anropar on_volume. Till
 * vänster om det (längst till höger utan mixer) ett batterifält när det finns ett batteri: ikonen
 * fylld efter nivån, en blixt medan laddaren sitter i, och procenten ('~80 %' när den är
 * uppskattad); rött när batteriet är lågt. En grön sköld i stället för blixten när batteriskyddet
 * håller tillbaka laddningen (battery.h, pk_home_set_battery_guard). Trycket på batterifältet går vidare som vanligt.
 * Till vänster om batteriet en wifisymbol när det finns ett wifi-gränssnitt (wifi.h, pk_home_set_wifi):
 * svart när gatewayen svarar (bågarna efter signalen, grå för det som saknas), gul utan eko, blå
 * med stegets nummer (1 anslut, 2 radio, 3 modul) medan vakten återansluter, röd och överstruken
 * utan gränssnitt eller med det nere; tryck på den anropar on_wifi.
 * Till vänster om det ett orange 'L' medan labbläget är på (sleep.h: plattan somnar inte).
 */
#ifndef PK_UI_HOME_H
#define PK_UI_HOME_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"
#include "zones.h"

#define PK_HOME_TEXT_MAX 256
#define PK_HOME_TILES_MAX 32
#define PK_HOME_NAME_MAX 48
#define PK_HOME_RECENT_MAX 5
#define PK_HOME_ITEMS_MAX (3 * PK_HOME_TILES_MAX)
#define PK_HOME_HEADS_MAX (2 + PK_HOME_TILES_MAX)
#define PK_HOME_RUNNING "Spelas just nu"
#define PK_HOME_RECENT "Senast använda"
#define PK_HOME_OTHER "Övrigt"

/* Rutnätet i mm: ruta, stor ruta (kör), namnraden under, minsta mellanrum, kant mot skärm och
 * textrad, rubrik, och hur långt ett finger får röra sig innan det rullar. */
#define PK_HOME_TILE_MM 16.0
#define PK_HOME_BIG_MM 20.0
#define PK_HOME_HEAD_MM 6.0
#define PK_HOME_DRAG_MM 3.0
#define PK_HOME_LABEL_MM 5.0
#define PK_HOME_GAP_MM 3.0
#define PK_HOME_MARGIN_MM 3.0
#define PK_HOME_CLOSE_MM 12.0 /* ×-zonens bredd i textraden */
#define PK_HOME_VOL_MM 24.0   /* volymfältets bredd i textraden */
#define PK_HOME_BAT_MM 26.0   /* batterifältets bredd i textraden */
#define PK_HOME_LAB_MM 6.0    /* labblägets 'L' i textraden */
#define PK_HOME_WIFI_MM 10.0  /* wifisymbolen i textraden */
#define PK_HOME_TILE_COLOR 0xf0c040 /* rutans färg när appen inte anger någon */

/* on_app utan ruta: textradens Hem- och ×-zoner medan en app visas. */
#define PK_HOME_HOME (-1)
#define PK_HOME_CLOSE (-2)

/* app = rutans index, PK_HOME_HOME eller PK_HOME_CLOSE. */
typedef void (*pk_home_on_app)(void *data, int app);

struct pk_font;

struct pk_home_tile {
	/* Rutan och namnet i sin kategori, i ytans (= skärmens) koordinater vid nuvarande rullning; kan
	 * ligga utanför vyn. Tomma om rutan inte är använd. */
	struct pk_rect r;
	struct pk_rect label;
	char name[PK_HOME_NAME_MAX];
	char cat[PK_HOME_NAME_MAX]; /* som i listan; "" = Övrigt */
	uint32_t color;
	uint32_t *icon;     /* tile_w x tile_h, skalad och blandad mot color; NULL = bokstaven */
	uint32_t *icon_big; /* big_w x big_h, samma bild för 'Spelas just nu' */
	bool used;    /* har en app */
	bool running; /* appen kör: liten markering i hörnet */
	bool closing; /* appen stängs: rutan grå med × */
	int unread;   /* olästa notiser (wake.h): antalet i rött i övre vänstra hörnet, 0 = inget */
};

/* En ruta på dashboarden, i innehållets koordinater (px; y = 0 är vyns överkant utan rullning). */
struct pk_home_item {
	int tile; /* index i tile[] */
	bool big; /* 'Spelas just nu' */
	bool cat; /* i sin kategori (tile[].r) */
	struct pk_rect r, label;
};

struct pk_home_head {
	char text[PK_HOME_NAME_MAX];
	struct pk_rect r; /* innehållets koordinater */
};

struct pk_home {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_rect line;  /* textraden */
	struct pk_rect close; /* ×-zonen längst till höger i textraden */
	struct pk_rect vol;   /* volymfältet längst till höger i textraden */
	struct pk_rect bat;   /* batterifältet, till vänster om volymfältet (eller längst till höger) */
	struct pk_rect view;  /* dashboarden: under textraden, till bottom */
	struct pk_home_tile tile[PK_HOME_TILES_MAX];
	int ntiles; /* PK_HOME_TILES_MAX, eller 0 om inte ens en rad ryms med tangentbordet */
	int tile_w, tile_h, big_w, big_h; /* px */
	struct pk_home_item item[PK_HOME_ITEMS_MAX];
	int nitems;
	struct pk_home_head head[PK_HOME_HEADS_MAX];
	int nheads;
	int recent[PK_HOME_TILES_MAX]; /* rutornas index, senast först */
	int nrecent;
	int scroll;    /* px av innehållet ovanför vyn */
	int content_h; /* innehållets höjd i px */
	/* Fingret som kan rulla: slot (-1 = inget), var det gick ned, rullningen då, rutan det
	 * trycker på (item, -1 = ingen) och om det har blivit en rullning. */
	int finger, finger_x0, finger_y0, finger_scroll0, pressed;
	bool dragging;
	int drag_px;
	int text_px, label_px, initial_px, initial_big_px, head_px;
	char text[PK_HOME_TEXT_MAX];
	int len;
	bool app_shown; /* textraden är '< Hem   namn   ×' */
	char app_name[PK_HOME_NAME_MAX];
	pk_home_on_app on_app;
	void *app_data;
	int vol_pct; /* -1 = inget volymfält */
	bool vol_muted;
	void (*on_volume)(void *data);
	void *vol_data;
	int bat_pct; /* -1 = inget batterifält */
	bool bat_est, bat_charging, bat_low;
	bool bat_guard; /* skölden i stället för blixten */
	int wifi_look;        /* enum pk_wifi_look (wifi.h), -1 = ingen symbol */
	int wifi_step;        /* steget som pågår (enum pk_wifi_step) */
	int wifi_dbm;         /* signalen, 0 = okänd */
	struct pk_rect wifi_r; /* där symbolen ritades senast */
	void (*on_wifi)(void *data);
	void *wifi_data;
	bool lab;            /* labbläget: 'L' till vänster om wifi och batteriet */
	struct pk_rect lab_r; /* där 'L' ritades senast */
};

/* Skapa bakgrundsytan över hela skärmen, med vyn ned till tangentbordet; rita och visa. -1 vid fel. */
int pk_home_init(struct pk_home *h, struct pk_comp *comp, struct pk_font *font,
		 const struct pk_metrics *m);
/*
 * Nya mått (skärmen vriden, pk_mm_turn): textraden, vyn och rutnätet läggs ut igen för den nya
 * bredden och allt ritas om. Rutornas och textens storlek i px står kvar, och ikonerna med dem.
 * Vyn går till skärmens kant om den gjorde det. -1 utan minne.
 */
int pk_home_set_metrics(struct pk_home *h, const struct pk_metrics *m);
/* Släpp ikonerna. */
void pk_home_finish(struct pk_home *h);
void pk_home_set_on_app(struct pk_home *h, pk_home_on_app cb, void *data);
/* Ruta i (< ntiles) får en app: namn och färg (0xrrggbb). name NULL = tom ruta (och ingen kategori). */
void pk_home_set_tile(struct pk_home *h, int i, const char *name, uint32_t color);
/* Ruta i:s kategori som i listan ('spel'); NULL eller "" = Övrigt. */
void pk_home_set_tile_cat(struct pk_home *h, int i, const char *cat);
/* Kategorins rubrik i out: första bokstaven versal (a–z och Latin-1 som å, ä, ö), "" = Övrigt. */
void pk_home_cat_title(const char *cat, char *out, size_t size);
/*
 * Ruta i:s ikon: en PNG-sökväg eller ett ikonnamn (icon.h), skalad en gång till rutans båda
 * storlekar. Gäller tills nästa pk_home_set_tile. -1 och en rad på err om den inte går att läsa;
 * rutan behåller bokstaven.
 */
int pk_home_set_tile_icon(struct pk_home *h, int i, const char *icon, FILE *err);
/* Markeringarna på ruta i: appen kör (och står under 'Spelas just nu'), stängs. En app som startar
 * har ingen egen markering: laddaren (ui_load.h) visar det. */
void pk_home_set_tile_state(struct pk_home *h, int i, bool running, bool closing);
/* Olästa notiser på ruta i: n > 0 ritar antalet (9+ över nio) i rött i rutans övre vänstra hörn,
 * 0 tar bort det. pk_home_set_tile nollar det. */
void pk_home_set_tile_unread(struct pk_home *h, int i, int n);
/* Senast använda: rutornas index, senast först. Rutor som kör eller är tomma visas inte där. */
void pk_home_set_recent(struct pk_home *h, const int *tiles, int n);
/* Vyns nederkant i px: tangentbordets överkant, eller skärmens höjd när hemmet visas utan det. */
void pk_home_set_bottom(struct pk_home *h, int y);
/* Rulla till y px (0 = överst), begränsat till [0, pk_home_scroll_max]. */
void pk_home_scroll_to(struct pk_home *h, int y);
int pk_home_scroll_max(const struct pk_home *h);
/* Volymfältet: nivå i procent och om det är tyst. pct < 0 tar bort fältet. */
void pk_home_set_volume(struct pk_home *h, int pct, bool muted);
void pk_home_set_on_volume(struct pk_home *h, void (*cb)(void *data), void *data);
/* Batterifältet: nivå i procent (pct < 0 tar bort fältet), uppskattad ('~'), laddaren i, lågt (rött). */
void pk_home_set_battery(struct pk_home *h, int pct, bool est, bool charging, bool low);
/* Batteriskyddet håller tillbaka laddningen: skölden i stället för blixten. */
void pk_home_set_battery_guard(struct pk_home *h, bool on);
/* Wifisymbolen: look (enum pk_wifi_look; < 0 tar bort den), steget och signalen i dBm (0 = okänd).
 * Ritas bara om när något av det ändras. */
void pk_home_set_wifi(struct pk_home *h, int look, int step, int dbm);
void pk_home_set_on_wifi(struct pk_home *h, void (*cb)(void *data), void *data);
/* Labbläget på eller av: 'L' i textraden. */
void pk_home_set_lab(struct pk_home *h, bool on);
/* En app visas (name): textraden blir '< Hem   name   ×'. NULL: texten igen. */
void pk_home_set_app_shown(struct pk_home *h, const char *name);
/* Skriv i textraden: tecken läggs till, "\b" raderar ett tecken, "\n" tömmer raden.
 * Har samma form som pk_kbd_on_key och är tangentbordets standardmottagare. */
void pk_home_type(void *home, const char *utf8, uint32_t keysym);
/* true om trycket träffade en använd ruta, textradens zoner, volymfältet eller wifisymbolen (DOWN), eller går
 * att rulla med (DOWN i vyn, och samma fingers MOTION och UP). */
bool pk_home_touch(struct pk_home *h, const struct pk_touch_event *ev);

#endif
