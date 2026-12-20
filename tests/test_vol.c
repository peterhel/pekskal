/*
 * Värdtester för volymen: procent mot Master-värden och dB, mixern mot ett falskt kort (ioctl via
 * funktionspekare, händelser genom en socketpair). Ljudvakten mot falska status-filer, en falsk
 * /dev/snd och en falsk /proc, och omstarten med falska steg. Värdens /dev/snd rörs aldrig.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/input.h>
#include <sound/asound.h>
#include <sound/tlv.h>

#include "audio.h"
#include "battery.h"
#include "display.h"
#include "metakey.h"
#include "mixer.h"
#include "ui_shell.h"
#include "ui_vol.h"
#include "ui_wifi.h"
#include "volkeys.h"
#include "volume.h"
#include "wifi.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

#define CHECK_EQ(a, b)                                                                     \
	do {                                                                               \
		long long _a = (a), _b = (b);                                              \
		checks++;                                                                  \
		if (_a != _b) {                                                            \
			failed++;                                                          \
			fprintf(stderr, "%s:%d: FEL: %s = %lld, väntade %lld\n", __FILE__, \
				__LINE__, #a, _a, _b);                                     \
		}                                                                          \
	} while (0)

/* ---- Procent och dB ---- */

static void test_pct_linear(void)
{
	struct pk_mixer_elem e = { .numid = 1, .min = 0, .max = 63 };
	CHECK_EQ(pk_mixer_to_pct(&e, 0), 0);
	CHECK_EQ(pk_mixer_to_pct(&e, 63), 100);
	CHECK_EQ(pk_mixer_to_pct(&e, 1), 2);
	CHECK_EQ(pk_mixer_to_pct(&e, 62), 98);
	CHECK_EQ(pk_mixer_from_pct(&e, 0), 0);
	CHECK_EQ(pk_mixer_from_pct(&e, 100), 63);
	CHECK_EQ(pk_mixer_from_pct(&e, 50), 32);
	CHECK_EQ(pk_mixer_from_pct(&e, 1), 1); /* över 0 % är aldrig tyst */
	for (long r = 0; r <= 63; r++)
		CHECK_EQ(pk_mixer_from_pct(&e, pk_mixer_to_pct(&e, r)), r);
	/* Grovt element: mellan ändarna aldrig 0 eller 100. */
	struct pk_mixer_elem g = { .numid = 1, .min = 0, .max = 1000 };
	CHECK_EQ(pk_mixer_to_pct(&g, 1), 1);
	CHECK_EQ(pk_mixer_to_pct(&g, 999), 99);
	struct pk_mixer_elem off = { .numid = 1, .min = -10, .max = 10 };
	CHECK_EQ(pk_mixer_to_pct(&off, 0), 50);
	CHECK_EQ(pk_mixer_from_pct(&off, 50), 0);
	CHECK_EQ(pk_mixer_from_pct(&off, -5), -10);
	CHECK_EQ(pk_mixer_from_pct(&off, 120), 10);
}

static void test_pct_db(void)
{
	/* Som SOF:s volym: -90 dB i steg om 0,5 dB, tyst vid min, 0..180. */
	unsigned tlv[] = { SNDRV_CTL_TLVT_DB_SCALE, 8, (unsigned)-9000, 50 | SNDRV_CTL_TLVD_DB_SCALE_MUTE };
	struct pk_mixer_elem e = { .numid = 1, .min = 0, .max = 180 };
	pk_mixer_parse_tlv(&e, tlv, sizeof(tlv));
	CHECK_EQ(e.db, PK_DB_SCALE);
	CHECK_EQ(e.db_min, -9000);
	CHECK_EQ(e.db_step, 50);
	int cdb;
	CHECK(pk_mixer_db(&e, 180, &cdb) && cdb == 0);
	CHECK(pk_mixer_db(&e, 0, &cdb) && cdb == -9000);
	/* Fönstret är -60..0 dB, mer än 24: kubiskt, så att 50 % blir omkring -15,5 dB och inte -30. */
	long r50 = pk_mixer_from_pct(&e, 50);
	CHECK(pk_mixer_db(&e, r50, &cdb));
	CHECK(cdb > -1650 && cdb < -1450);
	/* 1 % är omkring -60 dB, inte -90; det under är 1 % tillbaka. */
	CHECK(pk_mixer_db(&e, pk_mixer_from_pct(&e, 1), &cdb));
	CHECK(cdb > -6000 && cdb < -5500);
	CHECK_EQ(pk_mixer_to_pct(&e, 1), 1);
	CHECK(abs(pk_mixer_to_pct(&e, r50) - 50) <= 1); /* steg om 0,5 dB */
	CHECK_EQ(pk_mixer_from_pct(&e, 0), 0);
	CHECK_EQ(pk_mixer_from_pct(&e, 100), 180);
	CHECK(pk_mixer_from_pct(&e, 6) > 0);
	/* Stigande, och tillbaka inom en procent för varje steg om 6. */
	long prev = -1;
	for (int p = 0; p <= 100; p++) {
		long r = pk_mixer_from_pct(&e, p);
		CHECK(r >= prev);
		prev = r;
	}
	for (int p = 0; p <= 100; p += 6) {
		int back = pk_mixer_to_pct(&e, pk_mixer_from_pct(&e, p));
		CHECK(back >= p - 1 && back <= p + 1);
	}

	/* Litet omfång (≤ 24 dB): linjärt i dB. MINMAX i en container. */
	unsigned c[] = { SNDRV_CTL_TLVT_CONTAINER, 16, SNDRV_CTL_TLVT_DB_MINMAX, 8, (unsigned)-2000, 0 };
	struct pk_mixer_elem m = { .numid = 1, .min = 0, .max = 20 };
	pk_mixer_parse_tlv(&m, c, sizeof(c));
	CHECK_EQ(m.db, PK_DB_MINMAX);
	CHECK_EQ(m.db_max, 0);
	CHECK_EQ(pk_mixer_to_pct(&m, 10), 50);
	CHECK_EQ(pk_mixer_from_pct(&m, 25), 5);
	CHECK(pk_mixer_db(&m, 5, &cdb) && cdb == -1500);

	/* Okänd TLV (DB_RANGE): ingen dB-skala, linjärt. */
	unsigned rng[] = { SNDRV_CTL_TLVT_DB_RANGE, 8, 0, 0 };
	struct pk_mixer_elem l = { .numid = 1, .min = 0, .max = 100 };
	pk_mixer_parse_tlv(&l, rng, sizeof(rng));
	CHECK_EQ(l.db, PK_DB_NONE);
	CHECK_EQ(pk_mixer_from_pct(&l, 37), 37);
	/* Trasig längd läses inte utanför. */
	unsigned bad[] = { SNDRV_CTL_TLVT_DB_SCALE, 400, 0, 0 };
	struct pk_mixer_elem b = { .numid = 1, .min = 0, .max = 10 };
	pk_mixer_parse_tlv(&b, bad, sizeof(bad));
	CHECK_EQ(b.db, PK_DB_NONE);
}

/* SST:s förstärkning: -144..+36 dB i steg om 0,1 dB. 100 % är 0 dB, aldrig mer. */
static const unsigned sst_tlv[] = { SNDRV_CTL_TLVT_DB_SCALE, 8, (unsigned)-14400, 10 };

static void test_pct_top(void)
{
	struct pk_mixer_elem e = { .numid = 1, .min = -1440, .max = 360 };
	pk_mixer_parse_tlv(&e, sst_tlv, sizeof(sst_tlv));
	CHECK_EQ(e.db, PK_DB_SCALE);
	CHECK_EQ(pk_mixer_top(&e), 0);
	CHECK_EQ(pk_mixer_from_pct(&e, 100), 0);
	CHECK_EQ(pk_mixer_from_pct(&e, 250), 0);
	CHECK_EQ(pk_mixer_from_pct(&e, 0), -1440);
	CHECK_EQ(pk_mixer_to_pct(&e, -1440), 0);
	CHECK_EQ(pk_mixer_to_pct(&e, 0), 100);
	CHECK_EQ(pk_mixer_to_pct(&e, 360), 100); /* någon annan har förstärkt: fullt */
	CHECK_EQ(pk_mixer_to_pct(&e, -1000), 1); /* -100 dB: under fönstret, men inte tyst */
	int cdb;
	CHECK(pk_mixer_db(&e, pk_mixer_from_pct(&e, 1), &cdb));
	CHECK(cdb > -6000 && cdb < -5500);
	CHECK(pk_mixer_db(&e, pk_mixer_from_pct(&e, 50), &cdb));
	CHECK(cdb > -1650 && cdb < -1450);
	long prev = -1441;
	for (int p = 0; p <= 100; p++) {
		long r = pk_mixer_from_pct(&e, p);
		CHECK(r > prev);
		CHECK(r <= 0);
		prev = r;
		CHECK_EQ(pk_mixer_to_pct(&e, r), p);
	}
	/* MINMAX över 0 dB: toppen är det sista värdet som inte är över 0 dB. */
	struct pk_mixer_elem m = { .numid = 1, .min = 0, .max = 30, .db = PK_DB_MINMAX, .db_min = -2400, .db_max = 600 };
	CHECK_EQ(pk_mixer_top(&m), 24);
	CHECK_EQ(pk_mixer_from_pct(&m, 100), 24);
	CHECK_EQ(pk_mixer_to_pct(&m, 12), 50);
	/* Allt över 0 dB eller allt under -60 dB: hela omfånget, inget tak. */
	struct pk_mixer_elem up = { .numid = 1, .min = 0, .max = 10, .db = PK_DB_SCALE, .db_min = 100, .db_step = 100 };
	CHECK_EQ(pk_mixer_top(&up), 10);
	struct pk_mixer_elem low = { .numid = 1, .min = 0, .max = 10, .db = PK_DB_SCALE, .db_min = -9000, .db_step = 100 };
	CHECK_EQ(pk_mixer_top(&low), 10);
	CHECK_EQ(pk_mixer_to_pct(&low, 5), 50);
}

/* ---- Falskt kort ---- */

struct fake_elem {
	const char *name;
	int type;
	unsigned count;
	long min, max;
	const unsigned *tlv;
	unsigned tlv_bytes;
	long val[2];
};

struct fake_card {
	struct fake_elem e[12];
	int n;
	int ev;      /* skalets andra ände: händelser skrivs hit */
	int writes;  /* ELEM_WRITE */
	bool subscribed;
};

static const unsigned sof_tlv[] = { SNDRV_CTL_TLVT_DB_SCALE, 8, (unsigned)-9000, 50 | SNDRV_CTL_TLVD_DB_SCALE_MUTE };

