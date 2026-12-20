/*
 * Strömknappen i skalet: skärmen av och på, och menyn Starta om skalet / Starta om / Stäng av /
 * Starta om ljudet / Labbläge: på|av / Rotation: auto|låst / Notisljud: på|av /
 * Batteriskydd: av|80 %|90 % / Avbryt.
 * - kort tryck: skärmen av (DPMS, när ingen flip är på väg), eller på igen med full omritning;
 *   är menyn öppen stängs den i stället;
 * - långt tryck (medan knappen hålls): menyn i PK_SURF_MENU mitt på skärmen; var skärmen av
 *   tänds den först;
 * - medan skärmen är av: inga flippar och ingen målning (pk_power_prepare), klienternas
 *   frame-callbacks stryps som för dolda appar, och tryck på pekskärmen kastas (ett finger som
 *   redan var nere får sitt UP, så att ingen mottagare hänger kvar med ett tryck);
 * - menyn tar alla nya tryck medan den är öppen; ett val gäller när fingret släpps på samma knapp;
 * - Starta om / Stäng av: apparna får close, skalet väntar tills de gått, högst
 *   PK_POWER_CLOSE_MS, och kör sedan 'systemctl reboot' / 'systemctl poweroff' genom exec
 *   (fork + exec, ingen shell; tester sätter en egen och fångar kommandot). Går kommandot fel
 *   stängs menyn och skalet går vidare.
 * - Starta om skalet: apparna får close på samma sätt, sedan quit (main avslutar loopen, städar,
 *   återställer CRTC och avslutar med PK_POWER_RESTART_STATUS; systemd startar det igen).
 * - Starta om ljudet: pk_audio_restart (audio.h); menyn visar vad som händer tills det är klart.
 *   Har ljudet hängt sig (pk_power_restart_audio med PK_POWER_AUDIO_NOTICE) visas samma meny som
 *   notis, med 'Ljudet hängde sig' överst, om skärmen är på; är den av startas ljudet om i
 *   mörkret. Ljudvaktens senare försök (PK_POWER_AUDIO_QUIET) visar ingenting.
 * - Labbläge: växlar sömnens labbläge (pk_sleep_set_lab: ingen suspend); knappen visar det
 *   nuvarande, och menyn står kvar med det nya. Utan sleep gör knappen ingenting.
 * - Rotation: auto (skärmen följer accelerometern) eller låst i läget den har nu (orient.h,
 *   sparat); knappen visar det nuvarande, och menyn står kvar. Utan orient gör den ingenting.
 * - Notisljud: på eller av (chime.h, sparat); knappen visar det nuvarande, och menyn står kvar.
 *   Utan chime gör den ingenting.
 * - Batteriskydd: av → 80 % → 90 % → av (battery.h, sparat); knappen visar det nuvarande, och menyn
 *   står kvar. Utan batteri eller utan laddare att styra står det '-' och knappen gör ingenting.
 * - Ryms inte menyn (skärmen ligger, pk_power_set_metrics) blir knapparna lägre.
 * - med sleep (sleep.h) fryses apparna, CPU:n går ned och pekskärmen stängs av medan skärmen är av,
 *   och spelar inget på 2 min blir det suspend. När plattan vaknat tänds skärmen, och det korta
 *   trycket som väckte den (läst efter väckningen) släcker den inte igen.
 * Ingen klocka här inne: tiderna kommer utifrån; main väcker pk_power_tick vid pk_power_deadline.
 */
#ifndef PK_POWER_H
#define PK_POWER_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <linux/input.h>

#include "display.h"
#include "mm.h"
#include "powerkey.h"
#include "surface.h"
#include "touch.h"

