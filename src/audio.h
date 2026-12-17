/*
 * Ljudvakten: plattans ljudprocessor (SOF-DSP:n) kan hänga sig mitt i uppspelning. Kortets pcm
 * står då som RUNNING i /proc/asound/cardN/pcmXp/subY/status, men hw_ptr rör sig inte (en ton
 * loopar ur högtalaren och volymen verkar inte). Det som hjälper är att ladda om drivrutinen.
 *
 * Upptäcka: status-filerna läses var PK_AUDIO_POLL_MS medan någon pcm spelar (RUNNING), och var
 * PK_AUDIO_IDLE_MS medan någon är öppen utan att spela. Att en öppnas syns som IN_OPEN på /dev/snd/pcmCxDyp (inotify på katalogen, pk_audio_watch); utan inotify
 * läses de var PK_AUDIO_IDLE_MS även i vila. Står en pcm RUNNING med samma hw_ptr i mer än
 * PK_AUDIO_HANG_MS har ljudet hängt sig: en rad i loggen och ops->hung (main: strömmenyn visar
 * en notis och startar om ljudet).
 *
 * Tak och backoff: en omstart har misslyckats om ett steg gick fel eller om ljudet hänger sig
 * igen innan något spelat (hw_ptr rört sig) efter den. Efter ett misslyckande görs nästa
 * automatiska omstart tidigast efter PK_AUDIO_BACKOFF1_MS, efter två PK_AUDIO_BACKOFF2_MS, och
 * efter PK_AUDIO_AUTO_MAX i rad ingen automatisk omstart alls, förrän något spelat igen eller
 * ljudet startats om för hand (meny, pkctl), som också nollställer räkningen. Notisen och den
 * utförliga loggraden bara vid första försöket.
 *
 * Starta om (pk_audio_restart), steg för steg i loopen, utan att blockera:
 *   1. mixer_close (skalet släpper sin control-fd) och release (pkspelare släpper ljudkortet);
 *   2. holders: de som fortfarande håller kortets pcm och som får dödas (appar som skalet
 *      startat och pkspelare, aldrig skalet själv) får SIGTERM, efter PK_AUDIO_TERM_MS SIGKILL.
 *      /proc skannas en gång när omstarten börjar och en gång per signal; däremellan följs bara de
 *      kända pid:arna (alive). De som fick SIGTERM och lever får SIGKILL även om skanningen inte
 *      tar med dem längre (appens första process dog, skalet glömde appens session);
 *   3. SOF: modprobe -r MODUL, sedan modprobe MODUL (barnprocesser, spawn; slutet kommer via
 *      pk_audio_child från mains SIGCHLD). MODUL är ljudprocessorns drivrutin: --audio-module,
 *      annars härledd ur sysfs (pk_audio_find_module), annars PK_AUDIO_MODULE.
 *      SST (snd_intel_sst_acpi går inte att ladda ur: läckt modulreferens; pk_audio_find_sst):
 *      modprobe -r maskindrivrutinen, ljudprocessorns enhet (80860F28:00) skrivs till sin
 *      drivrutins unbind och sedan bind (barnprocesser, write), modprobe maskindrivrutinen;
 *   4. vänta på kortet (card_ready), högst PK_AUDIO_CARD_MS;
 *   5. alsactl restore, sedan mixer_open. Går mixern inte att öppna (kortet kom inte tillbaka)
 *      försöker vakten igen var PK_AUDIO_MIXER_RETRY_MS, och direkt när en pcm öppnas.
 * Går ett steg fel loggas det och nästa tas ändå: mixern ska alltid öppnas igen på slutet.
 * Ingen klocka här inne: tiderna kommer utifrån; main väcker pk_audio_tick vid pk_audio_deadline.
 */
#ifndef PK_AUDIO_H
#define PK_AUDIO_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define PK_AUDIO_MODULE "snd_sof_acpi_intel_byt" /* om inget annat går att få fram */
#define PK_AUDIO_MODULE_MAX 64
#define PK_AUDIO_DEV_MAX 64
#define PK_AUDIO_MODPROBE_PATH "/usr/sbin/modprobe" /* finns de inte där: namnet i PATH */
#define PK_AUDIO_ALSACTL_PATH "/usr/sbin/alsactl"
#define PK_AUDIO_SND_DIR "/dev/snd"
#define PK_AUDIO_POLL_MS 1000
#define PK_AUDIO_IDLE_MS 5000 /* utan inotify */
#define PK_AUDIO_HANG_MS 2000
#define PK_AUDIO_RELEASE_MS 500 /* pkspelare får släppa själv innan den dödas */
#define PK_AUDIO_TERM_MS 1000
#define PK_AUDIO_KILL_MS 1000
#define PK_AUDIO_STEP_MS 100 /* hur ofta det ses efter om de har gått */
#define PK_AUDIO_EXEC_MS 15000 /* längsta väntan på modprobe och alsactl */
#define PK_AUDIO_CARD_MS 10000
#define PK_AUDIO_CARD_STEP_MS 200
#define PK_AUDIO_BACKOFF1_MS 30000
#define PK_AUDIO_BACKOFF2_MS 120000
#define PK_AUDIO_AUTO_MAX 3 /* misslyckade omstarter i rad: sedan ingen automatik */
#define PK_AUDIO_MIXER_RETRY_MS 30000 /* mixern gick inte att öppna efter omstarten: försök igen */
#define PK_AUDIO_PCMS 8
#define PK_AUDIO_HELD 16 /* hållare som följs under omstarten */
#define PK_AUDIO_PATH_MAX 128