/* Som plattan under SST utan softvol: kortets Master är DSP:ns förstärkning, switcharna kodekens. */
static void fake_init_sst(struct fake_card *f, bool tlv)
{
	memset(f, 0, sizeof(*f));
	f->e[f->n++] = (struct fake_elem){ "codec_in0 Gain 0 Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, -1440, 360, NULL, 0, { 0 } };
	f->e[f->n++] = (struct fake_elem){ "HP Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 39, NULL, 0, { 31, 31 } };
	f->e[f->n++] = (struct fake_elem){ PK_MIXER_SST_GAIN, SNDRV_CTL_ELEM_TYPE_INTEGER, 2, -1440, 360,
					   tlv ? sst_tlv : NULL, tlv ? sizeof(sst_tlv) : 0, { -200, -200 } };
	f->e[f->n++] = (struct fake_elem){ "Speaker Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 39, NULL, 0, { 31, 31 } };
	f->e[f->n++] = (struct fake_elem){ "Speaker Playback Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 1, 0, 1, NULL, 0, { 1 } };
	f->e[f->n++] = (struct fake_elem){ "Speaker Channel Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 2, 0, 1, NULL, 0, { 1, 1 } };
	f->e[f->n++] = (struct fake_elem){ "HP Playback Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 1, 0, 1, NULL, 0, { 0 } };
	f->e[f->n++] = (struct fake_elem){ "HP Channel Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 2, 0, 1, NULL, 0, { 0, 0 } };
}

static void fake_init(struct fake_card *f)
{
	memset(f, 0, sizeof(*f));
	f->e[f->n++] = (struct fake_elem){ "PGA1.0 1 Master Capture Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 180, NULL, 0, { 0 } };
	f->e[f->n++] = (struct fake_elem){ "PGA1.0 1 Master Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 180,
					   sof_tlv, sizeof(sof_tlv), { 90, 90 } };
	f->e[f->n++] = (struct fake_elem){ "Speaker Playback Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 1, 0, 1, NULL, 0, { 1 } };
	f->e[f->n++] = (struct fake_elem){ "Speaker Channel Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 2, 0, 1, NULL, 0, { 1, 1 } };
	f->e[f->n++] = (struct fake_elem){ "HP Playback Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 1, 0, 1, NULL, 0, { 0 } };
	f->e[f->n++] = (struct fake_elem){ "HP Channel Switch", SNDRV_CTL_ELEM_TYPE_BOOLEAN, 2, 0, 1, NULL, 0, { 0, 0 } };
}

static struct fake_elem *fake_elem(struct fake_card *f, unsigned numid)
{
	return numid >= 1 && numid <= (unsigned)f->n ? &f->e[numid - 1] : NULL;
}

static struct fake_elem *fake_by_name(struct fake_card *f, const char *name)
{
	for (int i = 0; i < f->n; i++)
		if (!strcmp(f->e[i].name, name))
			return &f->e[i];
	return NULL;
}

/* Som kärnan: en ändring ger en händelse till den som prenumererar. */
static void fake_notify(struct fake_card *f, unsigned numid)
{
	if (!f->subscribed)
		return;
	struct snd_ctl_event ev = { .type = SNDRV_CTL_EVENT_ELEM };
	ev.data.elem.mask = SNDRV_CTL_EVENT_MASK_VALUE;
	ev.data.elem.id.numid = numid;
	CHECK_EQ(write(f->ev, &ev, sizeof(ev)), (long long)sizeof(ev));
}

/* Någon annan (alsactl, en app) ändrar ett värde. */
static void fake_set(struct fake_card *f, const char *name, long v)
{
	struct fake_elem *e = fake_by_name(f, name);
	e->val[0] = e->val[1] = v;
	fake_notify(f, (unsigned)(e - f->e) + 1);
}

static int fake_ioctl(void *ctx, unsigned long req, void *arg)
{
	struct fake_card *f = ctx;
	if (req == SNDRV_CTL_IOCTL_ELEM_LIST) {
		struct snd_ctl_elem_list *l = arg;
		l->count = f->n;
		l->used = 0;
		for (unsigned i = l->offset; i < (unsigned)f->n && l->used < l->space; i++) {
			struct snd_ctl_elem_id *id = &l->pids[l->used++];
			memset(id, 0, sizeof(*id));
			id->numid = i + 1;
			id->iface = SNDRV_CTL_ELEM_IFACE_MIXER;
			snprintf((char *)id->name, sizeof(id->name), "%s", f->e[i].name);
		}
		return 0;
	}
	if (req == SNDRV_CTL_IOCTL_ELEM_INFO) {
		struct snd_ctl_elem_info *in = arg;
		struct fake_elem *e = fake_elem(f, in->id.numid);
		if (!e)
			return -1;
		in->type = e->type;
		in->count = e->count;
		in->access = SNDRV_CTL_ELEM_ACCESS_READWRITE | (e->tlv ? SNDRV_CTL_ELEM_ACCESS_TLV_READ : 0);
		in->value.integer.min = e->min;
		in->value.integer.max = e->max;
		return 0;
	}
	if (req == SNDRV_CTL_IOCTL_TLV_READ) {
		struct snd_ctl_tlv *t = arg;
		struct fake_elem *e = fake_elem(f, t->numid);
		if (!e || !e->tlv || t->length < e->tlv_bytes)
			return -1;
		memcpy(t->tlv, e->tlv, e->tlv_bytes);
		return 0;
	}
	if (req == SNDRV_CTL_IOCTL_ELEM_READ || req == SNDRV_CTL_IOCTL_ELEM_WRITE) {
		struct snd_ctl_elem_value *v = arg;
		struct fake_elem *e = fake_elem(f, v->id.numid);
		if (!e)
			return -1;
		for (unsigned i = 0; i < e->count; i++) {
			if (req == SNDRV_CTL_IOCTL_ELEM_READ) {
				v->value.integer.value[i] = e->val[i];
			} else if (v->value.integer.value[i] < e->min || v->value.integer.value[i] > e->max) {
				errno = EINVAL;
				return -1;
			}
		}
		if (req == SNDRV_CTL_IOCTL_ELEM_WRITE) {
			f->writes++;
			bool changed = false;
			for (unsigned i = 0; i < e->count; i++) {
				changed |= e->val[i] != v->value.integer.value[i];
				e->val[i] = v->value.integer.value[i];
			}
			if (changed)
				fake_notify(f, v->id.numid);
		}
		return 0;
	}
	if (req == SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS) {
		f->subscribed = *(int *)arg;
		return 0;
	}
	return -1;
}

/* Mixern på det falska kortet; skalets ände av socketpairen blir mx->fd. */
static int fake_attach_master(struct fake_card *f, struct pk_mixer *mx, const char *master, bool verbose, FILE *log)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sv))
		return -1;
	f->ev = sv[1];
	return pk_mixer_attach(mx, sv[0], fake_ioctl, f, master, verbose, log);
}

static int fake_attach_log(struct fake_card *f, struct pk_mixer *mx, bool verbose, FILE *log)
{
	return fake_attach_master(f, mx, NULL, verbose, log);
}

static int fake_attach(struct fake_card *f, struct pk_mixer *mx)
{
	return fake_attach_master(f, mx, NULL, true, stderr);
}

static void fake_finish(struct fake_card *f, struct pk_mixer *mx)
{
	pk_mixer_close(mx);
	close(f->ev);
}

static void test_mixer(void)
{
	struct fake_card f;
	struct pk_mixer mx;
	fake_init(&f);
	CHECK_EQ(fake_attach(&f, &mx), 0);
	/* Playback, inte Capture med samma början. */
	CHECK_EQ(mx.master.numid, 2);
	CHECK_EQ(mx.master.count, 2);
	CHECK_EQ(mx.master.max, 180);
	CHECK_EQ(mx.master.db, PK_DB_SCALE);
	CHECK_EQ(mx.raw, 90);
	CHECK(f.subscribed);
	CHECK_EQ(mx.sw[PK_MIX_SPK].numid, 3);
	CHECK_EQ(mx.sw[PK_MIX_HP_CH].numid, 6);
	CHECK_EQ(mx.sw[PK_MIX_HP_CH].count, 2);

	/* Skriv Master: alla kanaler, egen händelse ger ingen ändring. */
	CHECK_EQ(pk_mixer_set_master(&mx, 120), 0);
	CHECK_EQ(f.e[1].val[0], 120);
	CHECK_EQ(f.e[1].val[1], 120);
	CHECK(!pk_mixer_dispatch(&mx));
	/* Någon annan ändrar: syns. Andra element: inte. */
	fake_set(&f, "PGA1.0 1 Master Playback Volume", 60);
	CHECK(pk_mixer_dispatch(&mx));
	CHECK_EQ(mx.raw, 60);
	fake_set(&f, "Speaker Playback Switch", 0);
	CHECK(!pk_mixer_dispatch(&mx));
	CHECK(!pk_mixer_dispatch(&mx)); /* inget kvar att läsa */

	CHECK_EQ(pk_mixer_set_switch(&mx, PK_MIX_HP_CH, true), 0);
	CHECK_EQ(f.e[5].val[0], 1);
	CHECK_EQ(f.e[5].val[1], 1);
	CHECK_EQ(pk_mixer_set_master(&mx, 500), -1); /* utanför: kortet säger nej */
	CHECK_EQ(mx.raw, 60);
	fake_finish(&f, &mx);

	/* Utan Master: fel. Utan switchar: de hoppas över tyst. */
	fake_init(&f);
	f.e[1].name = "Headphone Volume";
	CHECK_EQ(fake_attach(&f, &mx), -1);
	fake_finish(&f, &mx);
	fake_init(&f);
	f.n = 2;
	CHECK_EQ(fake_attach(&f, &mx), 0);
	CHECK_EQ(mx.sw[PK_MIX_SPK].numid, 0);
	int w = f.writes;
	CHECK_EQ(pk_mixer_set_switch(&mx, PK_MIX_SPK, false), 0);
	CHECK_EQ(f.writes, w);
	fake_finish(&f, &mx);
}

/* Som när en klient öppnat default första gången: softvol lägger till sin Master. */
static void fake_add(struct fake_card *f, struct fake_elem e)
{
	f->e[f->n++] = e;
	if (!f->subscribed)
		return;
	struct snd_ctl_event ev = { .type = SNDRV_CTL_EVENT_ELEM };
	ev.data.elem.mask = SNDRV_CTL_EVENT_MASK_ADD;
	ev.data.elem.id.numid = f->n;
	CHECK_EQ(write(f->ev, &ev, sizeof(ev)), (long long)sizeof(ev));
}

static const unsigned softvol_tlv[] = { SNDRV_CTL_TLVT_DB_MINMAX, 8, (unsigned)-5100, 0 };

/* Listan: '… Master Playback Volume', Speaker, HP, SST:s förstärkning; --master vinner. */
static void test_mixer_master_list(void)
{
	struct fake_card f;
	struct pk_mixer mx;
	FILE *log = fopen("/dev/null", "w");
	/* SST utan softvol: förstärkningen, inte inspelningens med samma slut, inte kodekens. */
	fake_init_sst(&f, true);
	CHECK_EQ(fake_attach_master(&f, &mx, NULL, false, log), 0);
	CHECK_EQ(mx.master.numid, 3);
	CHECK_EQ(mx.rank, 4);
	CHECK_EQ(mx.master.db, PK_DB_SCALE);
	CHECK_EQ(mx.master.db_min, -14400);
	CHECK_EQ(mx.raw, -200);
	CHECK_EQ(mx.sw[PK_MIX_HP_CH].numid, 8);
	/* 100 % skriver 0 dB (värdet 0), inte +36 dB. */
	CHECK_EQ(pk_mixer_set_master(&mx, pk_mixer_from_pct(&mx.master, 100)), 0);
	CHECK_EQ(f.e[2].val[0], 0);
	CHECK_EQ(f.e[2].val[1], 0);
	CHECK_EQ(pk_mixer_set_master(&mx, pk_mixer_from_pct(&mx.master, 0)), 0);
	CHECK_EQ(f.e[2].val[0], -1440);
	CHECK(!pk_mixer_dispatch(&mx)); /* egna skrivningar */

	/* softvol läggs till: den blir Master, med sin dB-skala, och dispatch säger att den bytts. */
	fake_add(&f, (struct fake_elem){ "Master Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 255, softvol_tlv,
					 sizeof(softvol_tlv), { 200, 200 } });
	CHECK(pk_mixer_dispatch(&mx));
	CHECK_EQ(mx.master.numid, 9);
	CHECK_EQ(mx.rank, 1);
	CHECK_EQ(mx.master.db, PK_DB_MINMAX);
	CHECK_EQ(mx.master.max, 255);
	CHECK_EQ(mx.raw, 200);
	CHECK_EQ(pk_mixer_from_pct(&mx.master, 100), 255);
	/* Den följs nu, inte förstärkningen. */
	fake_set(&f, "Master Playback Volume", 100);
	CHECK(pk_mixer_dispatch(&mx));
	CHECK_EQ(mx.raw, 100);
	fake_set(&f, PK_MIXER_SST_GAIN, -500);
	CHECK(!pk_mixer_dispatch(&mx));
	/* Ett sämre element som läggs till byter inget. */
	fake_add(&f, (struct fake_elem){ "Speaker Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 39, NULL, 0, { 31, 31 } });
	CHECK(!pk_mixer_dispatch(&mx));
	CHECK_EQ(mx.master.numid, 9);
	fake_finish(&f, &mx);

	/* Utan TLV: samma dB-skala antas. */
	fake_init_sst(&f, false);
	CHECK_EQ(fake_attach_master(&f, &mx, NULL, false, log), 0);
	CHECK_EQ(mx.master.numid, 3);
	CHECK_EQ(mx.master.db, PK_DB_SCALE);
	CHECK_EQ(mx.master.db_step, 10);
	CHECK_EQ(pk_mixer_from_pct(&mx.master, 100), 0);
	fake_finish(&f, &mx);
	/* Kodekens volymer före förstärkningen: Speaker, sedan HP. */
	fake_init_sst(&f, true);
	f.e[0] = (struct fake_elem){ "HP Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 39, NULL, 0, { 31, 31 } };
	CHECK_EQ(fake_attach_master(&f, &mx, NULL, false, log), 0);
	CHECK_EQ(mx.master.numid, 1);
	CHECK_EQ(mx.rank, 3);
	fake_finish(&f, &mx);
	fake_init_sst(&f, true);
	f.e[0] = (struct fake_elem){ "HP Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 39, NULL, 0, { 31, 31 } };
	f.e[f.n++] = (struct fake_elem){ "Speaker Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 39, NULL, 0, { 31, 31 } };
	CHECK_EQ(fake_attach_master(&f, &mx, NULL, false, log), 0);
	CHECK_EQ(mx.master.numid, 9);
	CHECK_EQ(mx.rank, 2);
	fake_finish(&f, &mx);
	/* --master vinner, och byts inte mot softvol; finns den inte gäller listan. */
	fake_init_sst(&f, true);
	CHECK_EQ(fake_attach_master(&f, &mx, PK_MIXER_SST_GAIN, false, log), 0);
	CHECK_EQ(mx.master.numid, 3);
	CHECK_EQ(mx.rank, 0);
	fake_add(&f, (struct fake_elem){ "Master Playback Volume", SNDRV_CTL_ELEM_TYPE_INTEGER, 2, 0, 255, softvol_tlv,
					 sizeof(softvol_tlv), { 200, 200 } });
	CHECK(!pk_mixer_dispatch(&mx));
	CHECK_EQ(mx.master.numid, 3);
	fake_finish(&f, &mx);
	fake_init_sst(&f, true);
	CHECK_EQ(fake_attach_master(&f, &mx, "Finns inte", false, log), 0);
	CHECK_EQ(mx.master.numid, 3);
	fake_finish(&f, &mx);
	/* Ingen alls: fel. */
	fake_init_sst(&f, true);
	f.e[2].name = "codec_out1 Gain 0 Volume";
	CHECK_EQ(fake_attach_master(&f, &mx, NULL, false, log), -1);
	fake_finish(&f, &mx);
	/* SOF med en förstärkning också: Master Playback Volume först, var den än står. */
	fake_init(&f);
	f.e[0] = (struct fake_elem){ PK_MIXER_SST_GAIN, SNDRV_CTL_ELEM_TYPE_INTEGER, 2, -1440, 360, sst_tlv, sizeof(sst_tlv), { 0 } };
	CHECK_EQ(fake_attach_master(&f, &mx, NULL, false, log), 0);
	CHECK_EQ(mx.master.numid, 2);
	fake_finish(&f, &mx);
	fclose(log);
}

/* Switcharna finns bara i UCM på SST: att de saknas loggas bara med --verbose. */
static void test_mixer_missing_switch_log(void)
{
	for (int verbose = 0; verbose < 2; verbose++) {
		char *buf = NULL;
		size_t len = 0;
		FILE *log = open_memstream(&buf, &len);
		struct fake_card f;
		struct pk_mixer mx;
		fake_init(&f);
		f.n = 2;
		CHECK_EQ(fake_attach_master(&f, &mx, NULL, verbose, log), 0);
		fclose(log);
		CHECK((strstr(buf, "saknar 'Speaker Playback Switch'") != NULL) == (verbose != 0));
		free(buf);
		fake_finish(&f, &mx);
	}
}

/* Kortet: 'rt5640' exakt före 'bytcrrt5640' (SST:s namn innan udev-regeln döpt om det). */
static void test_mixer_pick(void)
{
	bool exact;
	const char *renamed[] = { "HDMI", NULL, "bytcrrt5640", "rt5640" };
	CHECK_EQ(pk_mixer_pick(renamed, 4, "rt5640", &exact), 3);
	CHECK(exact);
	const char *sst[] = { "bytcrrt5640", "HDMI" };
	CHECK_EQ(pk_mixer_pick(sst, 2, "rt5640", &exact), 0);
	CHECK(!exact);
	CHECK_EQ(pk_mixer_pick(sst, 2, "bytcrrt5640", &exact), 0);
	CHECK(exact);
	const char *other[] = { "rt5640x", "PCH" };
	CHECK_EQ(pk_mixer_pick(other, 2, "rt5640", &exact), 0);
	CHECK(!exact);
	CHECK_EQ(pk_mixer_pick(other, 2, "rt5651", &exact), -1);
	CHECK_EQ(pk_mixer_pick(other, 0, "rt5640", &exact), -1);
}

/* Linjär reserv: en rad med --verbose (och bara då) om varför dB-skalan saknas. */
static void test_mixer_linear_log(void)
{
	static const unsigned range[] = { SNDRV_CTL_TLVT_DB_RANGE, 8, 0, 0 };
	struct { const unsigned *tlv; unsigned bytes; const char *why; } c[] = {
		{ range, sizeof(range), "DB_RANGE" },
		{ NULL, 0, "ingen TLV" },
		{ sof_tlv, 1000, "gick inte att läsa" }, /* större än bufferten: kortet säger nej */
	};
	for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		for (int verbose = 0; verbose < 2; verbose++) {
			char *buf = NULL;
			size_t len = 0;
			FILE *log = open_memstream(&buf, &len);
			struct fake_card f;
			struct pk_mixer mx;
			fake_init(&f);
			f.e[1].tlv = c[i].tlv;
			f.e[1].tlv_bytes = c[i].bytes;
			CHECK_EQ(fake_attach_log(&f, &mx, verbose, log), 0);
			fclose(log);
			CHECK_EQ(mx.master.db, PK_DB_NONE);
			CHECK_EQ(pk_mixer_from_pct(&mx.master, 50), 90);
			bool line = strstr(buf, "mappas linjärt") && strstr(buf, c[i].why);
			CHECK(line == (verbose != 0));
			free(buf);
			fake_finish(&f, &mx);
		}
	}
	/* Med dB-skala: ingen sådan rad. */
	char *buf = NULL;
	size_t len = 0;
	FILE *log = open_memstream(&buf, &len);
	struct fake_card f;
	struct pk_mixer mx;
	fake_init(&f);
	CHECK_EQ(fake_attach_log(&f, &mx, true, log), 0);
	fclose(log);
	CHECK(!strstr(buf, "linjärt"));
	free(buf);
	fake_finish(&f, &mx);
}

/* ---- Knapparna med falsk klocka ---- */

#define MS 1000ull

static void test_volkeys(void)
{
	struct pk_volkeys k;
	pk_volkeys_init(&k);
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_volkeys_deadline(&k), 0);
	/* Ett tryck: ett steg, sedan inget. */
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEUP, 1, t), PK_VOL_UP);
	CHECK_EQ(pk_volkeys_deadline(&k), t + 400 * MS);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEUP, 0, t + 100 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_deadline(&k), 0);
	CHECK_EQ(pk_volkeys_tick(&k, t + 500 * MS), PK_VOL_NONE);

	/* Hålls: nästa efter 400 ms, sedan var 120 ms; kärnans upprepning (2) räknas inte. */
	t = 2000 * MS;
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 1, t), PK_VOL_DOWN);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 2, t + 250 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_tick(&k, t + 399 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_tick(&k, t + 400 * MS), PK_VOL_DOWN);
	CHECK_EQ(pk_volkeys_deadline(&k), t + 520 * MS);
	CHECK_EQ(pk_volkeys_tick(&k, t + 519 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_tick(&k, t + 520 * MS), PK_VOL_DOWN);
	CHECK_EQ(pk_volkeys_tick(&k, t + 640 * MS), PK_VOL_DOWN);
	/* Sen väckning: ett steg, inte en skur. */
	CHECK_EQ(pk_volkeys_tick(&k, t + 2000 * MS), PK_VOL_DOWN);
	CHECK_EQ(pk_volkeys_tick(&k, t + 2000 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_deadline(&k), t + 2120 * MS);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 0, t + 2100 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_deadline(&k), 0);

	/* Båda: tyst en gång, ingen upprepning, inget mer förrän båda släppts. */
	t = 5000 * MS;
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEUP, 1, t), PK_VOL_UP);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 1, t + 30 * MS), PK_VOL_MUTE);
	CHECK_EQ(pk_volkeys_deadline(&k), 0);
	CHECK_EQ(pk_volkeys_tick(&k, t + 1000 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 0, t + 1100 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 1, t + 1200 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_tick(&k, t + 2000 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 0, t + 2100 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEUP, 0, t + 2200 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 1, t + 2300 * MS), PK_VOL_DOWN);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEDOWN, 0, t + 2400 * MS), PK_VOL_NONE);
	/* Andra tangenter och dubbla ned bryr den sig inte om. */
	CHECK_EQ(pk_volkeys_key(&k, KEY_POWER, 1, t), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEUP, 1, t + 3000 * MS), PK_VOL_UP);
	CHECK_EQ(pk_volkeys_key(&k, KEY_VOLUMEUP, 1, t + 3100 * MS), PK_VOL_NONE);
	CHECK_EQ(pk_volkeys_deadline(&k), t + 3400 * MS);

	/* Sync: en knapp som fortfarande är nere behålls, en som släppts släpps, missade tryck matas inte. */
	pk_volkeys_sync(&k, true, false, t + 3200 * MS);
	CHECK(k.up);
	CHECK_EQ(pk_volkeys_deadline(&k), t + 3400 * MS);
	pk_volkeys_sync(&k, false, true, t + 3200 * MS);
	CHECK(!k.up && !k.down);
	CHECK_EQ(pk_volkeys_deadline(&k), 0);
	/* Båda nere, en släppt under SYN_DROPPED: fortfarande ingen upprepning. */
	pk_volkeys_key(&k, KEY_VOLUMEUP, 1, t);
	pk_volkeys_key(&k, KEY_VOLUMEDOWN, 1, t);
	pk_volkeys_sync(&k, true, false, t);
	CHECK_EQ(pk_volkeys_deadline(&k), 0);
	pk_volkeys_sync(&k, false, false, t);
	CHECK(!k.both);
}

/* ---- Listen, headless ---- */

struct rig {
	struct pk_display *d;
	struct pk_comp c;
	struct pk_metrics m;
	struct pk_ui ui;
};

static void frame(struct rig *r)
{
	pk_comp_paint(&r->c, pk_display_back(r->d));
	CHECK_EQ(pk_display_flip(r->d), 0);
}

static int rig_open(struct rig *r)
{
	memset(r, 0, sizeof(*r));
	r->m = (struct pk_metrics){ 800, 1280, 107, 172 };
	r->d = pk_display_open_headless(r->m.w_px, r->m.h_px);
	pk_comp_init(&r->c, r->m.w_px, r->m.h_px);
	int ret = pk_ui_init(&r->ui, &r->c, &r->m, FONT);
	CHECK_EQ(ret, 0);
	if (ret)
		return -1;
	frame(r);
	frame(r);
	return 0;
}

static void rig_close(struct rig *r)
{
	pk_ui_finish(&r->ui);
	pk_comp_finish(&r->c);
	pk_display_close(r->d);
}

static uint32_t screen_px(struct rig *r, int x, int y)
{
	return *pk_fb_at(pk_display_front(r->d), x, y) & 0xffffff;
}

static struct pk_touch_event tev(enum pk_touch_type type, int slot, int x, int y)
{
	return (struct pk_touch_event){ type, slot, x, y, 0 };
}

static void test_volbar(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_volbar b;
	int y0 = r.ui.home.line.y + r.ui.home.line.h;
	CHECK_EQ(pk_volbar_init(&b, &r.c, r.ui.font, &r.m, y0), 0);
	CHECK(!pk_volbar_visible(&b));
	CHECK(!pk_comp_has_damage(&r.c));
	CHECK_EQ(pk_volbar_deadline(&b), 0);
	/* 12 mm hög, hela bredden, under textraden. */
	CHECK_EQ(b.rect.y, y0);
	CHECK_EQ(b.rect.w, 800);
	CHECK_EQ(b.rect.h, pk_mm_to_px_y(&r.m, 12));
	int bx = b.rect.x + b.track.x, by = b.rect.y + b.rect.h / 2, bw = b.track.w;
	uint32_t home = screen_px(&r, 400, by);

	int pct;
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 0, 400, by);
	CHECK(!pk_volbar_touch(&b, &ev, 0, &pct)); /* osynlig: tar inget */
	pk_volbar_set(&b, 30, false);
	CHECK(!pk_comp_has_damage(&r.c)); /* osynlig: ritas inte */

	uint64_t t = 1000 * MS;
	pk_volbar_show(&b, 45, false, t);
	CHECK(pk_volbar_visible(&b));
	/* Bara listen är skadad. */
	CHECK_EQ(r.c.cur.n, 1);
	CHECK(pk_rect_contains(b.rect, r.c.cur.r[0]) && pk_rect_contains(r.c.cur.r[0], b.rect));
	frame(&r);
	CHECK_EQ(screen_px(&r, bx + 2, by), 0x3090e0);           /* stapeln */
	CHECK_EQ(screen_px(&r, bx + bw - 2, by), 0x505050);      /* resten */
	CHECK_EQ(screen_px(&r, 2, b.rect.y + 2), 0x181818);      /* listens kant */
	CHECK_EQ(screen_px(&r, 400, b.rect.y + b.rect.h), home); /* under listen: hemmet */
	/* Procenten i mitten: vita pixlar där. */
	int white = 0;
	for (int x = bx + bw / 2 - 40; x < bx + bw / 2 + 40; x++)
		white += screen_px(&r, x, by) == 0xffffff;
	CHECK(white > 0);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "volbar.ppm"), 0);
	CHECK_EQ(pk_volbar_deadline(&b), t + 1500 * MS);

	/* Visas igen: tiden förlängs, samma nivå ritar inget. */
	pk_volbar_show(&b, 45, false, t + 500 * MS);
	CHECK(!pk_comp_has_damage(&r.c));
	CHECK_EQ(pk_volbar_deadline(&b), t + 2000 * MS);

	/* Tryck och drag: nivån under fingret; inte gömd medan fingret ligger kvar. */
	ev = tev(PK_TOUCH_DOWN, 1, bx + (bw - 1) * 3 / 4, by);
	CHECK(pk_volbar_touch(&b, &ev, t + 600 * MS, &pct));
	CHECK_EQ(pct, 75);
	CHECK_EQ(pk_volbar_deadline(&b), 0);
	ev = tev(PK_TOUCH_DOWN, 2, bx + 10, by); /* ett finger till: inte listens */
	CHECK(!pk_volbar_touch(&b, &ev, t + 600 * MS, &pct));
	ev = tev(PK_TOUCH_MOTION, 2, bx + 10, by);
	CHECK(!pk_volbar_touch(&b, &ev, t + 600 * MS, &pct));
	ev = tev(PK_TOUCH_MOTION, 1, 0, 600); /* drag långt utanför: ändå listens, 0 % */
	CHECK(pk_volbar_touch(&b, &ev, t + 700 * MS, &pct));
	CHECK_EQ(pct, 0);
	ev = tev(PK_TOUCH_MOTION, 1, 799, by);
	CHECK(pk_volbar_touch(&b, &ev, t + 700 * MS, &pct));
	CHECK_EQ(pct, 100);
	pk_volbar_tick(&b, t + 5000 * MS);
	CHECK(pk_volbar_visible(&b));
	ev = tev(PK_TOUCH_UP, 1, 799, by);
	CHECK(pk_volbar_touch(&b, &ev, t + 5000 * MS, &pct));
	CHECK_EQ(pct, -1);
	CHECK_EQ(pk_volbar_deadline(&b), t + 6500 * MS);
	ev = tev(PK_TOUCH_DOWN, 1, 400, b.rect.y + b.rect.h + 5); /* under listen */
	CHECK(!pk_volbar_touch(&b, &ev, t + 5000 * MS, &pct));

	/* Tyst: grå stapel med den sparade nivån. */
	pk_volbar_set(&b, 50, true);
	CHECK(pk_comp_has_damage(&r.c));
	frame(&r);
	CHECK_EQ(screen_px(&r, bx + 2, by), 0x808080);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "volbar-tyst.ppm"), 0);

	/* Gömd i tid: hemmet syns igen där listen var. */
	pk_volbar_tick(&b, t + 6499 * MS);
	CHECK(pk_volbar_visible(&b));
	pk_volbar_tick(&b, t + 6500 * MS);
	CHECK(!pk_volbar_visible(&b));
	CHECK_EQ(pk_volbar_deadline(&b), 0);
	frame(&r);
	CHECK_EQ(screen_px(&r, 400, by), home);
	frame(&r); /* den andra buffern får också hemmet */
	CHECK_EQ(screen_px(&r, 400, by), home);
	rig_close(&r);
}