#define PK_POWER_CLOSE_MS 2000
#define PK_POWER_EXEC_MS 10000 /* längsta väntan på systemctl */
#define PK_POWER_MENU_W_MM 80.0
#define PK_POWER_BTN_H_MM 14.0
#define PK_POWER_PAD_MM 4.0
/* Skalets slutstatus efter Starta om skalet: ren (SuccessExitStatus), Restart=always startar igen. */
#define PK_POWER_RESTART_STATUS 75

enum pk_power_choice {
	PK_POWER_SHELL,
	PK_POWER_REBOOT,
	PK_POWER_POWEROFF,
	PK_POWER_AUDIO,
	PK_POWER_LAB,
	PK_POWER_ROT,
	PK_POWER_CHIME,
	PK_POWER_GUARD,
	PK_POWER_CANCEL,
	PK_POWER_BUTTONS
};

/* Kör argv (argv[0] söks i PATH); slutstatus, -1 om det inte gick att köra eller vänta. */
typedef int (*pk_power_exec_fn)(void *data, char *const argv[]);
/* Avsluta skalet med status (main: loopen slutar, städning, exit). */
typedef void (*pk_power_quit_fn)(void *data, int status);

struct pk_audio;
struct pk_battery;
struct pk_sleep;
struct pk_ui;
struct pk_wl;
struct pk_app;
struct pk_font;

struct pk_power {
	struct pk_comp *comp;
	struct pk_display *disp;
	struct pk_wl *wl;   /* NULL = inga klienter att strypa */
	struct pk_app *app; /* apparna som stängs före omstart, NULL = inga */
	struct pk_audio *audio; /* Starta om ljudet; NULL = går inte (menyn stängs) */
	struct pk_sleep *sleep; /* skärmen av = allt sover utom ljudet; NULL = bara skärmen släcks */
	struct pk_orient *orient; /* rotationslåset och accelerometern; NULL = ingen rotation */
	struct pk_chime *chime;   /* notisljudet; NULL = inget */
	struct pk_battery *bat;   /* batteriskyddet; NULL = inget */
	uint64_t woke;          /* plattan vaknade då (suspend), 0 = inte nyss */
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_powerkey key;
	bool off;  /* skärmen ska vara av */
	bool menu; /* menyn visas */
	int chosen; /* PK_POWER_SHELL/REBOOT/POWEROFF: apparna stängs, sedan quit eller kommandot;
		     * PK_POWER_AUDIO: ljudet startas om; -1 = inget */
	bool ran;   /* quit eller kommandot har körts och gick bra: vänta på att systemd tar oss;
		     * för ljudet: omstarten pågår */
	bool hung;  /* ljudet startas om för att det hängt sig (notisen) */
	uint64_t close_end;
	struct pk_rect rect; /* menyn på skärmen */
	struct pk_rect btn[PK_POWER_BUTTONS]; /* i menyns koordinater */
	int text_px;
	int pressed; /* knappen menyns finger gick ned på, -1 = ingen */
	enum { PK_POWER_PASS, PK_POWER_DROP, PK_POWER_MENU } owner[PK_TOUCH_SLOTS];
	pk_power_exec_fn exec;
	void *exec_data;
	pk_power_quit_fn quit; /* NULL = går inte: menyn stängs som när kommandot går fel */
	void *quit_data;
	FILE *log;
};

/* Menyns yta (osynlig) mitt på skärmen; exec = pk_power_exec_default. -1 vid fel. */
int pk_power_init(struct pk_power *p, struct pk_ui *ui, struct pk_display *disp, struct pk_wl *wl,
		  struct pk_app *app, FILE *log);
/* Ett kort eller långt tryck (från knappen eller pkctl). */
void pk_power_action(struct pk_power *p, enum pk_power_action a, uint64_t now_us);
/* Som valet Starta om skalet i menyn (pkctl restart-shell): menyn visas med vad som händer. -1 om
 * ett val redan pågår. */
