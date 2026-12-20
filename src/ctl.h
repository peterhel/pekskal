/*
 * Kontrollsocketen: skalet styrs över SSH med pkctl (se skärmen, tryck, skriv). AF_UNIX
 * SOCK_SEQPACKET i en katalog som bara ägaren (root) når; dessutom släpps bara klienter med
 * SO_PEERCRED uid 0 in. Ett kommando per paket, ett svar per paket: 'ok …' eller 'fel …'.
 *
 *   shot [-ppm] [FIL]        det som visas, som PNG (eller PPM) i FIL (absolut sökväg; standard
 *                            shot.png bredvid socketen). Svar 'ok FIL BxH'. En barnprocess
 *                            komponerar, skriver och svarar; anslutningen stängs efter svaret.
 *   tap [-app] X Y           DOWN, PK_CTL_TAP_MS, UP, i panelens koordinater (som pekskärmen,
 *                            oavsett vridning). Svar när UP är skickat. -app: (X, Y) i den visade
 *                            appens koordinater (som i appens bild), inte panelens; 'fel ingen
 *                            app visas' annars.
 *   drag X1 Y1 X2 Y2 MS      DOWN, MOTION var PK_CTL_STEP_MS, UP efter MS ms.
 *   key TEXT                 som tangentbordet: hemmets textrad eller den visade appen.
 *                            \n = enter, \b = radera, \\ = \. \{NAMN} = en specialtangent till
 *                            den visade appen: esc, f1 … f12, enter, tab, backspace, delete,
 *                            up, down, left, right eller ett tecken, med ctrl+ och/eller shift+
 *                            före (\{esc}, \{ctrl+f5}, \{ctrl+c}).
 *   key-meta                 som Windows-knappen: raden över appen, eller Hem. Svar
 *                            'ok rad', 'ok hem' eller 'ok inget' (hemmet visas).
 *   vol N                    volymen i procent (0 = tyst).
 *   back                     Hem.
 *   show NAMN                visa appen, eller starta den (som ett tryck på rutan).
 *   close NAMN               stäng appen som × i raden (pk_app_close: close, SIGTERM, SIGKILL).
 *                            Svar när den är borta, 'ok stängd NAMN', eller 'fel NAMN har inte
 *                            stängt på N s' efter close_ms (PK_CTL_CLOSE_MS); 'ok NAMN kör inte'
 *                            direkt om den inte kör.
 *   apps                     en rad per app: 'NAMN<tab>tillstånd [visas] [pid=N] [senast=N] kat=TEXT'.
 *                            senast=1 är den senast visade; kat är rubriken på hemmet, sist på
 *                            raden (den kan innehålla mellanslag).
 *   state                    'ok vol=… rss=…kB visad=NAMN|hem'.
 *   power short|long         som ett kort eller långt tryck på strömknappen. Svar 'ok skärm på|av',
 *                            'ok meny' eller 'ok meny stängd'.
 *   screen                   'ok on' eller 'ok off'.
 *   restart-shell            som Starta om skalet i strömmenyn: apparna får close (högst 2 s),
 *                            sedan avslutar skalet sig och systemd startar det igen. Svar
 *                            'ok startar om skalet' direkt.
 *   restart-audio            som Starta om ljudet i strömmenyn (audio.h): menyn visar vad som
 *                            händer tills det är klart. Svar 'ok startar om ljudet' direkt.
 *   sleep-state              vad som sover (sleep.h): 'ok skärm=på|av frysta=NAMN,…|- governor=…
 *                            suspend=om N s|spelar|hålls (ssh)|av (labbläge)|aldrig|- suspends=N
 *                            pek=avstängd|på|-'.
 *   wifi-state               wifi-vakten (wifi.h): 'ok wifi=på|av svar=för N s sedan|- steg=-|anslut|radio|
 *                            modul|vila tapp=N steg=N läge=ok|varning|återansluter|nere adress=A|ingen
 *                            signal=N dBm|- fel=för N s sedan: TEXT|-' (wifi=av: ingen vakt, ekot går
 *                            inte), eller bara 'ok wifi=av' utan gränssnitt.
 *   lab on|off|state         labbläget (sleep.h: aldrig suspend), på eller av och sparat, eller
 *                            bara läst. Svar 'ok labbläge på|av', med ' (sparas inte)' efter om
 *                            filen inte gick att skriva; 'fel ingen sömn' utan sömn.
 *   rotate auto|0|90|180|270|state
 *                            rotationen (orient.h): auto (accelerometern) eller låst med bilden
 *                            vriden så många grader medurs, sparat; state läser bara. Svar
 *                            'ok rotation=auto|låst läge=GRADER skärm=GRADER' (läge: plattans
 *                            eller låsets, skärm: det som visas, en app kan kräva ett annat), med
 *                            ' (sparas inte)' efter om filen inte gick att skriva; 'fel ingen
 *                            rotation' utan.
 *   wake APPID [hög]         från pkpush: väck appen med '|push=APPID' (wake.h). Svar 'ok kör NAMN',
 *                            'ok startar NAMN', 'fel ingen app med push=APPID' eller
 *                            'fel NAMN gick inte att starta'.
 *   open URL                 öppna länken i appen med '|länk' (wake.h, pk_wake_open), från pkopen.
 *                            Svar 'ok startar NAMN', 'ok startar om NAMN' (den körde: stängs och
 *                            startas med länken), 'fel ingen app med |länk' eller 'fel NAMN gick
 *                            inte att starta'. URL: pk_applist_url_ok.
 *   notify APP|RUBRIK|TEXT   en notis till appen (wake.h, pk_wake_notify), från pknotis: APP är
 *                            namnet i applistan eller push-id:t, TEXT får innehålla '|'; styrtecken
 *                            blir mellanslag. Tom RUBRIK = appens namn. Svar 'ok visas NAMN',
 *                            'ok väntar NAMN' (skärmen av), 'ok tyst NAMN', 'ok syns redan NAMN',
 *                            'fel ingen app APP' eller 'fel slut på minne'. Bara APP och RUBRIK
 *                            loggas.
 *
 * pkpush och apparna kör som appanvändaren och når inte kontrollsocketen (katalogen är root:s). För
 * dem finns en egen socket, väckningssocketen (pk_ctl_listen_wake, PK_CTL_WAKE_DEFAULT): ägd av
 * appanvändaren, 0600, och där gäller bara 'wake', 'open' och 'notify', från appanvändaren eller root.
 *
 * Tryck och drag går genom samma väg som pekskärmen (touch-callbacken: volymlist, app,
 * tangentbord, tidslogg) men med en egen slot, PK_TOUCH_SYNTH_SLOT. Ett tryck eller drag åt
 * gången; tiden styrs av en timerfd i loopen, ingen sömn.
 */