/* ---- Volymfältet i hemmets textrad ---- */

static int vol_taps;
static void on_volume(void *data)
{
	(void)data;
	vol_taps++;
}

static int app_taps;
static void on_app(void *data, int app)
{
	(void)data;
	(void)app;
	app_taps++;
}

/* Antal mörka (text-) pixlar i r på skärmen. */
static int dark_px(struct rig *r, struct pk_rect a)
{
	int n = 0;
	for (int y = a.y; y < a.y + a.h; y++)
		for (int x = a.x; x < a.x + a.w; x++)
			n += (screen_px(r, x, y) & 0xff) < 0x80;
	return n;
}

static void test_home_field(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_home *h = &r.ui.home;
	pk_home_set_on_volume(h, on_volume, NULL);
	pk_home_set_on_app(h, on_app, NULL);
	struct pk_rect v = h->vol;
	CHECK_EQ(v.w, pk_mm_to_px_x(&r.m, 107) - pk_mm_to_px_x(&r.m, 107 - 24));
	CHECK_EQ(v.x + v.w, 800);
	CHECK_EQ(dark_px(&r, v), 0); /* ingen mixer: inget fält */
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 0, v.x + v.w / 2, v.y + v.h / 2);
	CHECK(!pk_home_touch(h, &ev));
	CHECK_EQ(vol_taps, 0);

	pk_home_set_volume(h, 45, false);
	CHECK(pk_comp_has_damage(&r.c));
	CHECK(pk_rect_contains(h->line, r.c.cur.r[0]));
	frame(&r);
	int field = dark_px(&r, v);
	CHECK(field > 50);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-volym.ppm"), 0);
	pk_home_set_volume(h, 45, false); /* samma: inget ritas */
	CHECK(!pk_comp_has_damage(&r.c));
	pk_home_set_volume(h, 45, true);
	frame(&r);
	CHECK(dark_px(&r, v) != field);
	pk_home_set_volume(h, 45, false);
	frame(&r);
	CHECK_EQ(dark_px(&r, v), field);

	/* Tryck på fältet: on_volume. MOTION och UP tas inte. */
	CHECK(pk_home_touch(h, &ev));
	CHECK_EQ(vol_taps, 1);
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_home_touch(h, &ev));
	CHECK_EQ(vol_taps, 1);

	/* Lång text ritas inte in i fältet. */
	for (int i = 0; i < 60; i++)
		pk_home_type(h, "m", 'm');
	frame(&r);
	CHECK_EQ(dark_px(&r, v), field);
	CHECK(dark_px(&r, (struct pk_rect){ v.x - 80, v.y, 80, v.h }) > 0);

	/* Med en app visad är högerkanten ×, inte volym. */
	pk_home_set_app_shown(h, "Terminal");
	ev.type = PK_TOUCH_DOWN;
	ev.x = 799;
	CHECK(pk_home_touch(h, &ev));
	CHECK_EQ(vol_taps, 1);
	CHECK_EQ(app_taps, 1);
	pk_home_set_volume(h, 50, false); /* syns inte nu, men när hemmet kommer tillbaka */
	pk_home_set_app_shown(h, NULL);
	frame(&r);
	CHECK(dark_px(&r, v) > 50);
	CHECK(pk_home_touch(h, &ev));
	CHECK_EQ(vol_taps, 2);

	pk_home_set_volume(h, -1, false);
	frame(&r);
	CHECK(pk_rect_contains(r.ui.home.line, v));
	CHECK(!pk_home_touch(h, &ev));
	rig_close(&r);
}

/* Pixlar med färgen c i a på skärmen. */
static int color_px(struct rig *r, struct pk_rect a, uint32_t c)
{
	int n = 0;
	for (int y = a.y; y < a.y + a.h; y++)
		for (int x = a.x; x < a.x + a.w; x++)
			n += screen_px(r, x, y) == c;
	return n;
}

/* Batterifältet: till vänster om volymen, längst till höger utan den; ritas bara vid ändring. */
static void test_home_battery(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_home *h = &r.ui.home;
	int bw = h->bat.w;
	CHECK_EQ(bw, pk_mm_rect(&r.m, 107 - 24 - 26, 0, 26, 12).w);
	struct pk_rect right = { 800 - bw, h->line.y, bw, h->line.h };
	CHECK_EQ(dark_px(&r, right), 0); /* inget batteri: inget fält */

	/* Utan mixer: längst till höger. Bara textraden är skadad. */
	pk_home_set_battery(h, 80, false, false, false);
	CHECK_EQ(r.c.cur.n, 1);
	CHECK(pk_rect_contains(h->line, r.c.cur.r[0]));
	CHECK_EQ(h->bat.x, 800 - bw);
	frame(&r);
	int field = dark_px(&r, right);
	CHECK(field > 50);
	pk_home_set_battery(h, 80, false, false, false); /* samma: inget ritas */
	CHECK(!pk_comp_has_damage(&r.c));

	/* Med volymfältet: batteriet till vänster om det. */
	pk_home_set_volume(h, 45, false);
	CHECK_EQ(h->bat.x, h->vol.x - bw);
	frame(&r);
	struct pk_rect bat = h->bat;
	CHECK_EQ(dark_px(&r, bat), field);
	CHECK(dark_px(&r, h->vol) > 50);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri.ppm"), 0);

	/* Uppskattat: '~' före procenten, fler mörka pixlar. */
	pk_home_set_battery(h, 80, true, false, false);
	frame(&r);
	CHECK(dark_px(&r, bat) > field);
	/* Laddar: en grön blixt. */
	CHECK_EQ(color_px(&r, bat, 0x209030), 0);
	pk_home_set_battery(h, 80, true, true, false);
	frame(&r);
	CHECK(color_px(&r, bat, 0x209030) > 10);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri-laddar.ppm"), 0);
	/* Skyddet håller tillbaka: en grön sköld i stället för blixten, lika stor yta ungefär. */
	int bolt = color_px(&r, bat, 0x209030);
	pk_home_set_battery_guard(h, true);
	CHECK(pk_comp_has_damage(&r.c));
	frame(&r);
	int shield = color_px(&r, bat, 0x209030);
	CHECK(shield > bolt);
	pk_home_set_battery_guard(h, true); /* samma: inget ritas */
	CHECK(!pk_comp_has_damage(&r.c));
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri-skold.ppm"), 0);
	pk_home_set_battery_guard(h, false);
	frame(&r);
	CHECK_EQ(color_px(&r, bat, 0x209030), bolt);
	/* Lågt: rött, inte svart. */
	CHECK_EQ(color_px(&r, bat, 0xd01010), 0);
	pk_home_set_battery(h, 7, false, false, true);
	frame(&r);
	CHECK(color_px(&r, bat, 0xd01010) > 50);
	CHECK_EQ(color_px(&r, bat, 0x101010), 0);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri-lagt.ppm"), 0);

	/* Lång text ritas inte in i batterifältet. */
	for (int i = 0; i < 60; i++)
		pk_home_type(h, "m", 'm');
	pk_home_set_battery(h, 80, false, false, false);
	frame(&r);
	CHECK_EQ(dark_px(&r, bat), field);

	/* Med en app visad: inget fält, och ingen ritning när nivån ändras. */
	pk_home_set_app_shown(h, "Terminal");
	frame(&r);
	pk_home_set_battery(h, 60, false, false, false);
	CHECK(!pk_comp_has_damage(&r.c));
	pk_home_set_app_shown(h, NULL);
	frame(&r);
	CHECK(dark_px(&r, bat) > 50);

	/* Tryck på batterifältet tar hemmet inte (det är inget). */
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 0, bat.x + bat.w / 2, bat.y + bat.h / 2);
	CHECK(!pk_home_touch(h, &ev));

	/* Borta: fältet försvinner, texten får platsen. */
	pk_home_set_battery(h, -1, false, false, false);
	frame(&r);
	CHECK(dark_px(&r, bat) > 0); /* texten: m-en når hit */
	pk_home_type(h, "", PK_KEY_RETURN);
	frame(&r);
	CHECK_EQ(dark_px(&r, bat), 0);
	rig_close(&r);
}

/* Labbläget: ett orange 'L' till vänster om batteriet, borta när det stängs av eller en app visas. */
static void test_home_lab(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_home *h = &r.ui.home;
	pk_home_set_volume(h, 45, false);
	pk_home_set_battery(h, 80, false, false, false);
	frame(&r);
	struct pk_rect line = h->line;
	CHECK_EQ(color_px(&r, line, 0xc86a10), 0);
	pk_home_set_lab(h, true);
	CHECK_EQ(r.c.cur.n, 1);
	CHECK(pk_rect_contains(h->line, r.c.cur.r[0]));
	frame(&r);
	CHECK(color_px(&r, h->lab_r, 0xc86a10) > 10);
	CHECK_EQ(h->lab_r.x + h->lab_r.w, h->bat.x); /* precis till vänster om batteriet */
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-labblage.ppm"), 0);
	pk_home_set_lab(h, true); /* samma: inget ritas */
	CHECK(!pk_comp_has_damage(&r.c));

	/* Med en app visad: inget 'L'; tillbaka på hemmet: där igen. */
	pk_home_set_app_shown(h, "Terminal");
	frame(&r);
	CHECK_EQ(color_px(&r, line, 0xc86a10), 0);
	pk_home_set_app_shown(h, NULL);
	frame(&r);
	CHECK(color_px(&r, h->lab_r, 0xc86a10) > 10);

	pk_home_set_lab(h, false);
	frame(&r);
	CHECK_EQ(color_px(&r, line, 0xc86a10), 0);
	rig_close(&r);
}

static int wifi_taps;
static void on_wifi(void *data)
{
	(void)data;
	wifi_taps++;
}

/* Wifisymbolen: till vänster om batteriet, en färg per läge, och tryck på den anropar on_wifi. */
static void test_home_wifi(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_home *h = &r.ui.home;
	pk_home_set_on_wifi(h, on_wifi, NULL);
	pk_home_set_volume(h, 45, false);
	pk_home_set_battery(h, 80, false, false, false);
	frame(&r);
	struct pk_rect line = h->line;
	int fg = color_px(&r, line, 0x101010);

	pk_home_set_wifi(h, PK_WIFI_LOOK_OK, PK_WIFI_OK, 0);
	CHECK_EQ(r.c.cur.n, 1);
	CHECK(pk_rect_contains(h->line, r.c.cur.r[0]));
	frame(&r);
	struct pk_rect w = h->wifi_r;
	CHECK_EQ(w.x + w.w, h->bat.x); /* precis till vänster om batteriet */
	CHECK_EQ(w.w, pk_mm_to_px_x(&r.m, PK_HOME_WIFI_MM));
	int full = color_px(&r, w, 0x101010);
	CHECK(full > 30);
	CHECK_EQ(color_px(&r, line, 0x101010), fg + full);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-wifi.ppm"), 0);
	pk_home_set_wifi(h, PK_WIFI_LOOK_OK, PK_WIFI_OK, -50); /* lika många bågar: inget ritas */
	CHECK(!pk_comp_has_damage(&r.c));

	/* Svag signal: en båge, resten grå. */
	pk_home_set_wifi(h, PK_WIFI_LOOK_OK, PK_WIFI_OK, -80);
	frame(&r);
	CHECK(color_px(&r, w, 0x101010) < full);
	CHECK(color_px(&r, w, 0xc0c0b8) > 10);

	/* Inget eko: gul. Återansluter: blå med stegets nummer. Nere: röd, överstruken. */
	pk_home_set_wifi(h, PK_WIFI_LOOK_WARN, PK_WIFI_OK, 0);
	frame(&r);
	CHECK_EQ(color_px(&r, w, 0x101010), 0);
	CHECK(color_px(&r, w, 0xd09800) > 30);
	pk_home_set_wifi(h, PK_WIFI_LOOK_FIXING, PK_WIFI_STEP_RADIO, 0);
	frame(&r);
	int fix = color_px(&r, w, 0x2060c0);
	CHECK(fix > 30);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-wifi-steg.ppm"), 0);
	pk_home_set_wifi(h, PK_WIFI_LOOK_FIXING, PK_WIFI_STEP_MODULE, 0); /* nytt steg: ny siffra */
	CHECK(pk_comp_has_damage(&r.c));
	frame(&r);
	pk_home_set_wifi(h, PK_WIFI_LOOK_DOWN, PK_WIFI_OK, 0);
	frame(&r);
	int down = color_px(&r, w, 0xd01010);
	CHECK(down > 30);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-wifi-nere.ppm"), 0);

	/* Labbläget hamnar till vänster om symbolen. */
	pk_home_set_lab(h, true);
	frame(&r);
	CHECK_EQ(h->lab_r.x + h->lab_r.w, w.x);
	pk_home_set_lab(h, false);

	/* Tryck på symbolen: on_wifi, bara på DOWN. */
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 0, w.x + w.w / 2, w.y + w.h / 2);
	CHECK(pk_home_touch(h, &ev));
	CHECK_EQ(wifi_taps, 1);
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_home_touch(h, &ev));
	CHECK_EQ(wifi_taps, 1);

	/* Med en app visad: ingen symbol och inget tryck. */
	pk_home_set_app_shown(h, "Terminal");
	frame(&r);
	CHECK_EQ(color_px(&r, line, 0xd01010), 0);
	ev.type = PK_TOUCH_DOWN;
	pk_home_touch(h, &ev);
	CHECK_EQ(wifi_taps, 1);
	pk_home_set_app_shown(h, NULL);
	frame(&r);
	CHECK_EQ(color_px(&r, w, 0xd01010), down);

	/* Borta: ingen symbol, och trycket går inte till on_wifi. */
	pk_home_set_wifi(h, -1, 0, 0);
	frame(&r);
	CHECK_EQ(color_px(&r, line, 0xd01010), 0);
	CHECK_EQ(color_px(&r, line, 0x101010), fg);
	pk_home_touch(h, &ev);
	CHECK_EQ(wifi_taps, 1);
	rig_close(&r);
}

/* Mitten av menyns knapp i på skärmen. */
static struct pk_touch_event wm_tev(const struct pk_wifimenu *w, enum pk_touch_type type, int i)
{
	struct pk_rect b = w->btn[i];
	return tev(type, 0, w->rect.x + b.x + b.w / 2, w->rect.y + b.y + b.h / 2);
}