enum pk_audio_pcm_state { PK_PCM_CLOSED, PK_PCM_OPEN, PK_PCM_RUNNING };

enum pk_audio_step {
	PK_AUDIO_IDLE,
	PK_AUDIO_RELEASE,
	PK_AUDIO_TERM,
	PK_AUDIO_KILL,
	PK_AUDIO_RMMOD,
	PK_AUDIO_UNBIND,
	PK_AUDIO_BIND,
	PK_AUDIO_MODPROBE,
	PK_AUDIO_CARD,
	PK_AUDIO_RESTORE,
};

/* En process som håller ljudkortet; pgrp > 0 = den hör till en app (appens session): signalen går
 * till dess processgrupp (som kan vara en annan än appens) och till pid:en själv. */
struct pk_audio_holder {
	pid_t pid, pgrp;
};

struct pk_audio_ops {
	void (*mixer_close)(void *data);
	/* Mixern igen (kortet söks på nytt via sitt id). false = gick inte: nytt försök senare. */
	bool (*mixer_open)(void *data);
	void (*release)(void *data);
	/* De som håller ljudkortet och får dödas (en skanning av /proc): högst max i out, antalet. */
	int (*holders)(void *data, struct pk_audio_holder *out, int max);
	/* sig till en av dem. */
	void (*signal)(void *data, const struct pk_audio_holder *h, int sig);
	/* Lever processen? (Mellan skanningarna följs bara de kända pid:arna.) */
	bool (*alive)(void *data, pid_t pid);
	/* Starta argv (argv[0] söks i PATH) utan att vänta: pid, -1 vid fel. */
	pid_t (*spawn)(void *data, char *const argv[]);
	/* Skriv text till path (sysfs) i en barnprocess, utan att vänta: pid, -1 vid fel. */
	pid_t (*write)(void *data, const char *path, const char *text);
	bool (*card_ready)(void *data);
	/* Hänget upptäckt, och en automatisk omstart får göras (inte medan en omstart pågår, inte
	 * under backoff). first: det första försöket i rad (notisen visas bara då). */
	void (*hung)(void *data, uint64_t now_us, bool first);
};

struct pk_audio_pcm {
	char path[PK_AUDIO_PATH_MAX];
	enum pk_audio_pcm_state state;
	unsigned long hw;
	uint64_t since; /* RUNNING med samma hw_ptr sedan dess */
	bool params;    /* hw_params loggade (verbose) sedan den öppnades */
};

struct pk_audio {
	const struct pk_audio_ops *ops;
	void *data;
	FILE *log;
	bool verbose; /* logga varje öppnad pcm:s hw_params (format, rate, period, buffert) en gång */
	char glob[PK_AUDIO_PATH_MAX]; /* status-filerna; "" = ingen vakt (inget kort) */
	char module[PK_AUDIO_MODULE_MAX]; /* laddas om med modprobe; PK_AUDIO_MODULE från början, "" = ingen */
	char dsp_dev[PK_AUDIO_DEV_MAX];   /* SST: ljudprocessorns enhet till unbind/bind, "" = SOF (modprobe) */
	char dsp_drv[PK_AUDIO_PATH_MAX];  /* dess drivrutin i sysfs (/sys/bus/platform/drivers/…) */
	int ifd;      /* inotify på /dev/snd, -1 = ingen: läs var PK_AUDIO_IDLE_MS */
	bool watching; /* katalogen bevakas; försvann den (IN_IGNORED) läggs bevakningen tillbaka vid
			* varje läsning, och under tiden läses det som utan inotify */
	char snd_dir[PK_AUDIO_PATH_MAX];
	bool active;  /* någon pcm var öppen vid senaste läsningen, eller har öppnats sedan */
	uint64_t next_read;
	struct pk_audio_pcm pcm[PK_AUDIO_PCMS];
	int npcm;
	enum pk_audio_step step;
	uint64_t step_end; /* stegets sista tid */
	uint64_t wake;     /* nästa koll i steget */
	pid_t child;       /* modprobe/alsactl som körs, 0 = ingen */
	struct pk_audio_holder held[PK_AUDIO_HELD]; /* från stegets skanning; de som lever */
	int nheld;
	int failed;        /* steg som gick fel i den här omstarten */
	int fails;          /* misslyckade omstarter i rad */
	bool unproven;      /* omstarten gick, men inget har spelat efter den än */
	bool auto_off;      /* PK_AUDIO_AUTO_MAX misslyckade: ingen automatik */
	uint64_t auto_after; /* backoff: ingen automatisk omstart före */
	bool in_hung;       /* ops->hung körs: omstarten är automatisk */
	uint64_t mixer_retry; /* mixern öppnas igen då (eller när en pcm öppnas), 0 = den är öppen */
};

