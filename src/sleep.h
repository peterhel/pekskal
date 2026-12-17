/*
 * Skärmen av = allt sover utom ljudet (power.c anropar pk_sleep_screen när skärmen släcks och tänds):
 * - apparna fryses (ops->freeze: wl_app.h, cgroup.h) och tinas när skärmen tänds;
 * - CPU:ns governor blir gov (powersave) i alla policyer under cpufreq
 *   (/sys/devices/system/cpu/cpufreq/policy*), och de gamla skrivs tillbaka när skärmen tänds och
 *   vid avslut. De gamla står också i state (en fil i /run), så att ett skal som dött med skärmen
 *   av inte lämnar plattan i powersave: nästa skal läser filen vid start och skriver tillbaka;
 * - pekskärmen stängs av i kärnan ('1' till inhibit, inputN/inhibited) och på igen;
 * - har ingen pcm spelat (ops->playing, pk_sleep_audio) på suspend_ms med skärmen av: suspend
 *   (ops->suspend: 'freeze' till /sys/power/state, s2idle; skrivningen återvänder efter
 *   väckningen). pk_sleep_tick säger då att plattan har vaknat, och power.c tänder skärmen som
 *   vid ett kort tryck. Spelar något blir det ingen suspend; gick suspend inte räknas tiden om.
 *   Håller något annat plattan vaken (ops->hold, main: en SSH-session, pk_sleep_ssh_sessions,
 *   eller en app med '|vaken' som kör, pk_app_awake)
 *   blir det ingen suspend heller: tiden räknas om, och pkctl sleep-state visar varför.
 * - labbläget (lab): aldrig suspend, så att plattan går att nå över SSH även när ingen session är
 *   öppen; allt annat sover som vanligt. Läget sparas i lab_path ('på' eller 'av'), och en
 *   saknad fil betyder på (pk_sleep_lab_load).
 * Ingen klocka här inne: tiderna kommer utifrån; power.c väcker pk_sleep_tick vid pk_sleep_deadline.
 */
#ifndef PK_SLEEP_H
#define PK_SLEEP_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define PK_SLEEP_CPUFREQ "/sys/devices/system/cpu/cpufreq"
#define PK_SLEEP_GOVERNOR "powersave"
#define PK_SLEEP_STATE "/run/pekskal-governor" /* de gamla governorerna medan skärmen är av */
#define PK_SLEEP_POWER_STATE "/sys/power/state"
#define PK_SLEEP_LAB "/var/lib/pekskal/labblage" /* labbläget, överlever omstart */
#define PK_SLEEP_SUSPEND_MS 120000
#define PK_SLEEP_WAKE_IGNORE_MS 1500 /* knapptrycket som väckte plattan släcker inte skärmen igen */
#define PK_SLEEP_POLICIES 16
#define PK_SLEEP_GOV_MAX 32
#define PK_SLEEP_PATH_MAX 256
#define PK_SLEEP_HELD_MAX 80

struct pk_sleep_ops {
	void (*freeze)(void *data, bool frozen);
	bool (*playing)(void *data); /* någon pcm spelar (eller ljudet startas om) */
	int (*suspend)(void *data);  /* 0 = plattan sov och har vaknat, -1 = gick inte */
	/* Varför plattan ska hållas vaken (t.ex. "ssh" eller "app Telefon"), NULL = inget; NULL-pekare
	 * = aldrig. Loggas när skälet byts. */
	const char *(*hold)(void *data);
};

struct pk_sleep {
	const struct pk_sleep_ops *ops;
	void *data;
	FILE *log;
	char cpufreq[PK_SLEEP_PATH_MAX]; /* "" = rör inte governor */
	char gov[PK_SLEEP_GOV_MAX];      /* med skärmen av */
	char state[PK_SLEEP_PATH_MAX];   /* "" = sparas inte */
	char inhibit[PK_SLEEP_PATH_MAX]; /* pekskärmens inhibited, "" = ingen */
	char lab_path[PK_SLEEP_PATH_MAX]; /* labbläget sparas här, "" = sparas inte */
	bool lab;                        /* labbläge: aldrig suspend */
	uint64_t suspend_ms;             /* 0 = aldrig */
	bool off;
	int npol; /* governorer som har bytts och ska tillbaka */
	int pol[PK_SLEEP_POLICIES];
	char prev[PK_SLEEP_POLICIES][PK_SLEEP_GOV_MAX];
	uint64_t quiet_since; /* skärmen av och inget spelar sedan dess, 0 = spelar eller skärmen på */
	int suspends;         /* sedan start */
	char held[PK_SLEEP_HELD_MAX]; /* senaste skälet att inte göra suspend (loggat), "" = inget */
};

/* cpufreq, state och lab_path tomma, gov PK_SLEEP_GOVERNOR, suspend efter PK_SLEEP_SUSPEND_MS,
 * labbläget av. */
void pk_sleep_init(struct pk_sleep *s, const struct pk_sleep_ops *ops, void *data, FILE *log);
/* Efter ett tidigare skal som kan ha dött med skärmen av: pekskärmen på, och finns state skrivs
 * governorerna i den tillbaka och den tas bort. Antalet återställda governorer. */
int pk_sleep_recover(struct pk_sleep *s);
/* Labbläget från lab_path: 'av' = av, annars (också ingen fil) på. */
void pk_sleep_lab_load(struct pk_sleep *s);
/* Labbläget på eller av, sparat i lab_path (katalogen skapas). Stängs det av med skärmen av
 * räknas tystnaden från now_us. -1 om det inte gick att spara (läget gäller ändå). */
int pk_sleep_set_lab(struct pk_sleep *s, bool on, uint64_t now_us);
/* Skärmen släcks eller tänds. */
void pk_sleep_screen(struct pk_sleep *s, bool on, uint64_t now_us);
/* Ljudvakten har läst pcm:erna (main efter pk_audio_tick): spelar något eller inte. */
void pk_sleep_audio(struct pk_sleep *s, bool playing, uint64_t now_us);
/* När pk_sleep_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_sleep_deadline(const struct pk_sleep *s);
/* true = plattan har sovit och vaknat (tänd skärmen). */
bool pk_sleep_tick(struct pk_sleep *s, uint64_t now_us);
/* Vid avslut: governorerna tillbaka, pekskärmen på (apparna tinas av pk_cg_finish). */
void pk_sleep_finish(struct pk_sleep *s);
/* 'governor=… suspend=…' för pkctl sleep-state. */
void pk_sleep_describe(const struct pk_sleep *s, uint64_t now_us, char *out, size_t size);

/* SSH-sessioner i proc (/proc): processer som heter sshd-session (OpenSSH 9.8 och senare), eller
 * sshd med kommandoraden 'sshd: …@…' (en inloggad användares process i äldre). Antalet. */
int pk_sleep_ssh_sessions(const char *proc);
/* Sökvägen till rel under en evdev-enhets sysfs-katalog (/sys/dev/char/M:m/rel). -1 vid fel. */
int pk_sleep_input_sysfs(int fd, const char *rel, char *out, size_t size);
/* Knappens enhet ska kunna väcka plattan: path (power/wakeup) 'enabled', skrivs om den är
 * 'disabled'. Loggas. 0 om den kan väcka. */
int pk_sleep_wakeup(const char *path, FILE *log);
/* 'freeze' till path (/sys/power/state): återvänder när plattan vaknat. 0, -1 vid fel. */
int pk_sleep_suspend_default(const char *path, FILE *log);

#endif