int pk_power_restart_shell(struct pk_power *p, uint64_t now_us);
/*
 * Starta om ljudet. MANUAL: som valet i menyn (pkctl restart-audio), skärmen tänds och menyn visar
 * vad som händer. NOTICE: ljudvakten såg ett häng; skärmen tänds inte, och menyn är en notis bara
 * om den redan är på. QUIET: ljudvaktens senare försök, ingen meny. -1 om ett val redan pågår
 * eller ljudet inte går att starta om.
 */
enum pk_power_audio_how { PK_POWER_AUDIO_MANUAL, PK_POWER_AUDIO_NOTICE, PK_POWER_AUDIO_QUIET };
int pk_power_restart_audio(struct pk_power *p, uint64_t now_us, enum pk_power_audio_how how);
/* Sömnens labbläge på eller av (pk_sleep_set_lab); visas menyn ritas växeln om. -1 om det inte
 * gick att spara (läget gäller ändå); -1 utan sömn. */
int pk_power_set_lab(struct pk_power *p, bool on, uint64_t now_us);
/* En händelse från knappens enhet. */
void pk_power_input(struct pk_power *p, const struct input_event *ev, uint64_t now_us);
/* Pekhändelse före allt annat: true om den inte ska vidare (menyn tog den, eller skärmen är av). */
bool pk_power_touch(struct pk_power *p, const struct pk_touch_event *ev, uint64_t now_us);
/*
 * Före varje poll: släcker skärmen när ingen flip är på väg, och kör kommandot när apparna gått.
 * false = skärmen är av: måla och flippa inte.
 */
bool pk_power_prepare(struct pk_power *p, uint64_t now_us);
/* Rotationen auto (-1) eller låst i läget lock (0..3), sparat (orient.h): skärmen vrids efter det
 * (pk_app_set_device_rot), och visas menyn ritas växeln om. -1 utan orient, eller om låset inte
 * gick att spara (det gäller ändå). */
int pk_power_set_rotation(struct pk_power *p, int lock, uint64_t now_us);
/* Notisljudet på eller av, sparat (chime.h); visas menyn ritas växeln om. -1 utan chime, eller om
 * det inte gick att spara (det gäller ändå). */
int pk_power_set_chime(struct pk_power *p, bool on);
/* Batteriskyddet 0 (av), 80 eller 90, sparat (battery.h); visas menyn ritas växeln om. -1 utan
 * batteri eller laddare att styra, eller om det inte gick att spara (det gäller ändå). */
int pk_power_set_guard(struct pk_power *p, int pct, uint64_t now_us);
/* Skärmen vriden: menyn mitt på skärmen med de nya måtten; är den öppen ritas den igen. -1 utan
 * minne. */
int pk_power_set_metrics(struct pk_power *p, const struct pk_metrics *m);
bool pk_power_screen_on(const struct pk_power *p);
/* När pk_power_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_power_deadline(const struct pk_power *p);
void pk_power_tick(struct pk_power *p, uint64_t now_us);

/* fork + exec med stderr (och stdout) till loggen (data, FILE *; NULL = stderr). */
int pk_power_exec_default(void *data, char *const argv[]);

/*
 * Öppna knappens enhet: path, eller (NULL) den första /dev/input/event* med KEY_POWER som inte är
 * samma enhet som någon fd i skip (pekskärmen, volymknapparna; -1 = ingen). Den tas ifrån alla
 * andra (pk_power_grab), så att logind inte stänger av plattan. -1 om ingen eller om den inte gick
 * att ta.
 */
int pk_power_open_input(const char *path, const int *skip, int nskip, FILE *log);
/* EVIOCGRAB på fd. Går det inte: en rad i loggen, fd:n stängs och -1 (knappen lämnas åt logind). */
int pk_power_grab(int fd, const char *path, FILE *log);
/* Läs allt på knappens fd (icke-blockerande). Efter SYN_DROPPED släpps knappen utan handling.
 * -1 om enheten försvann. */
int pk_power_read(struct pk_power *p, int fd, bool *dropped, uint64_t now_us);

#endif