/* Ingen vakt än (pk_audio_set_card) och ingen inotify (pk_audio_watch). */
void pk_audio_init(struct pk_audio *a, const struct pk_audio_ops *ops, void *data, FILE *log);
void pk_audio_finish(struct pk_audio *a);
/* Kortets katalog i /proc/asound (t.ex. /proc/asound/card0), NULL = ingen vakt. Läses direkt. */
void pk_audio_set_card(struct pk_audio *a, const char *dir, uint64_t now_us);
/* inotify på dir (PK_AUDIO_SND_DIR): fd:n till loopen med pk_audio_inotify, -1 vid fel. */
int pk_audio_watch(struct pk_audio *a, const char *dir);
/* inotify-fd:n är läsbar: en pcm för uppspelning som öppnas väcker läsningen. Försvinner
 * katalogen (IN_IGNORED) eller svämmar kön över (IN_Q_OVERFLOW) läses status-filerna direkt. */
void pk_audio_inotify(struct pk_audio *a, uint64_t now_us);

/*
 * Ljudprocessorns modul för kortet i sys (t.ex. /sys/class/sound/card0): kortets enhet är
 * maskindrivrutinens (bytcr_rt5640), och den registreras av ljudprocessorns drivrutin med
 * processorn som förälder. Förälderns driver/module (snd_sof_acpi_intel_byt eller
 * snd_intel_sst_acpi), annars enhetens egen; bara moduler som börjar med snd_sof_ eller
 * snd_intel_sst godtas (inget orelaterat, som snd_usb_audio, laddas ur). 0 och namnet i out, -1
 * om ingen sådan modul syns (inbyggd drivrutin, annan drivrutin, inget kort).
 */
int pk_audio_find_module(const char *sys, char *out, size_t size);
/*
 * SST: kortets förälder (ljudprocessorn) har en drivrutin i en modul som börjar med snd_intel_sst.
 * Då 0 med enhetens namn i dev (80860F28:00), drivrutinens katalog i drv (realpath av
 * förälderns driver, t.ex. /sys/bus/platform/drivers/intel_sst_acpi) och maskindrivrutinens
 * modul i machine (kortets enhets egen, bara snd_soc_*; "" om den inte syns). Annars -1.
 */
int pk_audio_find_sst(const char *sys, char *dev, size_t dev_size, char *drv, size_t drv_size, char *machine,
		      size_t machine_size);

/* Tolka en status-fil: 'closed', annars state: och hw_ptr (*hw, 0 om raden saknas). */
enum pk_audio_pcm_state pk_audio_parse_status(const char *text, unsigned long *hw);

/* Starta om ljudet. -1 om en omstart redan pågår. */
int pk_audio_restart(struct pk_audio *a, uint64_t now_us);
bool pk_audio_busy(const struct pk_audio *a);
/* Ett barn har avslutats (SIGCHLD). true om det var omstartens. */
bool pk_audio_child(struct pk_audio *a, pid_t pid, int status, uint64_t now_us);
/* Någon pcm stod RUNNING vid senaste läsningen. */
bool pk_audio_playing(const struct pk_audio *a);
/* När pk_audio_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_audio_deadline(const struct pk_audio *a);
void pk_audio_tick(struct pk_audio *a, uint64_t now_us);

/*
 * Leta i proc (/proc) efter processer med en fd mot kortets pcm (/dev/snd/pcmC<card>D…; card -1 =
 * alla kort). Får dödas: de vars session är en av apps (skalets appar, setsid) och de som heter
 * pkspelare och kör som player_uid (appanvändaren; (uid_t)-1 = vem som helst); aldrig self.
 * Övriga loggas med skälet (log NULL = inte). Antalet som får dödas, högst max i out.
 */
int pk_audio_holders(const char *proc, pid_t self, int card, uid_t player_uid, const pid_t *apps, int napps,
		     struct pk_audio_holder *out, int max, FILE *log);
/* fork + exec utan shell, stdout och stderr som skalets fd 2. pid, -1 vid fel. */
pid_t pk_audio_spawn(char *const argv[], FILE *log);
/* fork, och barnet skriver text till path: status 0, 1 vid fel (orsaken på fd 2). pid, -1 vid fel. */
pid_t pk_audio_write(const char *path, const char *text, FILE *log);

#endif