#ifndef PK_CTL_H
#define PK_CTL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "loop.h"
#include "touch.h"

#define PK_CTL_DEFAULT "/run/pekskal/ctl"
#define PK_CTL_WAKE_DEFAULT "/run/pekskal-wake.sock"
#define PK_CTL_SHOT_NAME "shot"
#define PK_CTL_CLIENTS 4
#define PK_CTL_LINE_MAX 512
#define PK_CTL_REPLY_MAX 4096
#define PK_CTL_PATH_MAX 108 /* sun_path */
#define PK_CTL_TAP_MS 50
#define PK_CTL_STEP_MS 16
#define PK_CTL_DRAG_MAX_MS 10000
#define PK_CTL_CLOSE_MS 8000 /* close + SIGTERM + SIGKILL (wl_app.h) och lite till */
#define PK_CTL_CLOSE_POLL_MS 50
#define PK_CTL_SHOT_NICE 10 /* barnet som skriver bilden ska inte ta tid från skalet */

enum pk_ctl_op {
	PK_CTL_SHOT,
	PK_CTL_TAP,
	PK_CTL_DRAG,
	PK_CTL_KEY,
	PK_CTL_VOL,
	PK_CTL_BACK,
	PK_CTL_SHOW,
	PK_CTL_APPS,
	PK_CTL_STATE,
	PK_CTL_POWER,
	PK_CTL_SCREEN,
	PK_CTL_RESTART_SHELL,
	PK_CTL_META,
	PK_CTL_RESTART_AUDIO,
	PK_CTL_SLEEP_STATE,
	PK_CTL_WIFI_STATE,
	PK_CTL_WAKE,
	PK_CTL_LAB,
	PK_CTL_ROTATE,
	PK_CTL_CLOSE,
	PK_CTL_OPEN,
	PK_CTL_NOTIFY,
};

struct pk_ctl_cmd {
	enum pk_ctl_op op;
	int n[5];  /* tap X Y, drag X1 Y1 X2 Y2 MS, vol N, power: 1 = long, wake: 1 = hög,
		    * lab: 0 = off, 1 = on, 2 = state */
	bool ppm;  /* shot -ppm */
	bool app;  /* tap -app */
	/* shot: filen ("" = standard), key: texten avkodad (en specialtangent: PK_CTL_SPECIAL NAMN }),
	 * show och close: namnet, wake: APPID, open: URL, notify: APP, RUBRIK och TEXT efter varandra
	 * med NUL emellan, RUBRIK från arg + n[0] och TEXT från arg + n[1] */
	char arg[PK_CTL_LINE_MAX];
};