/* Wifimenyn: statusrader och knappar mitt på skärmen, ytan bara medan den visas. */
static void test_wifimenu(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_wifimenu w;
	pk_wifimenu_init(&w, &r.c, r.ui.font, &r.m);
	CHECK(!w.open);
	CHECK(r.c.surf[PK_SURF_WIFI].fb.px == NULL);
	int choice = 0;
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 0, 400, 640);
	CHECK(!pk_wifimenu_touch(&w, &ev, &choice)); /* stängd: tar inget */
	CHECK_EQ(choice, -1);
	ev.type = PK_TOUCH_UP;
	CHECK(!pk_wifimenu_touch(&w, &ev, &choice));

	const char *text = "Inget eko från gatewayen\nAdress: ingen adress\nSignal: -71 dBm\n"
			   "Senaste fel: gatewayen svarade inte\nför 2 min sedan";
	CHECK_EQ(pk_wifimenu_show(&w, text, false), 0);
	CHECK(w.open);
	CHECK(r.c.surf[PK_SURF_WIFI].visible);
	CHECK_EQ(w.rect.x + w.rect.w / 2, 400); /* mitt på */
	CHECK(w.rect.y > 0 && w.rect.y + w.rect.h < 1280);
	for (int i = 1; i < PK_WIFIMENU_BUTTONS; i++)
		CHECK(w.btn[i].y >= w.btn[i - 1].y + w.btn[i - 1].h);
	CHECK(w.lines.y + w.lines.h <= w.btn[0].y);
	frame(&r);
	struct pk_rect lines = { w.rect.x + w.lines.x, w.rect.y + w.lines.y, w.lines.w, w.lines.h };
	int lit = color_px(&r, lines, 0xf4f4f0);
	CHECK(lit > 500);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "wifimeny.ppm"), 0);
	pk_wifimenu_set(&w, text, false); /* samma: inget ritas */
	CHECK(!pk_comp_has_damage(&r.c));
	pk_wifimenu_set(&w, "Ansluten, gatewayen svarar\nAdress: ingen adress\nInga fel", false);
	CHECK(pk_comp_has_damage(&r.c));
	frame(&r);
	CHECK(color_px(&r, lines, 0xf4f4f0) < lit);

	/* En knapp: valet när fingret släpps på den, menyn står kvar. Släpps det utanför: inget. */
	ev = wm_tev(&w, PK_TOUCH_DOWN, PK_WIFIMENU_RADIO);
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	CHECK_EQ(choice, -1);
	CHECK_EQ(w.pressed, PK_WIFIMENU_RADIO);
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	CHECK_EQ(choice, PK_WIFIMENU_RADIO);
	CHECK(w.open);
	ev = wm_tev(&w, PK_TOUCH_DOWN, PK_WIFIMENU_CONNECT);
	pk_wifimenu_touch(&w, &ev, &choice);
	ev = wm_tev(&w, PK_TOUCH_MOTION, PK_WIFIMENU_MODULE);
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	CHECK_EQ(choice, -1);

	/* Ett steg kör: stegknapparna grå och utan verkan, Stäng går. */
	pk_wifimenu_set(&w, "Återansluter: radio", true);
	frame(&r);
	struct pk_rect b0 = { w.rect.x + w.btn[0].x, w.rect.y + w.btn[0].y, w.btn[0].w, w.btn[0].h };
	CHECK(color_px(&r, b0, 0x40444c) > 100);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "wifimeny-steg.ppm"), 0);
	ev = wm_tev(&w, PK_TOUCH_DOWN, PK_WIFIMENU_MODULE);
	pk_wifimenu_touch(&w, &ev, &choice);
	ev.type = PK_TOUCH_UP;
	pk_wifimenu_touch(&w, &ev, &choice);
	CHECK_EQ(choice, -1);
	ev = wm_tev(&w, PK_TOUCH_DOWN, PK_WIFIMENU_CLOSE);
	pk_wifimenu_touch(&w, &ev, &choice);
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	CHECK_EQ(choice, PK_WIFIMENU_CLOSE);
	CHECK(!w.open);
	CHECK(r.c.surf[PK_SURF_WIFI].fb.px == NULL);
	CHECK(pk_comp_has_damage(&r.c)); /* där menyn var */
	frame(&r);

	/* Tryck utanför stänger, och fingret är menyns tills det släpps. */
	pk_wifimenu_show(&w, text, false);
	ev = tev(PK_TOUCH_DOWN, 1, 5, 5);
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	CHECK(!w.open);
	ev.type = PK_TOUCH_UP;
	CHECK(pk_wifimenu_touch(&w, &ev, &choice));
	ev.type = PK_TOUCH_DOWN;
	CHECK(!pk_wifimenu_touch(&w, &ev, &choice));

	/* Liggande: menyn ryms, knapparna lägre om det behövs, och ritas igen. */
	pk_wifimenu_show(&w, text, false);
	struct pk_metrics land = pk_mm_turn(&r.m, 1);
	pk_comp_set_rot(&r.c, 1);
	CHECK_EQ(pk_wifimenu_set_metrics(&w, &land), 0);
	CHECK(w.open);
	CHECK(r.c.surf[PK_SURF_WIFI].visible);
	CHECK(w.rect.y >= 0 && w.rect.y + w.rect.h <= land.h_px);
	CHECK_EQ(w.rect.x + w.rect.w / 2, land.w_px / 2);
	pk_wifimenu_hide(&w);
	rig_close(&r);
}

/* ---- Allt ihop: knappar, uttag, list och fält mot det falska kortet ---- */

static struct input_event iev(unsigned type, unsigned code, int value)
{
	return (struct input_event){ .type = type, .code = code, .value = value };
}

static void key(struct pk_volume *v, unsigned code, int value, uint64_t t)
{
	struct input_event e = iev(EV_KEY, code, value);
	pk_volume_input(v, &e, t);
}

static long master(struct fake_card *f)
{
	return f->e[1].val[0];
}

static void test_volume(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	struct pk_volume v;
	CHECK_EQ(pk_volume_init(&v, &r.ui, stderr), 0);
	CHECK(!pk_volume_active(&v));
	CHECK_EQ(pk_volume_set(&v, 50, 0), -1);
	/* Utan mixer: knapparna gör inget, inget fält. */
	key(&v, KEY_VOLUMEUP, 1, 0);
	key(&v, KEY_VOLUMEUP, 0, 0);
	CHECK(!pk_volbar_visible(&v.bar));
	CHECK_EQ(pk_volume_deadline(&v), 0);
	CHECK_EQ(r.ui.home.vol_pct, -1);

	struct fake_card f;
	fake_init(&f);
	CHECK_EQ(fake_attach(&f, &v.mx), 0);
	pk_volume_start(&v);
	/* Startnivån ur mixern: 90 av 180 = -45 dB. */
	CHECK_EQ(v.pct, pk_mixer_to_pct(&v.mx.master, 90));
	CHECK(!v.muted);
	CHECK_EQ(r.ui.home.vol_pct, v.pct);
	CHECK(!pk_volbar_visible(&v.bar));
	int start = v.pct;

	/* Upp: ett steg, Master skriven, listen visas. */
	uint64_t t = 1000 * MS;
	key(&v, KEY_VOLUMEUP, 1, t);
	CHECK_EQ(v.pct, start + 6);
	CHECK_EQ(master(&f), pk_mixer_from_pct(&v.mx.master, start + 6));
	CHECK(pk_volbar_visible(&v.bar));
	CHECK_EQ(v.bar.pct, start + 6);
	CHECK_EQ(r.ui.home.vol_pct, start + 6);
	CHECK(pk_comp_has_damage(&r.c));
	/* Håll: upprepning via deadline/tick. */
	CHECK_EQ(pk_volume_deadline(&v), t + 400 * MS);
	pk_volume_tick(&v, t + 400 * MS);
	CHECK_EQ(v.pct, start + 12);
	CHECK_EQ(pk_volume_deadline(&v), t + 520 * MS);
	pk_volume_tick(&v, t + 520 * MS);
	key(&v, KEY_VOLUMEUP, 0, t + 600 * MS);
	CHECK_EQ(v.pct, start + 18);
	/* Släppt: bara listens tid kvar. */
	CHECK_EQ(pk_volume_deadline(&v), t + 520 * MS + 1500 * MS);
	CHECK(!pk_mixer_dispatch(&v.mx)); /* egna skrivningar är ingen ändring */

	/* Ned till 0: tyst, Master på min. Ned igen: fortfarande tyst. Upp: ett steg. */
	t = 10000 * MS;
	for (int i = 0; i < 20; i++) {
		key(&v, KEY_VOLUMEDOWN, 1, t);
		key(&v, KEY_VOLUMEDOWN, 0, t);
	}
	CHECK(v.muted);
	CHECK_EQ(v.pct, 0);
	CHECK_EQ(master(&f), 0);
	CHECK(r.ui.home.vol_muted);
	CHECK(v.bar.muted);
	key(&v, KEY_VOLUMEUP, 1, t);
	key(&v, KEY_VOLUMEUP, 0, t);
	CHECK(!v.muted);
	CHECK_EQ(v.pct, 6);
	CHECK(master(&f) > 0);
	/* Till 100 och inte längre. */
	for (int i = 0; i < 20; i++) {
		key(&v, KEY_VOLUMEUP, 1, t);
		key(&v, KEY_VOLUMEUP, 0, t);
	}
	CHECK_EQ(v.pct, 100);
	CHECK_EQ(master(&f), 180);

	/* Båda: tyst, och nivån från före den första knappens steg sparad. */
	key(&v, KEY_VOLUMEDOWN, 1, t);
	CHECK_EQ(v.pct, 94);
	key(&v, KEY_VOLUMEUP, 1, t + 20 * MS);
	CHECK(v.muted);
	CHECK_EQ(v.pct, 100);
	CHECK_EQ(master(&f), 0);
	CHECK_EQ(pk_volume_deadline(&v), t + 20 * MS + 1500 * MS); /* ingen upprepning */
	key(&v, KEY_VOLUMEDOWN, 0, t + 100 * MS);
	key(&v, KEY_VOLUMEUP, 0, t + 100 * MS);
	/* Båda igen medan det är tyst: förblir tyst, fast upp kom först. */
	key(&v, KEY_VOLUMEUP, 1, t + 200 * MS);
	CHECK(!v.muted);
	key(&v, KEY_VOLUMEDOWN, 1, t + 200 * MS);
	CHECK(v.muted);
	CHECK_EQ(master(&f), 0);
	key(&v, KEY_VOLUMEDOWN, 0, t + 300 * MS);
	key(&v, KEY_VOLUMEUP, 0, t + 300 * MS);
	CHECK_EQ(v.pct, 100);
	/* Upp: samma nivå tillbaka, inget steg. */
	key(&v, KEY_VOLUMEUP, 1, t + 600 * MS);
	key(&v, KEY_VOLUMEUP, 0, t + 600 * MS);
	CHECK(!v.muted);
	CHECK_EQ(v.pct, 100);
	CHECK_EQ(master(&f), 180);

	/* Listen göms i tid och skalet väcks inte mer. */
	pk_volume_tick(&v, t + 600 * MS + 1500 * MS);
	CHECK(!pk_volbar_visible(&v.bar));
	CHECK_EQ(pk_volume_deadline(&v), 0);

	/* Någon annan ändrar: fält och lista följer, listen visas inte. */
	fake_set(&f, "PGA1.0 1 Master Playback Volume", 90);
	pk_volume_mixer(&v);
	CHECK_EQ(v.pct, start);
	CHECK_EQ(r.ui.home.vol_pct, start);
	CHECK(!pk_volbar_visible(&v.bar));
	fake_set(&f, "PGA1.0 1 Master Playback Volume", 0);
	pk_volume_mixer(&v);
	CHECK(v.muted);
	CHECK_EQ(v.pct, start); /* sparad till upp */
	fake_set(&f, "PGA1.0 1 Master Playback Volume", 180);
	pk_volume_mixer(&v);
	CHECK(!v.muted);
	CHECK_EQ(v.pct, 100);

	/* Fältet på hemmet visar listen; drag på listen sätter nivån. */
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 0, r.ui.home.vol.x + 10, r.ui.home.vol.y + 10);
	CHECK(pk_ui_touch(&r.ui, &ev));
	CHECK(pk_volbar_visible(&v.bar));
	t = 30000 * MS;
	struct pk_rect tr = v.bar.track;
	int by = v.bar.rect.y + v.bar.rect.h / 2;
	ev = tev(PK_TOUCH_DOWN, 1, tr.x + (tr.w - 1) / 2, by);
	CHECK(pk_volume_touch(&v, &ev, t));
	CHECK_EQ(v.pct, 50);
	CHECK_EQ(master(&f), pk_mixer_from_pct(&v.mx.master, 50));
	ev = tev(PK_TOUCH_MOTION, 1, 0, by);
	CHECK(pk_volume_touch(&v, &ev, t));
	CHECK(v.muted);
	CHECK_EQ(master(&f), 0);
	ev = tev(PK_TOUCH_UP, 1, 0, by);
	CHECK(pk_volume_touch(&v, &ev, t));
	ev = tev(PK_TOUCH_DOWN, 2, 400, 700); /* inte på listen */
	CHECK(!pk_volume_touch(&v, &ev, t));
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "volym-tyst.ppm"), 0);

	/* Kontrollsocketens vol N: som ett drag på listen; 0 är tyst och nästa upp tar tillbaka nivån. */
	int pct0 = v.pct;
	bool muted0 = v.muted;
	CHECK_EQ(pk_volume_set(&v, 40, t), 0);
	CHECK(!v.muted);
	CHECK_EQ(v.pct, 40);
	CHECK_EQ(r.ui.home.vol_pct, 40);
	CHECK_EQ(master(&f), pk_mixer_from_pct(&v.mx.master, 40));
	CHECK(pk_volbar_visible(&v.bar));
	CHECK_EQ(pk_volume_set(&v, 0, t), 0);
	CHECK(v.muted);
	CHECK_EQ(master(&f), 0);
	CHECK_EQ(pk_volume_set(&v, 250, t), 0);
	CHECK_EQ(v.pct, 100);
	pk_volume_set(&v, 0, t);
	struct input_event up = iev(EV_KEY, KEY_VOLUMEUP, 1);
	pk_volume_input(&v, &up, t);
	up.value = 0;
	pk_volume_input(&v, &up, t);
	CHECK(!v.muted);
	CHECK_EQ(v.pct, 100);
	pk_volume_set(&v, muted0 ? 0 : pct0, t); /* som förut för resten */
	v.pct = pct0;
	pk_volume_tick(&v, t + 10000 * MS);

	/* Uttaget: in = högtalaren av och hörlurarna på (alla kanaler), ut = tvärtom. */
	struct input_event sw = iev(EV_SW, SW_HEADPHONE_INSERT, 1);
	pk_volume_input(&v, &sw, t);
	CHECK_EQ(fake_by_name(&f, "Speaker Playback Switch")->val[0], 0);
	CHECK_EQ(fake_by_name(&f, "Speaker Channel Switch")->val[1], 0);
	CHECK_EQ(fake_by_name(&f, "HP Playback Switch")->val[0], 1);
	CHECK_EQ(fake_by_name(&f, "HP Channel Switch")->val[0], 1);
	CHECK_EQ(fake_by_name(&f, "HP Channel Switch")->val[1], 1);
	int w = f.writes;
	pk_volume_input(&v, &sw, t); /* samma läge: inget skrivs */
	CHECK_EQ(f.writes, w);
	sw.value = 0;
	pk_volume_input(&v, &sw, t);
	CHECK_EQ(fake_by_name(&f, "Speaker Playback Switch")->val[0], 1);
	CHECK_EQ(fake_by_name(&f, "Speaker Channel Switch")->val[0], 1);
	CHECK_EQ(fake_by_name(&f, "HP Playback Switch")->val[0], 0);
	CHECK_EQ(fake_by_name(&f, "HP Channel Switch")->val[1], 0);
	/* Andra brytare: ingenting. */
	w = f.writes;
	sw = iev(EV_SW, SW_LID, 1);
	pk_volume_input(&v, &sw, t);
	CHECK_EQ(f.writes, w);

	/* Falsk ström: ett tryck som hålls, sedan SYN_DROPPED där släppet försvann. Allt till nästa
	 * SYN_REPORT slängs, och knapparna läses om; på en pipe går EVIOCGKEY inte, så de räknas som
	 * släppta och upprepningen slutar. */
	int p[2];
	CHECK_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
	bool dropped = false;
	t = 40000 * MS;
	struct input_event st[] = {
		iev(EV_KEY, KEY_VOLUMEUP, 1), iev(EV_SYN, SYN_REPORT, 0),
		iev(EV_SYN, SYN_DROPPED, 0), iev(EV_KEY, KEY_VOLUMEDOWN, 1), iev(EV_SYN, SYN_REPORT, 0),
	};
	CHECK_EQ(write(p[1], st, 2 * sizeof(st[0])), (long long)(2 * sizeof(st[0])));
	int before = v.pct;
	CHECK_EQ(pk_volume_read(&v, p[0], &dropped, t), 0);
	CHECK(!v.muted);
	CHECK(v.pct > before);
	CHECK_EQ(pk_volume_deadline(&v), t + 400 * MS); /* upprepning väntar */
	/* SYN_DROPPED och ett tryck i samma läsning som det trasiga paketet, SYN_REPORT i nästa. */
	CHECK_EQ(write(p[1], st + 2, 2 * sizeof(st[0])), (long long)(2 * sizeof(st[0])));
	int pct = v.pct;
	CHECK_EQ(pk_volume_read(&v, p[0], &dropped, t + 100 * MS), 0);
	CHECK(dropped);
	CHECK_EQ(v.pct, pct); /* ned-trycket i det trasiga paketet räknas inte */
	CHECK_EQ(write(p[1], st + 4, sizeof(st[0])), (long long)sizeof(st[0]));
	CHECK_EQ(pk_volume_read(&v, p[0], &dropped, t + 200 * MS), 0);
	CHECK(!dropped);
	CHECK(!v.keys.up && !v.keys.down);
	CHECK_EQ(pk_volume_deadline(&v), t + 1500 * MS); /* bara listen kvar */
	/* Efter resync fungerar knapparna som vanligt. */
	CHECK_EQ(write(p[1], st, sizeof(st[0])), (long long)sizeof(st[0]));
	CHECK_EQ(pk_volume_read(&v, p[0], &dropped, t + 300 * MS), 0);
	CHECK_EQ(v.pct, pct + 6);
	CHECK_EQ(pk_volume_deadline(&v), t + 700 * MS);
	/* Enheten stängs med knappen nere: släppt, ingen upprepning för evigt. */
	close(p[1]);
	CHECK_EQ(pk_volume_read(&v, p[0], &dropped, t + 400 * MS), -1);
	close(p[0]);
	pk_volume_keys_lost(&v, t + 400 * MS);
	CHECK(!v.keys.up);
	CHECK_EQ(pk_volume_deadline(&v), t + 300 * MS + 1500 * MS);

	fake_finish(&f, &v.mx);
	rig_close(&r);
}

static int meta_presses;

static void on_meta_press(void *data)
{
	(void)data;
	meta_presses++;
}

/* Windows-knappens enhet: tryck ned räknas, upprepning, släpp, andra tangenter och det som
 * kommer efter SYN_DROPPED (till SYN_REPORT) gör det inte; stängd enhet = -1. */
