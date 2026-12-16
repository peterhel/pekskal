/*
 * Volymen i skalet: mixern, volymknapparna, hörlursuttaget, listen och hemmets volymfält ihop.
 * - knapparna stegar PK_VOL_STEP procent (upprepning vid håll, pk_volkeys); ned till 0 eller båda
 *   samtidigt = tyst, Master på min. Med båda gäller nivån från före den första knappens steg.
 *   Upp (eller listen) tar tillbaka nivån från före tyst;
 * - varje ändring härifrån visar listen; tryck och drag på listen ändrar volymen;
 * - ändrar någon annan Master följer listen och fältet med, utan att listen visas;
 * - hörlurar in: högtalaren av, hörlurarna på; ut: tvärtom. Master är gemensam;
 * - nivån sparas inte här (alsactl sköter det), startnivån läses ur mixern.
 * Utan mixer gör volymen ingenting och hemmet har inget volymfält.
 */
#ifndef PK_VOLUME_H
#define PK_VOLUME_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <linux/input.h>

#include "mixer.h"
#include "ui_shell.h"
#include "ui_vol.h"
#include "volkeys.h"

#define PK_VOL_STEP 6

struct pk_volume {
	struct pk_mixer mx; /* mx.fd < 0 = ingen mixer */
	struct pk_volkeys keys;
	struct pk_volbar bar;
	struct pk_home *home;
	int pct;    /* nivån; medan det är tyst den som kommer tillbaka (0 = ett steg) */
	bool muted;
	int undo_pct; /* nivån före den senaste knappens första steg */
	int jack;   /* -1 okänt, 0 ute, 1 inne */
	FILE *log;
};

/* Listen under hemmets textrad och hemmets volymfält; ingen mixer än. -1 vid fel. */
int pk_volume_init(struct pk_volume *v, struct pk_ui *ui, FILE *log);
/* v->mx är öppnad: läs startnivån och visa volymfältet. */
void pk_volume_start(struct pk_volume *v);
void pk_volume_finish(struct pk_volume *v);
bool pk_volume_active(const struct pk_volume *v);

/* En händelse från knapparna eller uttaget (EV_KEY volym, EV_SW SW_HEADPHONE_INSERT). */
void pk_volume_input(struct pk_volume *v, const struct input_event *ev, uint64_t now_us);
/* Hörlurarna in eller ut (också startläget). */
void pk_volume_jack(struct pk_volume *v, bool in);
/* Pekhändelse före allt annat: true om listen tog den. */
bool pk_volume_touch(struct pk_volume *v, const struct pk_touch_event *ev, uint64_t now_us);
/* Sätt nivån (0 = tyst, över 100 blir 100) och visa listen, som ett drag på den. -1 utan mixer. */
int pk_volume_set(struct pk_volume *v, int pct, uint64_t now_us);
/* Visa listen med nuvarande nivå (volymfältet på hemmet). */
void pk_volume_show(struct pk_volume *v, uint64_t now_us);
/* Mixerns fd är läsbar. */
void pk_volume_mixer(struct pk_volume *v);
/* När pk_volume_tick ska köras härnäst, 0 = aldrig (inget väntar: ingen väckning). */
uint64_t pk_volume_deadline(const struct pk_volume *v);
void pk_volume_tick(struct pk_volume *v, uint64_t now_us);

/*
 * Öppna evdev-enheten path, eller (path NULL) den första /dev/input/event* som kan ge type/code
 * (EVIOCGBIT), t.ex. EV_KEY/KEY_VOLUMEUP eller EV_SW/SW_HEADPHONE_INSERT. -1 om ingen.
 */
int pk_volume_open_input(const char *path, unsigned type, unsigned code, FILE *log);
/* Samma, men enheter som är samma som någon av fd:erna i skip (-1 = ingen) hoppas över. */
int pk_input_open(const char *path, unsigned type, unsigned code, const int *skip, int nskip, FILE *log);
/* Uttagets läge nu (EVIOCGSW): 1 inne, 0 ute, -1 okänt. */
int pk_volume_jack_state(int fd);
/*
 * Läs allt på en evdev-fd (icke-blockerande) och mata pk_volume_input. *dropped hör till fd:n:
 * efter SYN_DROPPED slängs allt till nästa SYN_REPORT, sedan läses knapparna (EVIOCGKEY) och
 * uttaget (EVIOCGSW) om; går knapparna inte att läsa räknas de som släppta. -1 om enheten försvann.
 */
int pk_volume_read(struct pk_volume *v, int fd, bool *dropped, uint64_t now_us);
/* Knapparnas enhet är borta: släpp knapparna så att ingen upprepning hänger kvar. */
void pk_volume_keys_lost(struct pk_volume *v, uint64_t now_us);

#endif
