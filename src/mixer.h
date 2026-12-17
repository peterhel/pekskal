/*
 * Mixern utan libasound: /dev/snd/controlC<N> direkt med ioctl ur sound/asound.h. Bara det skalet
 * behöver: Master-volymen (gemensam för högtalare och hörlurar) och switcharna för högtalare och
 * hörlurar. ioctl går via en funktionspekare, så att testerna kan köra mot ett falskt kort; fd:n
 * läses bara med read() (händelser), och det går lika bra med en socketpair.
 *
 * Master är det första som finns av: --master NAMN, '… Master Playback Volume' (SOF:s, eller
 * softvol i asound.conf), kodekens 'Speaker Playback Volume' och 'HP Playback Volume', SST:s
 * 'codec_out0 Gain 0 Volume'. Läggs ett element till senare (softvol skapas när en klient öppnar
 * default första gången) och det är en bättre Master byts den.
 *
 * Volym i procent: har Master en dB-skala (TLV) mappas procenten över fönstret −60..0 dB (det av
 * det som elementet har) som i alsamixer, linjärt i dB om fönstret är högst 24 dB, annars kubiskt i
 * amplitud; 0 % är min (tyst) och 100 % är 0 dB, aldrig förstärkning över det (SST:s +36 dB
 * distorderar). Utan dB-skala linjärt mot min..max.
 */
#ifndef PK_MIXER_H
#define PK_MIXER_H

#include <stdbool.h>
#include <stdio.h>

#define PK_MIXER_CARD_ID "rt5640"
/* Slutet av namnet: på plattan heter den 'PGA1.0 1 Master Playback Volume'. */
#define PK_MIXER_MASTER "Master Playback Volume"
#define PK_MIXER_SST_GAIN "codec_out0 Gain 0 Volume"
#define PK_MIXER_LINEAR_DB 2400 /* hundradels dB */
#define PK_MIXER_TOP_DB 0       /* 100 % */
#define PK_MIXER_FLOOR_DB -6000 /* 1 % ungefär */

enum pk_mixer_sw { PK_MIX_SPK, PK_MIX_SPK_CH, PK_MIX_HP, PK_MIX_HP_CH, PK_MIX_SW_COUNT };

enum pk_mixer_db { PK_DB_NONE, PK_DB_SCALE, PK_DB_MINMAX };

struct pk_mixer_elem {
	unsigned numid; /* 0 = finns inte */
	unsigned count; /* antal kanaler */
	long min, max;
	/* dB i hundradelar: PK_DB_SCALE min + steg per värde, PK_DB_MINMAX min och max. */
	enum pk_mixer_db db;
	int db_min, db_step, db_max;
};

typedef int (*pk_mixer_ioctl)(void *ctx, unsigned long req, void *arg);

struct pk_mixer {
	int fd; /* -1 = ingen mixer */
	int card; /* kortets nummer (controlC<card>), -1 = okänt */
	pk_mixer_ioctl ioctl;
	void *ctx;
	struct pk_mixer_elem master, sw[PK_MIX_SW_COUNT];
	long raw; /* Masters senast lästa eller skrivna värde (kanal 0) */
	const char *want; /* --master, NULL = bara listan */
	int rank;         /* Masters plats: 0 = --master, 1 = '… Master Playback Volume', … */
	FILE *log;
	bool verbose; /* logga element och varför dB-skalan saknas */
};

/* Procent 0..100 för Master-värdet raw, och tillbaka. Över 0 % ger alltid mer än min. */
int pk_mixer_to_pct(const struct pk_mixer_elem *e, long raw);
long pk_mixer_from_pct(const struct pk_mixer_elem *e, int pct);
/* Värdet för 100 %: max, eller det sista som inte är över PK_MIXER_TOP_DB. */
long pk_mixer_top(const struct pk_mixer_elem *e);
/* Värdet raw i hundradels dB; false om elementet saknar dB-skala. */
bool pk_mixer_db(const struct pk_mixer_elem *e, long raw, int *cdb);
/* Läs dB-skalan ur TLV-data (typ, längd, värden; en container letas igenom). */
void pk_mixer_parse_tlv(struct pk_mixer_elem *e, const unsigned *tlv, unsigned bytes);

/*
 * Leta upp elementen på en öppen control-fd, läs Master, prenumerera på händelser. fn NULL =
 * vanlig ioctl på fd. master: --master (NULL = bara listan). verbose: logga alla elementnamn. -1
 * om Master saknas.
 */
int pk_mixer_attach(struct pk_mixer *mx, int fd, pk_mixer_ioctl fn, void *ctx, const char *master, bool verbose,
		    FILE *log);
/* Kortet med id card_id bland ids (NULL = inget kort där): det som heter exakt så (*exact), annars
 * det första med card_id som delsträng (SST:s 'bytcrrt5640' innan udev döpt om det); -1 = inget. */
int pk_mixer_pick(const char *const ids[], int n, const char *card_id, bool *exact);
/* Kortet med id card_id (som pk_mixer_pick) bland /dev/snd/controlC*: dess nummer, -1 om det inte
 * finns. */
int pk_mixer_find(const char *card_id, bool verbose, FILE *log);
/* Leta kortet som pk_mixer_find och öppna dess control-fd. -1 vid fel. */
int pk_mixer_open(struct pk_mixer *mx, const char *card_id, const char *master, bool verbose, FILE *log);
void pk_mixer_close(struct pk_mixer *mx);

/* Sätt Master (alla kanaler). -1 vid fel. */
int pk_mixer_set_master(struct pk_mixer *mx, long raw);
/* Sätt en switch (alla kanaler); finns den inte händer inget. */
int pk_mixer_set_switch(struct pk_mixer *mx, enum pk_mixer_sw sw, bool on);
/* Läs händelserna på fd:n. true om Master ändrats sedan sist (mx->raw är det nya värdet), eller
 * bytts mot en bättre som lagts till. */
bool pk_mixer_dispatch(struct pk_mixer *mx);

#endif