static void test_metakey(void)
{
	int p[2];
	CHECK_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
	struct input_event ev[] = {
		{ .type = EV_KEY, .code = KEY_LEFTMETA, .value = 1 },
		{ .type = EV_SYN, .code = SYN_REPORT },
		{ .type = EV_KEY, .code = KEY_LEFTMETA, .value = 2 },
		{ .type = EV_KEY, .code = KEY_LEFTMETA, .value = 0 },
		{ .type = EV_KEY, .code = 561, .value = 1 },
		{ .type = EV_SYN, .code = SYN_REPORT },
		{ .type = EV_SYN, .code = SYN_DROPPED },
		{ .type = EV_KEY, .code = KEY_LEFTMETA, .value = 1 },
		{ .type = EV_SYN, .code = SYN_REPORT },
		{ .type = EV_KEY, .code = KEY_LEFTMETA, .value = 0 },
		{ .type = EV_KEY, .code = KEY_LEFTMETA, .value = 1 },
		{ .type = EV_SYN, .code = SYN_REPORT },
	};
	CHECK_EQ(write(p[1], ev, sizeof(ev)), (long)sizeof(ev));
	bool dropped = false;
	meta_presses = 0;
	CHECK_EQ(pk_metakey_read(p[0], &dropped, on_meta_press, NULL), 0);
	CHECK_EQ(meta_presses, 2);
	CHECK(!dropped);
	close(p[1]);
	CHECK_EQ(pk_metakey_read(p[0], &dropped, on_meta_press, NULL), -1);
	close(p[0]);
	/* En enhet som inte finns. */
	CHECK_EQ(pk_metakey_open("/finns/inte", NULL, 0, NULL), -1);
}

/* ---- Ljudvakten ---- */

static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

static void status(const char *path, const char *state, unsigned long hw)
{
	char text[512];
	snprintf(text, sizeof(text),
		 "state: %s\nowner_pid   : 4242\ntrigger_time: 100.000000000\ntstamp      : 0.000000000\n"
		 "delay       : 1024\navail       : 7168\navail_max   : 8192\n-----\n    hw_ptr      : %lu\n"
		 "    appl_ptr    : %lu\n", state, hw, hw + 1024);
	write_file(path, text);
}

/* Falska steg: varje anrop blir ett ord i calls, i ordning. */
static struct {
	char calls[512];
	int holders;   /* så många håller kortet: pid 1 … holders */
	int hold_term; /* så många finns kvar efter SIGTERM (resten gick) */
	int scans;     /* skanningar av /proc */
	bool mixer_fail; /* mixern går inte att öppna */
	int first;       /* hung med first */
	struct pk_audio *restart; /* hung startar om den här */
	bool ready;
	pid_t next_pid;
	int hung;
} F;

static void call(const char *w)
{
	size_t n = strlen(F.calls);
	snprintf(F.calls + n, sizeof(F.calls) - n, "%s%s", n ? "," : "", w);
}

static void f_mixer_close(void *d) { (void)d; call("mixer-close"); }
static bool f_mixer_open(void *d) { (void)d; call("mixer-open"); return !F.mixer_fail; }
static void f_release(void *d) { (void)d; call("release"); }
static int f_holders(void *d, struct pk_audio_holder *out, int max)
{
	(void)d;
	F.scans++;
	for (int i = 0; i < F.holders && i < max; i++)
		out[i] = (struct pk_audio_holder){ i + 1, 0 };
	return F.holders;
}
/* Signalen gäller alla på en gång: ett ord per signal, inte per hållare. */
static void f_signal(void *d, const struct pk_audio_holder *h, int sig)
{
	(void)d;
	if (h->pid != 1)
		return;
	call(sig == SIGTERM ? "term" : "kill");
	F.holders = sig == SIGTERM ? F.hold_term : 0;
}
static bool f_alive(void *d, pid_t pid) { (void)d; return pid <= F.holders; }
static pid_t f_spawn(void *d, char *const argv[])
{
	(void)d;
	char w[128] = "";
	/* argv[0] är /usr/sbin/NAMN om det finns där, annars NAMN: bara namnet i calls. */
	const char *slash = strrchr(argv[0], '/');
	CHECK(!slash || (!strncmp(argv[0], "/usr/sbin/", 10) && access(argv[0], X_OK) == 0));
	for (int i = 0; argv[i]; i++)
		snprintf(w + strlen(w), sizeof(w) - strlen(w), "%s%s", i ? " " : "", i || !slash ? argv[i] : slash + 1);
	call(w);
	return F.next_pid ? F.next_pid++ : -1;
}
static pid_t f_write(void *d, const char *path, const char *text)
{
	(void)d;
	char w[256];
	snprintf(w, sizeof(w), "write %s %s", path, text);
	call(w);
	return F.next_pid ? F.next_pid++ : -1;
}
static bool f_card_ready(void *d) { (void)d; return F.ready; }
/* Som main: hänget startar om ljudet om F.restart pekar på vakten. */
static void f_hung(void *d, uint64_t now, bool first)
{
	(void)d;
	F.hung++;
	F.first += first;
	if (F.restart)
		pk_audio_restart(F.restart, now);
}

static const struct pk_audio_ops fake_ops = { .mixer_close = f_mixer_close, .mixer_open = f_mixer_open,
					     .release = f_release, .holders = f_holders, .signal = f_signal,
					     .alive = f_alive, .spawn = f_spawn, .write = f_write, .card_ready = f_card_ready,
					     .hung = f_hung };

static void test_audio_parse(void)
{
	unsigned long hw;
	CHECK_EQ(pk_audio_parse_status("closed\n", &hw), PK_PCM_CLOSED);
	CHECK_EQ(hw, 0);
	CHECK_EQ(pk_audio_parse_status("state: RUNNING\nowner_pid   : 1\n-----\n    hw_ptr      : 1368064\n", &hw),
		 PK_PCM_RUNNING);
	CHECK_EQ(hw, 1368064);
	CHECK_EQ(pk_audio_parse_status("state: PREPARED\nhw_ptr      : 0\n", &hw), PK_PCM_OPEN);
	CHECK_EQ(pk_audio_parse_status("state: XRUN\nhw_ptr      : 77\n", &hw), PK_PCM_OPEN);
	CHECK_EQ(hw, 77);
	CHECK_EQ(pk_audio_parse_status("access: RW_INTERLEAVED\n", &hw), PK_PCM_OPEN);
}

/* Upptäckten: RUNNING med samma hw_ptr i mer än 2 s, lästa var 1 s medan något spelar. */
static void test_audio_detect(void)
{
	char root[] = "audio_XXXXXX", dir[64], path[128];
	CHECK(mkdtemp(root) != NULL);
	snprintf(dir, sizeof(dir), "%s/card0", root);
	mkdir(dir, 0700);
	snprintf(path, sizeof(path), "%s/pcm0p", dir);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/pcm0p/sub0", dir);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/pcm0p/sub0/status", dir);
	write_file(path, "closed\n");

	memset(&F, 0, sizeof(F));
	struct pk_audio a;
	FILE *log = fopen("/dev/null", "w");
	pk_audio_init(&a, &fake_ops, NULL, log);
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_audio_deadline(&a), 0); /* inget kort: ingen vakt */
	pk_audio_set_card(&a, dir, t);
	CHECK_EQ(pk_audio_deadline(&a), t); /* läses direkt */

	/* Utan inotify: i vila var 5 s. */
	pk_audio_tick(&a, t);
	CHECK(!a.active);
	CHECK_EQ(pk_audio_deadline(&a), t + PK_AUDIO_IDLE_MS * MS);

	/* Spelar och hw_ptr rör sig: läses var 1 s, inget häng. */
	t += PK_AUDIO_IDLE_MS * MS;
	for (int i = 0; i < 6; i++) {
		status(path, "RUNNING", 1000 + 1024 * i);
		pk_audio_tick(&a, t + i * 1000 * MS);
		CHECK_EQ(pk_audio_deadline(&a), t + (i + 1) * 1000 * MS);
	}
	CHECK_EQ(F.hung, 0);

	/* hw_ptr står still: 0, 1, 2 s är inte mer än 2 s; vid 3 s har det hängt sig, en gång. */
	t += 6000 * MS;
	status(path, "RUNNING", 1368064);
	pk_audio_tick(&a, t);
	pk_audio_tick(&a, t + 1000 * MS);
	pk_audio_tick(&a, t + 2000 * MS);
	CHECK_EQ(F.hung, 0);
	pk_audio_tick(&a, t + 3000 * MS);
	CHECK_EQ(F.hung, 1);
	pk_audio_tick(&a, t + 4000 * MS);
	CHECK_EQ(F.hung, 1); /* börjar räkna om */

	/* Still men inte RUNNING (paus): inget häng, och läses var 5 s i stället för var 1 s. */
	t += 10000 * MS;
	status(path, "PAUSED", 500);
	for (int i = 0; i < 5; i++) {
		pk_audio_tick(&a, t + i * 1000 * MS);
		CHECK_EQ(pk_audio_deadline(&a), t + PK_AUDIO_IDLE_MS * MS);
	}
	CHECK_EQ(F.hung, 1);
	CHECK(a.active);
	CHECK(!pk_audio_playing(&a));

	/* Stängd: vila igen. */
	t += 10000 * MS;
	write_file(path, "closed\n");
	pk_audio_tick(&a, t);
	CHECK(!a.active);

	/* Med inotify: i vila ingen väckning alls; en pcm för uppspelning som öppnas väcker. */
	char snd[64], node[96];
	snprintf(snd, sizeof(snd), "%s/snd", root);
	mkdir(snd, 0700);
	snprintf(node, sizeof(node), "%s/pcmC0D0c", snd);
	write_file(node, "");
	snprintf(node, sizeof(node), "%s/pcmC0D0p", snd);
	write_file(node, "");
	int ifd = pk_audio_watch(&a, snd);
	CHECK(ifd >= 0);
	CHECK_EQ(pk_audio_deadline(&a), 0);
	snprintf(node, sizeof(node), "%s/pcmC0D0c", snd);
	close(open(node, O_RDONLY)); /* inspelning: inget */
	pk_audio_inotify(&a, t);
	CHECK_EQ(pk_audio_deadline(&a), 0);
	snprintf(node, sizeof(node), "%s/pcmC0D0p", snd);
	int fd = open(node, O_RDONLY);
	pk_audio_inotify(&a, t);
	CHECK_EQ(pk_audio_deadline(&a), t + 1000 * MS);
	status(path, "RUNNING", 1);
	pk_audio_tick(&a, t + 1000 * MS);
	CHECK(a.active);
	CHECK(pk_audio_playing(&a));
	CHECK_EQ(pk_audio_deadline(&a), t + 2000 * MS);
	close(fd);
	write_file(path, "closed\n");
	pk_audio_tick(&a, t + 2000 * MS);
	CHECK_EQ(pk_audio_deadline(&a), 0);

	/* Katalogen försvinner (IN_IGNORED): läses direkt, sedan som utan inotify tills den finns
	 * igen och bevakas på nytt. */
	snprintf(node, sizeof(node), "rm -rf %s", snd);
	CHECK_EQ(system(node), 0);
	pk_audio_inotify(&a, t + 2200 * MS);
	CHECK(!a.watching);
	CHECK_EQ(pk_audio_deadline(&a), t + 2200 * MS);
	pk_audio_tick(&a, t + 2200 * MS); /* inget öppet, katalogen finns inte: var 5 s */
	CHECK_EQ(pk_audio_deadline(&a), t + 2200 * MS + PK_AUDIO_IDLE_MS * MS);
	CHECK_EQ(mkdir(snd, 0700), 0);
	pk_audio_tick(&a, t + 2200 * MS + PK_AUDIO_IDLE_MS * MS);
	CHECK(a.watching);
	CHECK_EQ(pk_audio_deadline(&a), 0);
	snprintf(node, sizeof(node), "%s/pcmC0D0p", snd);
	write_file(node, ""); /* öppnas: väcker */
	pk_audio_inotify(&a, t + 8000 * MS);
	CHECK_EQ(pk_audio_deadline(&a), t + 9000 * MS);
	t += 10000 * MS;

	/* Medan omstarten pågår läses inget: hänget räknas inte. */
	status(path, "RUNNING", 1);
	pk_audio_inotify(&a, t); /* inget nytt */
	F.next_pid = 100;
	CHECK_EQ(pk_audio_restart(&a, t + 3000 * MS), 0);
	for (int i = 4; i < 10; i++)
		pk_audio_tick(&a, t + i * 1000 * MS);
	CHECK_EQ(F.hung, 1);

	pk_audio_finish(&a);
	fclose(log);
	char cmd[128];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* --verbose: en öppnad pcm:s hw_params loggas en gång (inte innan de är satta), igen efter stängd. */
static void test_audio_params_log(void)
{
	char root[] = "params_XXXXXX", path[128], params[128];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/pcm0p", root);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/pcm0p/sub0", root);
	mkdir(path, 0700);
	snprintf(params, sizeof(params), "%s/pcm0p/sub0/hw_params", root);
	snprintf(path, sizeof(path), "%s/pcm0p/sub0/status", root);
	for (int verbose = 0; verbose < 2; verbose++) {
		char *buf = NULL;
		size_t len = 0;
		FILE *log = open_memstream(&buf, &len);
		memset(&F, 0, sizeof(F));
		struct pk_audio a;
		pk_audio_init(&a, &fake_ops, NULL, log);
		a.verbose = verbose;
		uint64_t t = 1000 * MS;
		write_file(path, "closed\n");
		write_file(params, "closed\n");
		pk_audio_set_card(&a, root, t);
		pk_audio_tick(&a, t);
		status(path, "SETUP", 0); /* öppen, inga parametrar än */
		t += PK_AUDIO_IDLE_MS * MS;
		pk_audio_tick(&a, t);
		t += (PK_AUDIO_IDLE_MS - 1000) * MS; /* öppen utan att spela: nästa läsning efter 5 s */
		write_file(params, "access: MMAP_INTERLEAVED\nformat: S16_LE\nsubformat: STD\nchannels: 2\n"
				   "rate: 48000 (48000/1)\nperiod_size: 960\nbuffer_size: 7680\n");
		for (int i = 1; i <= 3; i++) {
			status(path, "RUNNING", 1024 * i);
			pk_audio_tick(&a, t + i * 1000 * MS);
		}
		write_file(path, "closed\n");
		pk_audio_tick(&a, t + 4000 * MS);
		status(path, "RUNNING", 1); /* öppnas igen: nästa läsning i vila */
		pk_audio_tick(&a, t + 4000 * MS + PK_AUDIO_IDLE_MS * MS);
		fflush(log);
		int lines = 0;
		for (const char *c = buf; (c = strstr(c, "period_size: 960,buffer_size: 7680")); c++)
			lines++;
		CHECK_EQ(lines, verbose ? 2 : 0);
		if (verbose)
			CHECK(strstr(buf, "pcm0p/sub0: access: MMAP_INTERLEAVED,format: S16_LE,") != NULL);
		fclose(log);
		free(buf);
	}
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Omstarten: release, döda, modprobe -r, modprobe, kortet, alsactl restore, mixern igen. */
static void test_audio_restart(void)
{
	memset(&F, 0, sizeof(F));
	struct pk_audio a;
	FILE *log = fopen("/dev/null", "w");
	pk_audio_init(&a, &fake_ops, NULL, log);
	uint64_t t = 1000 * MS;
	F.next_pid = 100;
	F.holders = 2; /* pkspelare släpper inte, en app håller kortet */
	F.hold_term = 1; /* den ena går inte på SIGTERM */
	CHECK(!pk_audio_busy(&a));
	CHECK_EQ(pk_audio_restart(&a, t), 0);
	CHECK(pk_audio_busy(&a));
	CHECK_EQ(pk_audio_restart(&a, t), -1);
	CHECK(!strcmp(F.calls, "mixer-close,release"));
	CHECK_EQ(pk_audio_deadline(&a), t + PK_AUDIO_STEP_MS * MS);

	/* pkspelare får PK_AUDIO_RELEASE_MS på sig, sedan SIGTERM, efter PK_AUDIO_TERM_MS SIGKILL. */
	pk_audio_tick(&a, t + PK_AUDIO_STEP_MS * MS);
	pk_audio_tick(&a, t + (PK_AUDIO_RELEASE_MS - 1) * MS);
	CHECK(!strcmp(F.calls, "mixer-close,release"));
	t += PK_AUDIO_RELEASE_MS * MS;
	pk_audio_tick(&a, t);
	CHECK(!strcmp(F.calls, "mixer-close,release,term"));
	pk_audio_tick(&a, t + PK_AUDIO_STEP_MS * MS);
	CHECK_EQ(a.step, PK_AUDIO_TERM);
	t += PK_AUDIO_TERM_MS * MS;
	pk_audio_tick(&a, t);
	CHECK(!strcmp(F.calls, "mixer-close,release,term,kill"));
	/* Alla har gått: modprobe -r vid nästa koll. */
	pk_audio_tick(&a, t + PK_AUDIO_STEP_MS * MS);
	CHECK(!strcmp(F.calls, "mixer-close,release,term,kill,modprobe -r " PK_AUDIO_MODULE));
	CHECK_EQ(a.step, PK_AUDIO_RMMOD);
	/* /proc skannades vid start, vid SIGTERM och vid SIGKILL; däremellan bara de kända pid:arna. */
	CHECK_EQ(F.scans, 3);
	CHECK_EQ(a.child, 100);
	CHECK_EQ(pk_audio_deadline(&a), t + PK_AUDIO_STEP_MS * MS + PK_AUDIO_EXEC_MS * MS);

	/* Ett annat barn: inte omstartens. modprobe -r klar: modprobe. */
	CHECK(!pk_audio_child(&a, 55, 0, t));
	CHECK(pk_audio_child(&a, 100, 0, t + 300 * MS));
	CHECK_EQ(a.child, 101);
	CHECK(!pk_audio_child(&a, 100, 0, t));
	/* modprobe klar, kortet inte där än: väntar, var 200 ms. */
	CHECK(pk_audio_child(&a, 101, 0, t + 400 * MS));
	CHECK_EQ(a.step, PK_AUDIO_CARD);
	CHECK_EQ(pk_audio_deadline(&a), t + 600 * MS);
	pk_audio_tick(&a, t + 600 * MS);
	CHECK_EQ(a.step, PK_AUDIO_CARD);
	F.ready = true;
	pk_audio_tick(&a, t + 800 * MS);
	CHECK_EQ(a.step, PK_AUDIO_RESTORE);
	CHECK(!strstr(F.calls, "mixer-open"));
	CHECK(pk_audio_child(&a, 102, 0, t + 900 * MS));
	CHECK(!pk_audio_busy(&a));
	CHECK(!strcmp(F.calls, "mixer-close,release,term,kill,modprobe -r " PK_AUDIO_MODULE
			       ",modprobe " PK_AUDIO_MODULE ",alsactl restore,mixer-open"));
	CHECK_EQ(a.failed, 0);

	/* Ingen håller kortet: direkt till modprobe -r. Allt går fel: varje steg tas ändå, och mixern
	 * öppnas på slutet. */
	F.calls[0] = 0;
	F.ready = false;
	t += 10000 * MS;
	CHECK_EQ(pk_audio_restart(&a, t), 0);
	pk_audio_tick(&a, t + PK_AUDIO_STEP_MS * MS);
	CHECK_EQ(a.step, PK_AUDIO_RMMOD);
	CHECK(pk_audio_child(&a, a.child, 1 << 8, t + 200 * MS)); /* status 1 */
	CHECK_EQ(a.step, PK_AUDIO_MODPROBE);
	/* modprobe svarar inte: går vidare efter PK_AUDIO_EXEC_MS. */
	pk_audio_tick(&a, t + 200 * MS + PK_AUDIO_EXEC_MS * MS - 1);
	CHECK_EQ(a.step, PK_AUDIO_MODPROBE);
	t += 200 * MS + PK_AUDIO_EXEC_MS * MS;
	pk_audio_tick(&a, t);
	CHECK_EQ(a.step, PK_AUDIO_CARD);
	/* Kortet kommer aldrig: alsactl efter PK_AUDIO_CARD_MS, som inte går att starta. */
	F.next_pid = 0;
	pk_audio_tick(&a, t + PK_AUDIO_CARD_MS * MS);
	CHECK(!pk_audio_busy(&a));
	CHECK_EQ(a.failed, 4);
	CHECK(!strcmp(F.calls, "mixer-close,release,modprobe -r " PK_AUDIO_MODULE ",modprobe " PK_AUDIO_MODULE
			       ",alsactl restore,mixer-open"));
	CHECK_EQ(pk_audio_deadline(&a), 0); /* ingen vakt (inget kort), mixern öppen */

	/* Mixern går inte att öppna efter omstarten: nytt försök efter 30 s, och direkt när en pcm
	 * öppnas. */
	F.calls[0] = 0;
	F.ready = true;
	F.next_pid = 200;
	F.mixer_fail = true;
	t += 100000 * MS;
	CHECK_EQ(pk_audio_restart(&a, t), 0);
	pk_audio_tick(&a, t + PK_AUDIO_STEP_MS * MS);
	CHECK(pk_audio_child(&a, a.child, 0, t + 200 * MS));
	CHECK(pk_audio_child(&a, a.child, 0, t + 300 * MS));
	CHECK(pk_audio_child(&a, a.child, 0, t + 400 * MS));
	CHECK(!pk_audio_busy(&a));
	CHECK_EQ(a.failed, 1);
	t += 400 * MS;
	CHECK_EQ(pk_audio_deadline(&a), t + PK_AUDIO_MIXER_RETRY_MS * MS);
	F.calls[0] = 0;
	pk_audio_tick(&a, t + PK_AUDIO_MIXER_RETRY_MS * MS - 1);
	CHECK(!strcmp(F.calls, ""));
	pk_audio_tick(&a, t + PK_AUDIO_MIXER_RETRY_MS * MS);
	CHECK(!strcmp(F.calls, "mixer-open"));
	t += PK_AUDIO_MIXER_RETRY_MS * MS;
	CHECK_EQ(pk_audio_deadline(&a), t + PK_AUDIO_MIXER_RETRY_MS * MS);
	/* En pcm öppnas (inotify): försök nu, och nu går det. */
	char snd[] = "snd_XXXXXX", node[64];
	CHECK(mkdtemp(snd) != NULL);
	CHECK(pk_audio_watch(&a, snd) >= 0);
	snprintf(node, sizeof(node), "%s/pcmC0D0p", snd);
	write_file(node, "");
	F.mixer_fail = false;
	pk_audio_inotify(&a, t + 5000 * MS);
	CHECK_EQ(pk_audio_deadline(&a), t + 5000 * MS);
	pk_audio_tick(&a, t + 5000 * MS);
	CHECK(!strcmp(F.calls, "mixer-open,mixer-open"));
	CHECK_EQ(a.mixer_retry, 0);
	CHECK_EQ(pk_audio_deadline(&a), 0);
	pk_audio_finish(&a);
	remove(node);
	rmdir(snd);
	fclose(log);
}