#define PK_CTL_SPECIAL '\x01'

/* Tolka en rad (ett \n på slutet tas bort). 0, eller -1 med orsaken i *err. */
int pk_ctl_parse(const char *line, struct pk_ctl_cmd *c, const char **err);
/* En specialtangents namn (len byte, utan \{ }): keysym och modifierare (wl_keymap.h). -1 om okänd. */
int pk_ctl_special(const char *name, size_t len, uint32_t *keysym, uint32_t *mods);

struct pk_app;
struct pk_volume;
struct pk_power;
struct pk_wake;
struct pk_wifi;

struct pk_ctl {
	struct pk_loop *loop;
	struct pk_app *app;    /* ui, comp och wl nås genom appen */
	struct pk_volume *vol; /* NULL = ingen volym */
	struct pk_power *power; /* sätts efter pk_ctl_init; NULL = ingen strömknapp */
	struct pk_wake *wake;   /* sätts efter pk_ctl_init; NULL = 'wake' går inte */
	struct pk_wifi *wifi;   /* sätts efter pk_ctl_init; NULL = inget wifi-gränssnitt */
	pk_touch_cb touch;     /* samma som pekskärmens */
	void *touch_data;
	FILE *log;
	/* Klientens uid (SO_PEERCRED). Tester sätter en egen. -1 om den inte gick att läsa. */
	int (*peer_uid)(int fd, uid_t *uid);
	int lfd; /* lyssnar, -1 = ingen socket */
	int wfd; /* väckningssocketen lyssnar, -1 = ingen */
	uid_t wake_uid; /* den som får väcka utöver root */
	int tfd; /* tryckets timer */
	int cl[PK_CTL_CLIENTS]; /* -1 = ledig */
	/* Avvisad: har fått sitt 'fel', stängs när det den skickat är läst. Stängs en unix-socket
	 * med oläst data får klienten ECONNRESET i stället för svaret. */
	bool rejected[PK_CTL_CLIENTS];
	bool wake_only[PK_CTL_CLIENTS]; /* från väckningssocketen: bara 'wake', 'open' och 'notify' */
	char path[PK_CTL_PATH_MAX];
	char wake_path[PK_CTL_PATH_MAX];
	char dir[PK_CTL_PATH_MAX];
	/* Pågående tryck eller drag. fd: den som väntar på svar, -1 = ingen (gått). */
	struct {
		bool on;
		int fd;
		int x1, y1, x2, y2, x, y;
		uint64_t t0, dur_us;
	} g;
	pid_t last_shot; /* senaste barnet som skriver en bild (tester väntar på det) */
	/* close NAMN som väntar på att appen ska gå, en per anslutning; fd -1 = ledig. */
	struct {
		int fd, app;
		char name[64];
		uint64_t end_us;
	} closing[PK_CTL_CLIENTS];
	int cfd;      /* closings timer, -1 = ingen */
	int close_ms; /* PK_CTL_CLOSE_MS; tester kortar den */
};

/* Timern i loopen; ingen socket än. -1 vid fel. */
int pk_ctl_init(struct pk_ctl *c, struct pk_loop *loop, struct pk_app *app, struct pk_volume *vol,
		pk_touch_cb touch, void *touch_data, FILE *log /* NULL = stderr */);
/*
 * Lyssna på path: katalogen skapas 0700 (finns den ska den vara vår, och blir 0700), socketen
 * 0600; en gammal socket tas bort. -1 vid fel (orsaken i loggen).
 */
int pk_ctl_listen(struct pk_ctl *c, const char *path);
/*
 * Väckningssocketen på path (direkt i en katalog som /run): en gammal tas bort, den nya blir
 * uid:s, 0600. Bara 'wake', 'open' och 'notify', och bara från uid eller root. -1 vid fel (orsaken i loggen).
 */
int pk_ctl_listen_wake(struct pk_ctl *c, const char *path, uid_t uid);
/* En ansluten klient (från accept eller en socketpair i tester). Inte root, eller fullt: svar
 * 'fel …', -1; fd:n stängs när det klienten skickat är läst (ledig plats) eller direkt. */
int pk_ctl_add_client(struct pk_ctl *c, int fd);
/* Samma för väckningssocketen: root eller wake_uid släpps in, och får bara skicka 'wake', 'open' och
 * 'notify'. */
int pk_ctl_add_wake_client(struct pk_ctl *c, int fd);
/* Stäng allt och ta bort socketen. Går bra på en nollställd struct som aldrig startats. */
void pk_ctl_finish(struct pk_ctl *c);

#endif