/* Modulen ur en falsk sysfs: kortets enhet (maskindrivrutinen) har ljudprocessorn som förälder. */
static void test_audio_module(void)
{
	char root[] = "sys_XXXXXX", p[256], t[256];
	CHECK(mkdtemp(root) != NULL);
	const char *dirs[] = { "module", "module/snd_intel_sst_acpi", "module/snd_soc_sst_bytcr_rt5640",
			       "drivers", "devices", "devices/80860F28:00", "devices/80860F28:00/bytcr_rt5640",
			       "devices/lone", "class", "class/sound", "class/sound/card0", "class/sound/card1",
			       "class/sound/card2", "class/sound/card3", "class/sound/card4", "class/sound/card5",
			       "module/pcieportdrv", "module/snd_sof_pci_intel_tgl", "devices/pci0",
			       "devices/pci0/usb1", "devices/sof" };
	for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", root, dirs[i]);
		CHECK_EQ(mkdir(p, 0700), 0);
	}
	/* Drivrutinerna: katalog med module -> ../../module/NAMN. */
	const char *drv[][2] = { { "intel_sst_acpi", "snd_intel_sst_acpi" }, { "bytcr_rt5640", "snd_soc_sst_bytcr_rt5640" },
				 { "pcieport", "pcieportdrv" }, { "sof-audio-pci", "snd_sof_pci_intel_tgl" } };
	for (int i = 0; i < 4; i++) {
		snprintf(p, sizeof(p), "%s/drivers/%s", root, drv[i][0]);
		mkdir(p, 0700);
		snprintf(p, sizeof(p), "%s/drivers/%s/module", root, drv[i][0]);
		snprintf(t, sizeof(t), "../../module/%s", drv[i][1]);
		CHECK_EQ(symlink(t, p), 0);
	}
	snprintf(p, sizeof(p), "%s/devices/80860F28:00/driver", root);
	CHECK_EQ(symlink("../../drivers/intel_sst_acpi", p), 0);
	snprintf(p, sizeof(p), "%s/devices/80860F28:00/bytcr_rt5640/driver", root);
	CHECK_EQ(symlink("../../../drivers/bytcr_rt5640", p), 0);
	snprintf(p, sizeof(p), "%s/devices/lone/driver", root);
	CHECK_EQ(symlink("../../drivers/bytcr_rt5640", p), 0);
	/* card0: förälderns modul. card1: bara enhetens egen, som inte är en ljudprocessor. card2: ingen
	 * modul alls (inbyggd). card3: ingen enhet. card4: en orelaterad förälder (pcieport). card5:
	 * enhetens egen är en SOF-modul. */
	snprintf(p, sizeof(p), "%s/class/sound/card0/device", root);
	CHECK_EQ(symlink("../../../devices/80860F28:00/bytcr_rt5640", p), 0);
	snprintf(p, sizeof(p), "%s/class/sound/card1/device", root);
	CHECK_EQ(symlink("../../../devices/lone", p), 0);
	snprintf(p, sizeof(p), "%s/class/sound/card2/device", root);
	CHECK_EQ(symlink("../../../devices", p), 0);
	snprintf(p, sizeof(p), "%s/devices/pci0/driver", root);
	CHECK_EQ(symlink("../../drivers/pcieport", p), 0);
	snprintf(p, sizeof(p), "%s/class/sound/card4/device", root);
	CHECK_EQ(symlink("../../../devices/pci0/usb1", p), 0);
	snprintf(p, sizeof(p), "%s/devices/sof/driver", root);
	CHECK_EQ(symlink("../../drivers/sof-audio-pci", p), 0);
	snprintf(p, sizeof(p), "%s/class/sound/card5/device", root);
	CHECK_EQ(symlink("../../../devices/sof", p), 0);

	char mod[PK_AUDIO_MODULE_MAX] = "";
	snprintf(p, sizeof(p), "%s/class/sound/card0", root);
	CHECK_EQ(pk_audio_find_module(p, mod, sizeof(mod)), 0);
	CHECK(!strcmp(mod, "snd_intel_sst_acpi"));
	/* card1: föräldern har ingen drivrutin, enhetens egen är ingen ljudprocessor: ingen. */
	snprintf(p, sizeof(p), "%s/class/sound/card1", root);
	CHECK_EQ(pk_audio_find_module(p, mod, sizeof(mod)), -1);
	snprintf(p, sizeof(p), "%s/class/sound/card2", root);
	CHECK_EQ(pk_audio_find_module(p, mod, sizeof(mod)), -1);
	snprintf(p, sizeof(p), "%s/class/sound/card3", root);
	CHECK_EQ(pk_audio_find_module(p, mod, sizeof(mod)), -1);
	snprintf(p, sizeof(p), "%s/class/sound/card4", root);
	CHECK_EQ(pk_audio_find_module(p, mod, sizeof(mod)), -1);
	snprintf(p, sizeof(p), "%s/class/sound/card5", root);
	CHECK_EQ(pk_audio_find_module(p, mod, sizeof(mod)), 0);
	CHECK(!strcmp(mod, "snd_sof_pci_intel_tgl"));
	snprintf(p, sizeof(p), "%s/class/sound/card0", root);
	CHECK_EQ(pk_audio_find_module(p, mod, 5), -1); /* får inte plats */

	/* SST: enheten, drivrutinens katalog (realpath) och maskindrivrutinen ur sysfs. */
	char dev[PK_AUDIO_DEV_MAX] = "", dsp[PK_AUDIO_PATH_MAX] = "", mach[PK_AUDIO_MODULE_MAX] = "", want[256];
	CHECK_EQ(pk_audio_find_sst(p, dev, sizeof(dev), dsp, sizeof(dsp), mach, sizeof(mach)), 0);
	CHECK(!strcmp(dev, "80860F28:00"));
	char *real = realpath(root, NULL);
	snprintf(want, sizeof(want), "%s/drivers/intel_sst_acpi", real);
	free(real);
	CHECK(!strcmp(dsp, want));
	CHECK(!strcmp(mach, "snd_soc_sst_bytcr_rt5640"));
	CHECK_EQ(pk_audio_find_sst(p, dev, 5, dsp, sizeof(dsp), mach, sizeof(mach)), -1); /* får inte plats */
	/* SOF, ingen förälder med drivrutin, ingen enhet: inte SST. */
	for (int c = 1; c <= 5; c++) {
		snprintf(p, sizeof(p), "%s/class/sound/card%d", root, c);
		CHECK_EQ(pk_audio_find_sst(p, dev, sizeof(dev), dsp, sizeof(dsp), mach, sizeof(mach)), -1);
	}
	/* Maskindrivrutinen syns inte (inbyggd): SST ändå, utan modul. */
	snprintf(p, sizeof(p), "%s/devices/80860F28:00/bytcr_rt5640/driver", root);
	CHECK_EQ(unlink(p), 0);
	snprintf(p, sizeof(p), "%s/class/sound/card0", root);
	CHECK_EQ(pk_audio_find_sst(p, dev, sizeof(dev), dsp, sizeof(dsp), mach, sizeof(mach)), 0);
	CHECK(!strcmp(mach, ""));

	/* Omstarten laddar om den modul som står i a.module. */
	memset(&F, 0, sizeof(F));
	struct pk_audio a;
	pk_audio_init(&a, &fake_ops, NULL, NULL);
	CHECK(!strcmp(a.module, PK_AUDIO_MODULE));
	snprintf(a.module, sizeof(a.module), "snd_intel_sst_acpi");
	F.next_pid = 100;
	F.ready = true;
	CHECK_EQ(pk_audio_restart(&a, 1000 * MS), 0);
	pk_audio_tick(&a, 1100 * MS);
	CHECK(pk_audio_child(&a, 100, 0, 1200 * MS));
	CHECK(pk_audio_child(&a, 101, 0, 1300 * MS));
	CHECK(pk_audio_child(&a, 102, 0, 1400 * MS));
	CHECK(!strcmp(F.calls, "mixer-close,release,modprobe -r snd_intel_sst_acpi,modprobe snd_intel_sst_acpi,"
			       "alsactl restore,mixer-open"));

	/* SST: maskindrivrutinen ur, ljudprocessorn unbind och bind, maskindrivrutinen in. */
	memset(&F, 0, sizeof(F));
	pk_audio_init(&a, &fake_ops, NULL, NULL);
	snprintf(a.module, sizeof(a.module), "snd_soc_sst_bytcr_rt5640");
	snprintf(a.dsp_dev, sizeof(a.dsp_dev), "80860F28:00");
	snprintf(a.dsp_drv, sizeof(a.dsp_drv), "/sys/bus/platform/drivers/intel_sst_acpi");
	F.next_pid = 100;
	F.ready = true;
	CHECK_EQ(pk_audio_restart(&a, 1000 * MS), 0);
	pk_audio_tick(&a, 1100 * MS);
	CHECK_EQ(a.step, PK_AUDIO_RMMOD);
	CHECK(pk_audio_child(&a, 100, 0, 1200 * MS));
	CHECK_EQ(a.step, PK_AUDIO_UNBIND);
	CHECK(pk_audio_child(&a, 101, 0, 1300 * MS));
	CHECK_EQ(a.step, PK_AUDIO_BIND);
	CHECK(pk_audio_child(&a, 102, 0, 1400 * MS));
	CHECK(pk_audio_child(&a, 103, 0, 1500 * MS));
	CHECK(pk_audio_child(&a, 104, 0, 1600 * MS));
	CHECK(!pk_audio_busy(&a));
	CHECK_EQ(a.failed, 0);
	CHECK(!strcmp(F.calls, "mixer-close,release,modprobe -r snd_soc_sst_bytcr_rt5640,"
			       "write /sys/bus/platform/drivers/intel_sst_acpi/unbind 80860F28:00,"
			       "write /sys/bus/platform/drivers/intel_sst_acpi/bind 80860F28:00,"
			       "modprobe snd_soc_sst_bytcr_rt5640,alsactl restore,mixer-open"));
	/* Unbind går fel och bind hänger: räknas, nästa steg ändå. Utan maskindrivrutin: bara unbind/bind. */
	memset(&F, 0, sizeof(F));
	a.module[0] = 0;
	F.next_pid = 200;
	F.ready = true;
	CHECK_EQ(pk_audio_restart(&a, 10000 * MS), 0);
	pk_audio_tick(&a, 10100 * MS);
	CHECK_EQ(a.step, PK_AUDIO_UNBIND);
	CHECK(pk_audio_child(&a, 200, 1 << 8, 10200 * MS));
	CHECK_EQ(a.step, PK_AUDIO_BIND);
	pk_audio_tick(&a, 10200 * MS + PK_AUDIO_EXEC_MS * MS);
	CHECK_EQ(a.step, PK_AUDIO_RESTORE);
	CHECK(pk_audio_child(&a, a.child, 0, 30000 * MS));
	CHECK(!pk_audio_busy(&a));
	CHECK_EQ(a.failed, 2);
	CHECK(!strcmp(F.calls, "mixer-close,release,write /sys/bus/platform/drivers/intel_sst_acpi/unbind 80860F28:00,"
			       "write /sys/bus/platform/drivers/intel_sst_acpi/bind 80860F28:00,alsactl restore,mixer-open"));

	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Kör en pågående omstart till slut: ingen håller kortet, barnen avslutas med status 0. */
static uint64_t finish_restart(struct pk_audio *a, uint64_t t)
{
	pk_audio_tick(a, t + PK_AUDIO_STEP_MS * MS);
	for (int i = 0; i < 3 && a->child; i++)
		CHECK(pk_audio_child(a, a->child, 0, t + (i + 2) * PK_AUDIO_STEP_MS * MS));
	CHECK(!pk_audio_busy(a));
	return t + 5 * PK_AUDIO_STEP_MS * MS;
}

/* Läs var sekund tills vakten anropat hung (högst max s). Tiden efteråt. */
static uint64_t until_hung(struct pk_audio *a, uint64_t t, int max)
{
	int before = F.hung;
	for (int i = 0; i < max && F.hung == before; i++) {
		t += 1000 * MS;
		pk_audio_tick(a, t);
	}
	return t;
}

/* Tak och backoff: hänger det kvar efter omstarten väntar nästa 30 s, sedan 2 min, och efter tre
 * misslyckade ingen automatik förrän något spelat eller ljudet startats om för hand. */
static void test_audio_backoff(void)
{
	char root[] = "backoff_XXXXXX", path[128];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/pcm0p", root);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/pcm0p/sub0", root);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/pcm0p/sub0/status", root);
	status(path, "RUNNING", 4096);

	memset(&F, 0, sizeof(F));
	struct pk_audio a;
	FILE *log = fopen("/dev/null", "w");
	pk_audio_init(&a, &fake_ops, NULL, log);
	F.restart = &a;
	F.ready = true;
	F.next_pid = 100;
	uint64_t t = 1000 * MS;
	pk_audio_set_card(&a, root, t);

	/* Första hänget: notisen (first), omstart. */
	t = until_hung(&a, t, 10);
	CHECK_EQ(F.hung, 1);
	CHECK_EQ(F.first, 1);
	CHECK(pk_audio_busy(&a));
	t = finish_restart(&a, t);
	CHECK(a.unproven);

	/* Hänger kvar: misslyckad, ingen omstart på 30 s. */
	t = until_hung(&a, t, 10);
	CHECK_EQ(F.hung, 1);
	CHECK_EQ(a.fails, 1);
	CHECK(!pk_audio_busy(&a));
	uint64_t after = a.auto_after;
	CHECK(after > t && after <= t + PK_AUDIO_BACKOFF1_MS * MS);
	while (t + 1000 * MS < after) {
		t += 1000 * MS;
		pk_audio_tick(&a, t);
	}
	CHECK_EQ(F.hung, 1);
	t = until_hung(&a, t, 10);
	CHECK_EQ(F.hung, 2);
	CHECK_EQ(F.first, 1); /* ingen notis igen */
	t = finish_restart(&a, t);

	/* Hänger kvar igen: 2 min. */
	t = until_hung(&a, t, 10);
	CHECK_EQ(a.fails, 2);
	CHECK_EQ(F.hung, 2);
	CHECK(a.auto_after > t + (PK_AUDIO_BACKOFF2_MS - 15000) * MS); /* hänget kom några s före t */
	t = until_hung(&a, t, PK_AUDIO_BACKOFF1_MS / 1000 + 10);
	CHECK_EQ(F.hung, 2); /* 30 s räcker inte längre */
	t = until_hung(&a, t, PK_AUDIO_BACKOFF2_MS / 1000);
	CHECK_EQ(F.hung, 3);
	t = finish_restart(&a, t);

	/* Tredje misslyckade: ingen automatik, inte ens efter 10 min. */
	t = until_hung(&a, t, 10);
	CHECK_EQ(a.fails, 3);
	CHECK(a.auto_off);
	t = until_hung(&a, t, 700);
	CHECK_EQ(F.hung, 3);

	/* Något spelar (hw_ptr rör sig): automatiken på igen, nästa häng är ett första. */
	status(path, "RUNNING", 8192);
	t += 1000 * MS;
	pk_audio_tick(&a, t);
	CHECK(!a.auto_off);
	CHECK_EQ(a.fails, 0);
	t = until_hung(&a, t, 10);
	CHECK_EQ(F.hung, 4);
	CHECK_EQ(F.first, 2);
	t = finish_restart(&a, t);

	/* En omstart där ett steg går fel räknas direkt; för hand nollställer. */
	t = until_hung(&a, t, 10);
	CHECK_EQ(a.fails, 1);
	F.next_pid = 0; /* modprobe går inte att starta */
	a.fails = 2;
	a.auto_after = 0;
	t = until_hung(&a, t, 10);
	CHECK_EQ(F.hung, 5);
	t = finish_restart(&a, t);
	CHECK(a.auto_off);
	F.restart = NULL;
	CHECK_EQ(pk_audio_restart(&a, t), 0); /* för hand */
	CHECK(!a.auto_off);
	CHECK_EQ(a.fails, 0);
	F.next_pid = 300;
	t = finish_restart(&a, t);
	CHECK_EQ(a.fails, 0);
	CHECK(a.unproven);

	fclose(log);
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

static void fake_proc2(const char *root, int pid, const char *comm, int pgrp, int sid, const char *fd_target);
static void fake_proc(const char *root, int pid, const char *comm, int sid, const char *fd_target)
{
	fake_proc2(root, pid, comm, sid, sid, fd_target);
}

static void fake_proc2(const char *root, int pid, const char *comm, int pgrp, int sid, const char *fd_target)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%d", root, pid);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/%d/fd", root, pid);
	mkdir(path, 0700);
	char text[128];
	snprintf(text, sizeof(text), "%d (%s) S 1 %d %d 0 -1 4194560\n", pid, comm, pgrp, sid);
	snprintf(path, sizeof(path), "%s/%d/stat", root, pid);
	write_file(path, text);
	snprintf(path, sizeof(path), "%s/%d/fd/0", root, pid);
	CHECK_EQ(symlink("/dev/null", path), 0);
	if (fd_target) {
		snprintf(path, sizeof(path), "%s/%d/fd/7", root, pid);
		CHECK_EQ(symlink(fd_target, path), 0);
	}
}

/* Vilka som får dödas: appar i skalets sessioner och pkspelare, aldrig skalet eller andra. */
static void test_audio_holders(void)
{
	char root[] = "proc_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	fake_proc(root, 10, "pekskal", 10, "/dev/snd/pcmC0D0p");      /* skalet själv */
	fake_proc(root, 20, "pkspelare", 20, "/dev/snd/pcmC0D0p");    /* får dödas */
	fake_proc(root, 30, "scummvm", 25, "/dev/snd/pcmC0D0p");      /* appen 25:s session */
	fake_proc(root, 40, "pulseaudio", 40, "/dev/snd/pcmC0D0p");   /* rörs inte */
	fake_proc(root, 50, "foot", 25, "/dev/pts/0");                /* håller inget */
	fake_proc(root, 60, "my (pkspelare) x", 60, "/dev/snd/pcmC0D0c"); /* namn med ')' */
	fake_proc2(root, 70, "scummvm-ljud", 71, 25, "/dev/snd/pcmC0D0p"); /* annan grupp, appens session */
	write_file("proc_dummy", "");
	struct pk_audio_holder h[8];
	pid_t apps[] = { 0, 25 };
	FILE *log = fopen("/dev/null", "w");
	int n = pk_audio_holders(root, 10, 0, getuid(), apps, 2, h, 8, log);
	CHECK_EQ(n, 3);
	bool spelare = false, app = false, other = false;
	for (int i = 0; i < n && i < 8; i++) {
		if (h[i].pid == 20 && h[i].pgrp == 0)
			spelare = true;
		if (h[i].pid == 30 && h[i].pgrp == 25)
			app = true;
		if (h[i].pid == 70 && h[i].pgrp == 71) /* hållarens egen grupp, inte appens */
			other = true;
	}
	CHECK(spelare);
	CHECK(app);
	CHECK(other);
	/* Ingen app: bara pkspelare. max 0: räknas inte in. */
	CHECK_EQ(pk_audio_holders(root, 10, 0, getuid(), NULL, 0, h, 8, NULL), 1);
	CHECK_EQ(pk_audio_holders(root, 10, 0, getuid(), NULL, 0, h, 0, NULL), 0);
	CHECK_EQ(pk_audio_holders("finns_inte", 10, 0, getuid(), NULL, 0, h, 8, NULL), 0);
	/* pkspelare som en annan användare: rörs inte. Vem som helst: (uid_t)-1. */
	CHECK_EQ(pk_audio_holders(root, 10, 0, getuid() + 1, NULL, 0, h, 8, NULL), 0);
	CHECK_EQ(pk_audio_holders(root, 10, 0, (uid_t)-1, NULL, 0, h, 8, NULL), 1);
	/* Ett annat kort: bara de som håller det räknas; -1 = alla kort. */
	fake_proc(root, 80, "pkspelare", 80, "/dev/snd/pcmC1D0p");
	CHECK_EQ(pk_audio_holders(root, 10, 0, getuid(), NULL, 0, h, 8, NULL), 1);
	CHECK_EQ(pk_audio_holders(root, 10, 1, getuid(), NULL, 0, h, 8, NULL), 1);
	CHECK_EQ(h[0].pid, 80);
	CHECK_EQ(pk_audio_holders(root, 10, -1, getuid(), NULL, 0, h, 8, NULL), 2);
	fake_proc(root, 90, "pkspelare", 90, "/dev/snd/pcmC10D0p"); /* C10 är inte C1 */
	CHECK_EQ(pk_audio_holders(root, 10, 1, getuid(), NULL, 0, h, 8, NULL), 1);
	fclose(log);
	remove("proc_dummy");
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Hållare mot en falsk /proc: appens session försvinner ur skalet när appens första process dör av
 * SIGTERM (pk_app_reap), men barnet som håller kortet (scummvm, fast i ALSA) lever. */
static struct {
	const char *root;
	pid_t apps[1];
	char sigs[128];
	FILE *log;
} P;

static int p_holders(void *d, struct pk_audio_holder *out, int max)
{
	(void)d;
	return pk_audio_holders(P.root, 10, 0, getuid(), P.apps, 1, out, max, P.log);
}
static void p_signal(void *d, const struct pk_audio_holder *h, int sig)
{
	(void)d;
	size_t n = strlen(P.sigs);
	snprintf(P.sigs + n, sizeof(P.sigs) - n, "%s%d/%d:%d", n ? "," : "", (int)h->pid, (int)h->pgrp, sig);
	if (sig == SIGTERM)
		P.apps[0] = 0; /* appens första process gick, skalet glömde appen */
}
static bool p_alive(void *d, pid_t pid)
{
	(void)d;
	char path[64];
	snprintf(path, sizeof(path), "%s/%d", P.root, (int)pid);
	return !access(path, F_OK);
}

static void test_audio_kill_survivor(void)
{
	char root[] = "proc_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	fake_proc2(root, 11121, "scummvm", 11119, 11119, "/dev/snd/pcmC0D0p");
	memset(&P, 0, sizeof(P));
	P.root = root;
	P.apps[0] = 11119;
	char logbuf[1024] = "";
	P.log = fmemopen(logbuf, sizeof(logbuf), "w");
	setvbuf(P.log, NULL, _IONBF, 0);
	memset(&F, 0, sizeof(F));
	F.next_pid = 100;
	struct pk_audio_ops ops = fake_ops;
	ops.holders = p_holders;
	ops.signal = p_signal;
	ops.alive = p_alive;
	struct pk_audio a;
	pk_audio_init(&a, &ops, NULL, P.log);
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_audio_restart(&a, t), 0);
	t += PK_AUDIO_RELEASE_MS * MS;
	pk_audio_tick(&a, t);
	CHECK(!strcmp(P.sigs, "11121/11119:15"));
	CHECK_EQ(a.step, PK_AUDIO_TERM);
	/* Den lever efter PK_AUDIO_TERM_MS och är inte längre i en apps session: SIGKILL ändå. */
	t += PK_AUDIO_TERM_MS * MS;
	pk_audio_tick(&a, t);
	CHECK_EQ(a.step, PK_AUDIO_KILL);
	CHECK(!strcmp(P.sigs, "11121/11119:15,11121/11119:9"));
	CHECK(strstr(logbuf, "scummvm (pid 11121) håller ljudkortet, rörs inte: session 11119 är ingen app"));
	CHECK(strstr(logbuf, "pid 11121 lever efter SIGTERM, får SIGKILL"));
	/* Den gick: modprobe -r. */
	char path[64];
	snprintf(path, sizeof(path), "rm -rf %s/11121", root);
	CHECK_EQ(system(path), 0);
	pk_audio_tick(&a, t + PK_AUDIO_STEP_MS * MS);
	CHECK_EQ(a.step, PK_AUDIO_RMMOD);
	pk_audio_finish(&a);
	fclose(P.log);
	snprintf(path, sizeof(path), "rm -rf %s", root);
	CHECK_EQ(system(path), 0);
}

/* Riktig spawn: argv utan shell, status via waitpid. */
static void test_audio_spawn(void)
{
	char *ok[] = { "true", NULL }, *bad[] = { "false", NULL }, *none[] = { "finns-inte-pekskal", NULL };
	int st;
	pid_t pid = pk_audio_spawn(ok, NULL);
	CHECK(pid > 0);
	CHECK_EQ(waitpid(pid, &st, 0), pid);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	pid = pk_audio_spawn(bad, NULL);
	CHECK_EQ(waitpid(pid, &st, 0), pid);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 1);
	int saved = dup(STDERR_FILENO), null = open("/dev/null", O_WRONLY);
	dup2(null, STDERR_FILENO);
	pid = pk_audio_spawn(none, NULL);
	CHECK_EQ(waitpid(pid, &st, 0), pid);
	dup2(saved, STDERR_FILENO);
	close(saved);
	close(null);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 127);
}

/* Riktig skrivning i ett barn: texten i filen, status 1 om den inte går att öppna. */
static void test_audio_write(void)
{
	char path[] = "write_XXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	close(fd);
	int st;
	pid_t pid = pk_audio_write(path, "80860F28:00", NULL);
	CHECK(pid > 0);
	CHECK_EQ(waitpid(pid, &st, 0), pid);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	char buf[32] = "";
	FILE *f = fopen(path, "r");
	CHECK(f && fgets(buf, sizeof(buf), f));
	if (f)
		fclose(f);
	CHECK(!strcmp(buf, "80860F28:00"));
	remove(path);
	int saved = dup(STDERR_FILENO), null = open("/dev/null", O_WRONLY);
	dup2(null, STDERR_FILENO);
	pid = pk_audio_write("finns_inte/unbind", "x", NULL);
	CHECK_EQ(waitpid(pid, &st, 0), pid);
	dup2(saved, STDERR_FILENO);
	close(saved);
	close(null);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 1);
}

/* ---- Batteriet mot en falsk power_supply-katalog ---- */

static void supply(const char *root, const char *name, const char *file, const char *text)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", root, name);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/%s/%s", root, name, file);
	write_file(path, text);
}

static void supply_rm(const char *root, const char *name, const char *file)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s/%s", root, name, file);
	unlink(path);
}

/* Allt som loggats hittills i log (öppnad med w+). */
static const char *logged(FILE *log)
{
	static char buf[4096];
	fflush(log);
	long n = ftell(log);
	rewind(log);
	size_t got = fread(buf, 1, n < (long)sizeof(buf) - 1 ? (size_t)n : sizeof(buf) - 1, log);
	buf[got] = 0;
	fseek(log, 0, SEEK_END);
	return buf;
}

static void test_battery_ocv(void)
{
	CHECK_EQ(pk_battery_ocv_pct(4300000), 100);
	CHECK_EQ(pk_battery_ocv_pct(4200000), 100);
	CHECK_EQ(pk_battery_ocv_pct(4065000), 83); /* plattan med fast mätare: 75–85 % */
	CHECK_EQ(pk_battery_ocv_pct(3840000), 50);
	CHECK_EQ(pk_battery_ocv_pct(3700000), 12);
	CHECK_EQ(pk_battery_ocv_pct(3000000), 0);
	for (long uv = 3000000; uv < 4300000; uv += 1000)
		CHECK(pk_battery_ocv_pct(uv) <= pk_battery_ocv_pct(uv + 1000));
}

static void test_battery(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	char root[] = "bat_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	supply(root, "axp288_fuel_gauge", "type", "Battery\n");
	supply(root, "axp288_fuel_gauge", "capacity", "45\n");
	supply(root, "axp288_fuel_gauge", "status", "Discharging\n");
	supply(root, "axp288_charger", "type", "USB\n");
	supply(root, "axp288_charger", "online", "0\n");
	supply(root, "ac", "type", "Mains\n"); /* ingen online-fil: ingen laddare */
	FILE *log = fopen("batteri.log", "w+");
	CHECK(log != NULL);
	struct pk_home *h = &r.ui.home;
	struct pk_battery b;
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);
	CHECK_EQ(b.ncharger, 1);
	CHECK_EQ(h->bat_pct, 45);
	CHECK(!h->bat_est && !h->bat_charging && !h->bat_low);
	CHECK(!pk_note_visible(&b.note));
	CHECK(strstr(logged(log), "batteriet 45 %, Discharging, laddaren ur") != NULL);
	CHECK_EQ(pk_battery_deadline(&b), t + 30000 * MS);
	frame(&r);

	/* Läses bara var 30:e s; samma värden ritar inget. */
	supply(root, "axp288_fuel_gauge", "capacity", "44\n");
	pk_battery_tick(&b, t + 29999 * MS);
	CHECK_EQ(h->bat_pct, 45);
	CHECK(!pk_comp_has_damage(&r.c));
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 44);
	CHECK_EQ(r.c.cur.n, 1);
	CHECK(pk_rect_contains(h->line, r.c.cur.r[0]));
	frame(&r);
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(!pk_comp_has_damage(&r.c));

	/* Status Charging räcker inte: blixten bara på online = 1, och övergången loggas. */
	supply(root, "axp288_fuel_gauge", "status", "Charging\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(!h->bat_charging);
	CHECK(strstr(logged(log), "batteriet Discharging -> Charging, 44 %") != NULL);
	supply(root, "axp288_charger", "online", "1\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(h->bat_charging);
	CHECK(strstr(logged(log), "laddaren i (online = 1)") != NULL);
	supply(root, "axp288_charger", "online", "0\n");
	supply(root, "axp288_fuel_gauge", "status", "Discharging\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(!h->bat_charging);
	CHECK(strstr(logged(log), "laddaren ur (online = 0)") != NULL);

	/* Under 15 %: rött och en notis, en gång. */
	supply(root, "axp288_fuel_gauge", "capacity", "14\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(h->bat_low);
	CHECK(pk_note_visible(&b.note));
	CHECK_EQ(b.warned, PK_BAT_LOW);
	CHECK_EQ(pk_battery_deadline(&b), t + PK_NOTE_SHOW_US);
	frame(&r);
	CHECK_EQ(screen_px(&r, 2, b.note.rect.y + 2), 0x901010);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "batteri-notis.ppm"), 0);
	pk_battery_tick(&b, t + PK_NOTE_SHOW_US);
	CHECK(!pk_note_visible(&b.note));
	CHECK_EQ(pk_battery_deadline(&b), t + 30000 * MS);
	supply(root, "axp288_fuel_gauge", "capacity", "10\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(!pk_note_visible(&b.note));
	/* Under 5 %: en notis till. Ett tryck på den gömmer den; samma fingers UP är notisens. */
	supply(root, "axp288_fuel_gauge", "capacity", "4\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(pk_note_visible(&b.note));
	CHECK_EQ(b.warned, PK_BAT_CRIT);
	struct pk_touch_event ev = tev(PK_TOUCH_DOWN, 3, 400, b.note.rect.y + 5);
	CHECK(pk_battery_touch(&b, &ev));
	CHECK(!pk_note_visible(&b.note));
	ev.type = PK_TOUCH_UP;
	CHECK(pk_battery_touch(&b, &ev));
	ev.type = PK_TOUCH_DOWN;
	CHECK(!pk_battery_touch(&b, &ev)); /* gömd: tar inget */
	supply(root, "axp288_fuel_gauge", "capacity", "3\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(!pk_note_visible(&b.note));
	/* Laddaren i: inte rött, och nästa gång det blir lågt kommer notisen igen. */
	supply(root, "axp288_charger", "online", "1\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(!h->bat_low && h->bat_charging);
	CHECK_EQ(b.warned, 0);
	supply(root, "axp288_charger", "online", "0\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK(pk_note_visible(&b.note));

	/* Skärmen av: en synlig notis göms, och den nya tänder inget och har ingen timer; bara
	 * 30 s-läsningen. Den visas när skärmen tänds. */
	pk_battery_set_asleep(&b, true, t);
	CHECK(!pk_note_visible(&b.note));
	CHECK_EQ(pk_battery_deadline(&b), t + 30000 * MS);
	supply(root, "axp288_charger", "online", "1\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	supply(root, "axp288_charger", "online", "0\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(b.warned, PK_BAT_CRIT);
	CHECK(!pk_note_visible(&b.note));
	CHECK_EQ(pk_battery_deadline(&b), t + 30000 * MS);
	pk_battery_set_asleep(&b, false, t + 1000 * MS);
	CHECK(pk_note_visible(&b.note));
	CHECK_EQ(pk_battery_deadline(&b), t + 1000 * MS + PK_NOTE_SHOW_US);
	CHECK(b.held[0] == 0);

	/* capacity går inte att läsa: fältet försvinner. */
	supply_rm(root, "axp288_fuel_gauge", "capacity");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, -1);
	fclose(log);
	rig_close(&r);
}

/* Mätaren står still under urladdning: efter 30 min en uppskattning ur voltage_now. */
static void test_battery_stuck(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	char root[] = "bat_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	supply(root, "BAT0", "type", "Battery\n");
	supply(root, "BAT0", "capacity", "7\n");
	supply(root, "BAT0", "status", "Discharging\n");
	FILE *log = fopen("batteri.log", "w+");
	CHECK(log != NULL);
	struct pk_home *h = &r.ui.home;
	struct pk_battery b;
	uint64_t t0 = 1000 * MS, t = t0;
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);
	CHECK_EQ(b.ncharger, 0);
	/* Utan voltage_now: ingen uppskattning hur länge det än står still. */
	for (t = t0; t <= t0 + 31 * 60000 * MS; t += 30000 * MS)
		pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 7);
	CHECK(!h->bat_est && h->bat_low);

	/* Med spänning men nära capacity (inom PK_BAT_FAR): först efter 30 min. */
	supply(root, "BAT0", "capacity", "60\n");
	supply(root, "BAT0", "voltage_now", "4065000\n");
	pk_battery_init(&b, &r.ui, root, log, t0); /* från början igen, nu med spänning */
	for (t = t0; t <= t0 + 30 * 60000 * MS; t += 30000 * MS)
		pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 60); /* precis 30 min: inte än */
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 85);
	CHECK(h->bat_est && !h->bat_low);
	CHECK(strstr(logged(log), "har stått på 60 % i 30 min under urladdning; voltage_now 4.065 V ger ~85 %") != NULL);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri-uppskattat.ppm"), 0);

	/* Medelvärde över 1 min och hysteres: siffran byts först när den skiljer 4 från den som visas. */
	supply(root, "BAT0", "voltage_now", "4040000\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 85); /* medel ~4,057 V = 83 */
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 85); /* medel ~4,048 V = 82 */
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 80); /* bara 4,040 V kvar = 81 */
	supply(root, "BAT0", "voltage_now", "3980000\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 80); /* medel 4,020 V = 80 */
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 80); /* medel 4,000 V = 78 */
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 75); /* 3,980 V = 75 */

	/* Laddaren (status) räcker inte för att sluta: capacity står still. */
	supply(root, "BAT0", "status", "Charging\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 75);
	CHECK(h->bat_est && h->bat_charging); /* utan laddare i sysfs: status */
	/* capacity som rör sig: uppskattningen slutar. */
	supply(root, "BAT0", "capacity", "61\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 61);
	CHECK(!h->bat_est && h->bat_charging);
	CHECK(strstr(logged(log), "capacity visas igen (61 %, Charging)") != NULL);
	fclose(log);
	rig_close(&r);
}

/* Plattan efter en omstart av skalet: capacity 7 men voltage_ocv 4,206 V och charge_now 0.
 * Uppskattningen direkt, ur voltage_ocv före voltage_now; den håller i sig även när den kommer
 * inom PK_BAT_FAR, tills capacity rör sig. */
static void test_battery_far(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	char root[] = "bat_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	supply(root, "BAT0", "type", "Battery\n");
	supply(root, "BAT0", "capacity", "7\n");
	supply(root, "BAT0", "status", "Discharging\n");
	supply(root, "BAT0", "voltage_ocv", "4206000\n");
	supply(root, "BAT0", "voltage_now", "4171000\n");
	FILE *log = fopen("batteri.log", "w+");
	CHECK(log != NULL);
	struct pk_home *h = &r.ui.home;
	struct pk_battery b;
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);
	CHECK_EQ(h->bat_pct, 100);
	CHECK(h->bat_est && !h->bat_low);
	CHECK(!pk_note_visible(&b.note));
	CHECK(strstr(logged(log), "capacity 7 % skiljer mer än 30 från spänningen; voltage_ocv 4.206 V ger ~100 %") != NULL);

	/* Spänningen sjunker till ~30 %: inom 30 från capacity, men capacity står still. */
	supply(root, "BAT0", "voltage_ocv", "3770000\n");
	for (int i = 0; i < 3; i++) {
		t += 30000 * MS;
		pk_battery_tick(&b, t);
	}
	CHECK_EQ(h->bat_pct, 30);
	CHECK(h->bat_est);
	/* capacity rör sig och ligger nära: capacity visas igen. */
	supply(root, "BAT0", "capacity", "28\n");
	t += 30000 * MS;
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 28);
	CHECK(!h->bat_est);
	CHECK(strstr(logged(log), "capacity visas igen (28 %, Discharging)") != NULL);

	/* charge_now 0 räcker, även nära capacity; utan voltage_ocv används voltage_now. */
	supply_rm(root, "BAT0", "voltage_ocv");
	supply(root, "BAT0", "voltage_now", "3770000\n");
	supply(root, "BAT0", "charge_now", "0\n");
	t += 30000 * MS;
	pk_battery_init(&b, &r.ui, root, log, t);
	CHECK_EQ(h->bat_pct, 30);
	CHECK(h->bat_est);
	CHECK(strstr(logged(log), "capacity 28 % med charge_now 0; voltage_now 3.770 V ger ~30 %") != NULL);
	/* Med charge_now > 0 och nära capacity: inte direkt. */
	supply(root, "BAT0", "charge_now", "1200000\n");
	t += 30000 * MS;
	pk_battery_init(&b, &r.ui, root, log, t);
	CHECK_EQ(h->bat_pct, 28);
	CHECK(!h->bat_est);
	fclose(log);
	rig_close(&r);
}

/* Plattan med laddaren i: capacity 7, charge_now 0, status Charging. Uppskattningen även nu, med
 * blixten; capacity som står still under laddning räknas, men inte under Full. */
static void test_battery_charging(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	char root[] = "bat_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	supply(root, "axp288_fuel_gauge", "type", "Battery\n");
	supply(root, "axp288_fuel_gauge", "capacity", "7\n");
	supply(root, "axp288_fuel_gauge", "status", "Charging\n");
	supply(root, "axp288_fuel_gauge", "charge_now", "0\n");
	supply(root, "axp288_fuel_gauge", "voltage_ocv", "4065000\n");
	supply(root, "axp288_charger", "type", "USB\n");
	supply(root, "axp288_charger", "online", "1\n");
	FILE *log = fopen("batteri.log", "w+");
	CHECK(log != NULL);
	struct pk_home *h = &r.ui.home;
	struct pk_battery b;
	uint64_t t0 = 1000 * MS, t;
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t0), 0);
	CHECK_EQ(h->bat_pct, 85);
	CHECK(h->bat_est && h->bat_charging && !h->bat_low);
	CHECK(strstr(logged(log), "capacity 7 % med charge_now 0; voltage_ocv 4.065 V ger ~85 %") != NULL);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri-laddar-uppskattat.ppm"), 0);

	/* Nära capacity och charge_now > 0, Charging: efter 30 min stilla. */
	supply(root, "axp288_fuel_gauge", "capacity", "60\n");
	supply(root, "axp288_fuel_gauge", "charge_now", "1200000\n");
	pk_battery_init(&b, &r.ui, root, log, t0);
	for (t = t0; t <= t0 + 30 * 60000 * MS; t += 30000 * MS)
		pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 60);
	pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 85);
	CHECK(h->bat_est && h->bat_charging);
	CHECK(strstr(logged(log), "har stått på 60 % i 30 min med status Charging; voltage_ocv") != NULL);

	/* Full står still med rätta: ingen uppskattning hur länge det än står. */
	supply(root, "axp288_fuel_gauge", "capacity", "100\n");
	supply(root, "axp288_fuel_gauge", "status", "Full\n");
	supply(root, "axp288_fuel_gauge", "voltage_ocv", "4180000\n");
	pk_battery_init(&b, &r.ui, root, log, t0);
	for (t = t0; t <= t0 + 60 * 60000 * MS; t += 30000 * MS)
		pk_battery_tick(&b, t);
	CHECK_EQ(h->bat_pct, 100);
	CHECK(!h->bat_est && h->bat_charging);
	fclose(log);
	rig_close(&r);
}

/* Ett tal ur root/name/file, -1 om filen inte går att läsa. */
static long supply_val(const char *root, const char *name, const char *file)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s/%s", root, name, file);
	FILE *f = fopen(path, "r");
	long v = -1;
	if (f) {
		if (fscanf(f, "%ld", &v) != 1)
			v = -1;
		fclose(f);
	}
	return v;
}

/* Hela filen path (högst 255 byte), "" om den inte finns. */
static const char *file_text(const char *path)
{
	static char buf[256];
	buf[0] = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		size_t n = fread(buf, 1, sizeof(buf) - 1, f);
		buf[n] = 0;
		fclose(f);
	}
	return buf;
}

/*
 * Batteriskyddet mot en falsk axp288_charger: 90 % sänker constant_charge_voltage; 80 % håller
 * tillbaka laddningen (laddström och inström) från ~80 % och släpper under 75 %, högst en
 * ändring per minut; laddaren ur släpper; kärnan som sätter ett värde igen; ett skal som dött
 * med skyddet på; avslut och av skriver tillbaka; en laddare som inte går att skriva.
 */
static void test_battery_guard(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	char root[] = "bat_XXXXXX", path[64], state[64];
	CHECK(mkdtemp(root) != NULL);
	const char *fg = "axp288_fuel_gauge", *ch = "axp288_charger";
	supply(root, fg, "type", "Battery\n");
	supply(root, fg, "capacity", "70\n");
	supply(root, fg, "status", "Charging\n");
	supply(root, fg, "voltage_ocv", "3990000\n"); /* ~77 % */
	supply(root, ch, "type", "USB\n");
	supply(root, ch, "online", "1\n");
	supply(root, ch, "constant_charge_voltage", "4350000\n");
	supply(root, ch, "constant_charge_current", "2000000\n");
	supply(root, ch, "input_current_limit", "2000000\n");
	snprintf(path, sizeof(path), "%s/lib/batteriskydd", root); /* katalogen skapas när det sparas */
	snprintf(state, sizeof(state), "%s/run-batteriskydd", root);
	FILE *log = fopen("batteri.log", "w+");
	CHECK(log != NULL);
	struct pk_home *h = &r.ui.home;
	struct pk_battery b;
	uint64_t t = 1000 * MS, step = 30000 * MS;
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);

	/* Ingen fil: av, ingenting rörs. */
	pk_battery_guard_load(&b, path, state, t);
	CHECK_EQ(b.guard, 0);
	CHECK(strstr(logged(log), "batteriskydd av, laddaren ") != NULL);
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), 4350000);
	CHECK(access(state, F_OK) != 0);
	CHECK_EQ(pk_battery_set_guard(&b, 85, t), -1);

	/* 90 %: taket sänks och sparas; skölden när laddningen har stannat (status inte Charging). */
	CHECK_EQ(pk_battery_set_guard(&b, 90, t), 0);
	CHECK(!strcmp(file_text(path), "90\n"));
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), PK_BAT_GUARD_CV);
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), 2000000);
	CHECK(!strcmp(file_text(state), "constant_charge_voltage 4350000\n"));
	CHECK(strstr(logged(log), "batteriskydd: constant_charge_voltage 4350000 → 4100000") != NULL);
	CHECK(!h->bat_guard);
	supply(root, fg, "status", "Not charging\n");
	pk_battery_tick(&b, t += step);
	CHECK(h->bat_guard && h->bat_charging);
	frame(&r);
	CHECK_EQ(pk_fb_write_ppm(pk_display_front(r.d), "home-batteri-skydd.ppm"), 0);
	supply(root, fg, "status", "Charging\n");

	/* Kärnan sätter taket igen (laddaren i på nytt): det sänks igen, och det nya är det gamla. */
	supply(root, ch, "constant_charge_voltage", "4200000\n");
	pk_battery_tick(&b, t += step);
	CHECK(strstr(logged(log), "constant_charge_voltage är 4200000 igen") != NULL);
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), PK_BAT_GUARD_CV);
	CHECK(!strcmp(file_text(state), "constant_charge_voltage 4200000\n"));
	CHECK(!h->bat_guard);

	/* 80 %: ~77 % håller inte; över 80 % (medel över 1 min) håller. */
	CHECK_EQ(pk_battery_set_guard(&b, 80, t), 0);
	CHECK(!strcmp(file_text(path), "80\n"));
	CHECK(!b.holding);
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), PK_BAT_GUARD_CV); /* taket gäller */
	supply(root, fg, "voltage_ocv", "4040000\n"); /* ~81 % */
	pk_battery_tick(&b, t += step);
	CHECK(!b.holding); /* medel (3,99 + 3,99 + 4,04) / 3 = ~76 % */
	pk_battery_tick(&b, t += step);
	CHECK(b.holding); /* (3,99 + 4,04 + 4,04) / 3 = ~80 % */
	uint64_t held = t;
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), PK_BAT_GUARD_CC);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), PK_BAT_GUARD_ILIM);
	CHECK(strstr(logged(log), "batteriskydd: ~80 %, laddningen hålls tillbaka") != NULL);
	CHECK(strstr(logged(log), "constant_charge_current 2000000 → 200000") != NULL);
	CHECK(strstr(file_text(state), "constant_charge_current 2000000\n") != NULL);
	CHECK(strstr(file_text(state), "input_current_limit 2000000\n") != NULL);
	CHECK(h->bat_guard);

	/* 76 % släpper inte (hysteres); en brant fall under 75 % släpper först en minut efter. */
	supply(root, fg, "voltage_ocv", "3300000\n");
	pk_battery_tick(&b, t += step);
	CHECK(b.gest < PK_BAT_GUARD_RESUME);
	CHECK(b.holding); /* 30 s sedan den höll */
	pk_battery_tick(&b, t += step);
	CHECK_EQ(t - held, PK_BAT_GUARD_GAP_US);
	CHECK(!b.holding);
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), 2000000);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), 2000000);
	CHECK(strstr(logged(log), "laddningen släpps") != NULL);
	CHECK(!strcmp(file_text(state), "constant_charge_voltage 4200000\n"));
	CHECK(!h->bat_guard);

	/* Håller igen; kärnan har satt inströmmen efter laddartypen. Laddaren ur släpper direkt. */
	supply(root, fg, "voltage_ocv", "4040000\n");
	for (int i = 0; i < 4; i++)
		pk_battery_tick(&b, t += step);
	CHECK(b.holding);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), PK_BAT_GUARD_ILIM);
	supply(root, ch, "online", "0\n");
	supply(root, fg, "status", "Discharging\n");
	pk_battery_tick(&b, t += step);
	CHECK(!b.holding && !h->bat_guard);
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), 2000000);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), 2000000);
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), PK_BAT_GUARD_CV);
	/* I igen i en annan laddare (kärnan: 900 mA): den sänks igen, och det som skrivs tillbaka är
	 * kärnans värde, inte startens. */
	supply(root, ch, "online", "1\n");
	supply(root, fg, "status", "Charging\n");
	supply(root, ch, "input_current_limit", "900000\n");
	pk_battery_tick(&b, t += step);
	CHECK(b.holding);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), PK_BAT_GUARD_ILIM);
	CHECK(strstr(file_text(state), "input_current_limit 900000\n") != NULL);

	/* Skalet dör med skyddet på: nästa skal läser de gamla ur state och skriver tillbaka dem. */
	struct pk_battery b2;
	CHECK_EQ(pk_battery_init(&b2, &r.ui, root, log, t), 0);
	pk_battery_guard_load(&b2, path, state, t);
	CHECK(strstr(logged(log), "run-batteriskydd finns (skalet dog med batteriskyddet på)") != NULL);
	CHECK_EQ(b2.guard, 80);
	CHECK(b2.holding);
	CHECK_EQ(b2.back[0], 4200000);
	CHECK_EQ(b2.back[2], 900000);
	pk_battery_finish(&b2);
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), 4200000);
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), 2000000);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), 900000);
	CHECK(access(state, F_OK) != 0);
	CHECK(!strcmp(file_text(path), "80\n")); /* avslut sparar inte av */

	/* Skattningen ur voltage_now under laddning: minus strömmen gånger den inre resistansen. */
	supply_rm(root, fg, "voltage_ocv");
	supply(root, fg, "voltage_now", "4100000\n");
	supply(root, fg, "current_now", "1000000\n");
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);
	CHECK_EQ(b.gest, pk_battery_ocv_pct(4100000 - 1000000L * PK_BAT_GUARD_MOHM / 1000));
	CHECK(b.gest < PK_BAT_GUARD_RESUME);

	/* Av: de gamla tillbaka, state bort. */
	supply(root, fg, "voltage_now", "4040000\n");
	supply(root, fg, "current_now", "0\n");
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);
	pk_battery_guard_load(&b, path, state, t);
	CHECK(b.holding);
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), PK_BAT_GUARD_CC);
	CHECK_EQ(pk_battery_set_guard(&b, 0, t), 0);
	CHECK(!strcmp(file_text(path), "av\n"));
	CHECK_EQ(supply_val(root, ch, "constant_charge_voltage"), 4200000);
	CHECK_EQ(supply_val(root, ch, "constant_charge_current"), 2000000);
	CHECK_EQ(supply_val(root, ch, "input_current_limit"), 900000);
	CHECK(access(state, F_OK) != 0);
	CHECK(!h->bat_guard);

	/* En laddare som inte går att skriva: skyddet blir av (inte sparat) och det loggas. */
	char cv[128];
	snprintf(cv, sizeof(cv), "%s/%s/constant_charge_voltage", root, ch);
	chmod(cv, 0444);
	if (access(cv, W_OK)) { /* som root går det ändå */
		CHECK_EQ(pk_battery_set_guard(&b, 90, t), 0);
		CHECK_EQ(b.guard, 0);
		CHECK(strstr(logged(log), "constant_charge_voltage går inte att sänka") != NULL);
		CHECK(strstr(logged(log), "batteriskydd av: laddaren går inte att styra") != NULL);
		CHECK(!strcmp(file_text(path), "90\n"));
		CHECK(access(state, F_OK) != 0);
	}

	/* Utan laddare att styra (inget constant_charge_voltage): inställningen läses, inget rörs. */
	supply_rm(root, ch, "constant_charge_voltage");
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, log, t), 0);
	pk_battery_guard_load(&b, path, state, t);
	CHECK(!b.ctl[0]);
	CHECK(strstr(logged(log), "batteriskydd 90 %, ingen laddare att styra") != NULL);
	fclose(log);
	rig_close(&r);
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Inget batteri (en stationär dator, eller ingen katalog alls): inget fält, ingen läsning. */
static void test_battery_none(void)
{
	struct rig r;
	if (rig_open(&r))
		return;
	char root[] = "bat_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	supply(root, "ACAD", "type", "Mains\n");
	supply(root, "ACAD", "online", "1\n");
	supply(root, "hidpp_battery_0", "type", "Battery\n"); /* en mus utan capacity */
	struct pk_battery b;
	CHECK_EQ(pk_battery_init(&b, &r.ui, root, NULL, 1000 * MS), 0);
	CHECK_EQ(r.ui.home.bat_pct, -1);
	CHECK_EQ(pk_battery_deadline(&b), 0);
	CHECK(!pk_comp_has_damage(&r.c));
	CHECK_EQ(pk_battery_init(&b, &r.ui, "finns-inte", NULL, 1000 * MS), 0);
	CHECK_EQ(pk_battery_deadline(&b), 0);
	rig_close(&r);
}

int main(void)
{
	test_metakey();
	test_pct_linear();
	test_pct_db();
	test_pct_top();
	test_mixer();
	test_mixer_master_list();
	test_mixer_pick();
	test_mixer_missing_switch_log();
	test_mixer_linear_log();
	test_volkeys();
	test_volbar();
	test_home_field();
	test_home_battery();
	test_home_lab();
	test_home_wifi();
	test_wifimenu();
	test_battery_ocv();
	test_battery();
	test_battery_stuck();
	test_battery_far();
	test_battery_charging();
	test_battery_guard();
	test_battery_none();
	test_volume();
	test_audio_parse();
	test_audio_detect();
	test_audio_params_log();
	test_audio_restart();
	test_audio_backoff();
	test_audio_holders();
	test_audio_kill_survivor();
	test_audio_module();
	test_audio_spawn();
	test_audio_write();
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller\n", checks);
	return 0;
}
