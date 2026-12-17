#include "mixer.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <sound/asound.h>
#include <sound/tlv.h>

static const char *const sw_names[PK_MIX_SW_COUNT] = {
	[PK_MIX_SPK] = "Speaker Playback Switch",
	[PK_MIX_SPK_CH] = "Speaker Channel Switch",
	[PK_MIX_HP] = "HP Playback Switch",
	[PK_MIX_HP_CH] = "HP Channel Switch",
};

bool pk_mixer_db(const struct pk_mixer_elem *e, long raw, int *cdb)
{
	switch (e->db) {
	case PK_DB_SCALE:
		*cdb = e->db_min + (int)(raw - e->min) * e->db_step;
		return e->db_step > 0;
	case PK_DB_MINMAX:
		if (e->max <= e->min || e->db_max <= e->db_min)
			return false;
		*cdb = e->db_min + (int)((raw - e->min) * (e->db_max - e->db_min) / (e->max - e->min));
		return true;
	default:
		return false;
	}
}

/*
 * dB-fönstret procenten mappas över: elementets omfång, begränsat till PK_MIXER_FLOOR_DB..
 * PK_MIXER_TOP_DB (ligger hela omfånget utanför: hela omfånget). false om det inte finns något att
 * mappa i dB.
 */
static bool db_range(const struct pk_mixer_elem *e, int *lo, int *hi)
{
	if (!pk_mixer_db(e, e->min, lo) || !pk_mixer_db(e, e->max, hi) || *hi <= *lo)
		return false;
	int l = *lo < PK_MIXER_FLOOR_DB ? PK_MIXER_FLOOR_DB : *lo, h = *hi > PK_MIXER_TOP_DB ? PK_MIXER_TOP_DB : *hi;
	if (h > l) {
		*lo = l;
		*hi = h;
	}
	return true;
}

/* Värdet för cdb hundradels dB (avrundat; nedåt med floor). */
static long db_raw(const struct pk_mixer_elem *e, double cdb, bool floor_it)
{
	double r = e->db == PK_DB_SCALE ? (cdb - e->db_min) / e->db_step
					: (cdb - e->db_min) * (e->max - e->min) / (e->db_max - e->db_min);
	return e->min + (long)(floor_it ? floor(r + 1e-9) : round(r));
}

long pk_mixer_top(const struct pk_mixer_elem *e)
{
	int lo, hi;
	if (!db_range(e, &lo, &hi))
		return e->max;
	long r = db_raw(e, hi, true);
	return r > e->max ? e->max : r <= e->min ? e->max : r;
}

/* Kubisk mappning som alsamixer: amplitudens kubikrot, normerad så att min blir 0. */
static double cubic_min(int lo, int hi)
{
	return pow(10, (lo - hi) / 6000.0);
}

int pk_mixer_to_pct(const struct pk_mixer_elem *e, long raw)
{
	long top = pk_mixer_top(e);
	if (raw <= e->min)
		return 0;
	if (raw >= top)
		return 100;
	double n;
	int lo, hi, d;
	if (db_range(e, &lo, &hi) && pk_mixer_db(e, raw, &d)) {
		if (hi - lo <= PK_MIXER_LINEAR_DB) {
			n = (double)(d - lo) / (hi - lo);
		} else {
			double mn = cubic_min(lo, hi);
			n = (pow(10, (d - hi) / 6000.0) - mn) / (1 - mn);
		}
	} else {
		n = (double)(raw - e->min) / (top - e->min);
	}
	/* Mellan ändarna är det aldrig 0 eller 100: tyst och fullt syns bara när det är så. */
	long p = lround(n * 100);
	return p < 1 ? 1 : p > 99 ? 99 : (int)p;
}

long pk_mixer_from_pct(const struct pk_mixer_elem *e, int pct)
{
	long top = pk_mixer_top(e);
	if (pct <= 0 || top <= e->min)
		return e->min;
	if (pct >= 100)
		return top;
	double n = pct / 100.0;
	long raw;
	int lo, hi;
	if (db_range(e, &lo, &hi)) {
		double cdb;
		if (hi - lo <= PK_MIXER_LINEAR_DB) {
			cdb = lo + n * (hi - lo);
		} else {
			double mn = cubic_min(lo, hi);
			cdb = hi + 6000 * log10(n * (1 - mn) + mn);
		}
		raw = db_raw(e, cdb, false);
	} else {
		raw = e->min + lround(n * (top - e->min));
	}
	return raw <= e->min ? e->min + 1 : raw > top ? top : raw;
}

void pk_mixer_parse_tlv(struct pk_mixer_elem *e, const unsigned *tlv, unsigned bytes)
{
	while (bytes >= 8) {
		unsigned type = tlv[0], len = tlv[1];
		if (len > bytes - 8)
			return;
		switch (type) {
		case SNDRV_CTL_TLVT_CONTAINER:
			pk_mixer_parse_tlv(e, tlv + 2, len);
			if (e->db != PK_DB_NONE)
				return;
			break;
		case SNDRV_CTL_TLVT_DB_SCALE:
			if (len >= 8) {
				e->db = PK_DB_SCALE;
				e->db_min = (int)tlv[2];
				e->db_step = (int)(tlv[3] & SNDRV_CTL_TLVD_DB_SCALE_MASK);
				return;
			}
			break;
		case SNDRV_CTL_TLVT_DB_MINMAX:
		case SNDRV_CTL_TLVT_DB_MINMAX_MUTE:
			if (len >= 8) {
				e->db = PK_DB_MINMAX;
				e->db_min = (int)tlv[2];
				e->db_max = (int)tlv[3];
				return;
			}
			break;
		}
		unsigned step = 8 + ((len + 3) & ~3u);
		if (step > bytes)
			return;
		tlv += step / 4;
		bytes -= step;
	}
}

static int xioctl(struct pk_mixer *mx, unsigned long req, void *arg)
{
	if (mx->ioctl)
		return mx->ioctl(mx->ctx, req, arg);
	return ioctl(mx->fd, req, arg);
}

static int read_elem(struct pk_mixer *mx, const struct pk_mixer_elem *e, long *v)
{
	struct snd_ctl_elem_value val;
	memset(&val, 0, sizeof(val));
	val.id.numid = e->numid;
	if (xioctl(mx, SNDRV_CTL_IOCTL_ELEM_READ, &val))
		return -1;
	*v = val.value.integer.value[0];
	return 0;
}

static int write_elem(struct pk_mixer *mx, const struct pk_mixer_elem *e, long v)
{
	struct snd_ctl_elem_value val;
	memset(&val, 0, sizeof(val));
	val.id.numid = e->numid;
	for (unsigned i = 0; i < e->count && i < 128; i++)
		val.value.integer.value[i] = v;
	return xioctl(mx, SNDRV_CTL_IOCTL_ELEM_WRITE, &val);
}

/* Varför Master saknar dB-skala, för --verbose. */
static void log_linear(struct pk_mixer *mx, const char *why, unsigned type)
{
	if (mx->verbose && mx->log)
		fprintf(mx->log, "pekskal: Master: %s (typ %u), procenten mappas linjärt mot min..max\n", why, type);
}

static int info_elem(struct pk_mixer *mx, struct pk_mixer_elem *e, bool tlv)
{
	struct snd_ctl_elem_info info;
	memset(&info, 0, sizeof(info));
	info.id.numid = e->numid;
	if (xioctl(mx, SNDRV_CTL_IOCTL_ELEM_INFO, &info))
		return -1;
	if (info.type != SNDRV_CTL_ELEM_TYPE_INTEGER && info.type != SNDRV_CTL_ELEM_TYPE_BOOLEAN)
		return -1;
	e->count = info.count;
	e->min = info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 0 : info.value.integer.min;
	e->max = info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 1 : info.value.integer.max;
	if (!tlv)
		return 0;
	if (!(info.access & SNDRV_CTL_ELEM_ACCESS_TLV_READ)) {
		log_linear(mx, "ingen TLV", 0);
		return 0;
	}
	unsigned buf[64];
	struct snd_ctl_tlv *t = (struct snd_ctl_tlv *)buf;
	t->numid = e->numid;
	t->length = sizeof(buf) - sizeof(*t);
	if (xioctl(mx, SNDRV_CTL_IOCTL_TLV_READ, t)) {
		log_linear(mx, "TLV gick inte att läsa", 0);
		return 0;
	}
	unsigned n = t->tlv[1] + 8;
	pk_mixer_parse_tlv(e, t->tlv, n < t->length ? n : t->length);
	if (e->db == PK_DB_NONE)
		log_linear(mx, "TLV utan dB-skala som går att använda, t.ex. DB_RANGE", t->tlv[0]);
	return 0;
}

static bool ends_with(const char *s, const char *end)
{
	size_t n = strlen(s), m = strlen(end);
	return n >= m && !strcmp(s + n - m, end);
}

/* Rang för Master: 0 = --master, sedan listan i ordning; -1 = inte en Master. */
static int master_rank(const char *name, const char *want)
{
	if (want && !strcmp(name, want))
		return 0;
	if (ends_with(name, PK_MIXER_MASTER))
		return 1;
	static const char *const rest[] = { "Speaker Playback Volume", "HP Playback Volume", PK_MIXER_SST_GAIN };
	for (int i = 0; i < 3; i++)
		if (!strcmp(name, rest[i]))
			return 2 + i;
	return -1;
}

/*
 * Läs elementlistan: den bästa Master (numid, namn och rang, -1 = ingen) och, med sw, switcharna.
 * names: logga alla elementnamn. -1 vid fel.
 */
static int scan(struct pk_mixer *mx, bool names, bool sw, unsigned *numid, char *mname, int *rank)
{
	struct snd_ctl_elem_list list;
	memset(&list, 0, sizeof(list));
	if (xioctl(mx, SNDRV_CTL_IOCTL_ELEM_LIST, &list))
		return -1;
	struct snd_ctl_elem_id *ids = calloc(list.count ? list.count : 1, sizeof(*ids));
	if (!ids)
		return -1;
	list.space = list.count;
	list.pids = ids;
	if (xioctl(mx, SNDRV_CTL_IOCTL_ELEM_LIST, &list)) {
		free(ids);
		return -1;
	}
	*numid = 0;
	*rank = -1;
	for (unsigned i = 0; i < list.used; i++) {
		char name[SNDRV_CTL_ELEM_ID_NAME_MAXLEN + 1];
		snprintf(name, sizeof(name), "%.*s", SNDRV_CTL_ELEM_ID_NAME_MAXLEN, (const char *)ids[i].name);
		if (names && mx->log)
			fprintf(mx->log, "pekskal: mixer %u '%s'\n", ids[i].numid, name);
		if (ids[i].iface != SNDRV_CTL_ELEM_IFACE_MIXER)
			continue;
		int r = master_rank(name, mx->want);
		if (r >= 0 && (*rank < 0 || r < *rank)) {
			*rank = r;
			*numid = ids[i].numid;
			snprintf(mname, SNDRV_CTL_ELEM_ID_NAME_MAXLEN + 1, "%s", name);
		}
		for (int s = 0; sw && s < PK_MIX_SW_COUNT; s++)
			if (!mx->sw[s].numid && !strcmp(name, sw_names[s]))
				mx->sw[s].numid = ids[i].numid;
	}
	free(ids);
	return 0;
}

/* Gör elementet numid (namnet name, rangen rank) till Master och läs det. -1 om det inte går. */
static int use_master(struct pk_mixer *mx, unsigned numid, const char *name, int rank)
{
	struct pk_mixer_elem *m = &mx->master;
	memset(m, 0, sizeof(*m));
	m->numid = numid;
	if (!numid || info_elem(mx, m, true) || read_elem(mx, m, &mx->raw)) {
		m->numid = 0;
		return -1;
	}
	mx->rank = rank;
	/* SST:s förstärkning är −144..+36 dB i steg om 0,1 dB; utan TLV antas det. */
	if (m->db == PK_DB_NONE && !strcmp(name, PK_MIXER_SST_GAIN) && m->min == -1440 && m->max == 360) {
		m->db = PK_DB_SCALE;
		m->db_min = -14400;
		m->db_step = 10;
		if (mx->log)
			fprintf(mx->log, "pekskal: Master: '%s' utan dB-skala, antar -144..+36 dB\n", name);
	}
	if (mx->log) {
		fprintf(mx->log, "pekskal: Master '%s' %ld..%ld", name, m->min, m->max);
		int lo, hi;
		if (db_range(m, &lo, &hi))
			fprintf(mx->log, " (procenten över %.2f..%.2f dB, 100 %% = %ld)", lo / 100.0, hi / 100.0,
				pk_mixer_top(m));
		fprintf(mx->log, ", nu %ld = %d %%\n", mx->raw, pk_mixer_to_pct(m, mx->raw));
	}
	return 0;
}

int pk_mixer_attach(struct pk_mixer *mx, int fd, pk_mixer_ioctl fn, void *ctx, const char *master, bool verbose,
		    FILE *log)
{
	memset(mx, 0, sizeof(*mx));
	mx->fd = fd;
	mx->ioctl = fn;
	mx->ctx = ctx;
	mx->log = log;
	mx->verbose = verbose;
	mx->want = master;
	mx->rank = -1;
	char mname[SNDRV_CTL_ELEM_ID_NAME_MAXLEN + 1] = "";
	unsigned numid;
	int rank;
	if (scan(mx, verbose, true, &numid, mname, &rank))
		return -1;
	if (master && rank != 0 && log)
		fprintf(log, "pekskal: mixern saknar --master '%s', letar i listan\n", master);
	if (use_master(mx, numid, mname, rank)) {
		if (log)
			fprintf(log, "pekskal: mixern saknar en läsbar Master ('… %s', 'Speaker Playback Volume', "
				     "'HP Playback Volume' eller '%s')\n", PK_MIXER_MASTER, PK_MIXER_SST_GAIN);
		return -1;
	}
	/* Kodekens switchar finns bara i UCM på en del kort: att de saknas är inget fel. */
	for (int s = 0; s < PK_MIX_SW_COUNT; s++) {
		if (mx->sw[s].numid && info_elem(mx, &mx->sw[s], false))
			mx->sw[s].numid = 0;
		if (!mx->sw[s].numid && verbose && log)
			fprintf(log, "pekskal: mixern saknar '%s'\n", sw_names[s]);
	}
	int on = 1;
	if (xioctl(mx, SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS, &on) && log)
		fprintf(log, "pekskal: mixerns händelser: %s (listen följer inte andras ändringar)\n",
			strerror(errno));
	return 0;
}

int pk_mixer_pick(const char *const ids[], int n, const char *card_id, bool *exact)
{
	int found = -1;
	*exact = false;
	for (int i = 0; i < n; i++) {
		if (!ids[i])
			continue;
		if (!strcmp(ids[i], card_id)) {
			*exact = true;
			return i;
		}
		if (found < 0 && strstr(ids[i], card_id))
			found = i;
	}
	return found;
}

int pk_mixer_find(const char *card_id, bool verbose, FILE *log)
{
	char names[32][sizeof(((struct snd_ctl_card_info *)0)->id) + 1];
	const char *ids[32];
	char path[32];
	for (int i = 0; i < 32; i++) {
		ids[i] = NULL;
		snprintf(path, sizeof(path), "/dev/snd/controlC%d", i);
		int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		struct snd_ctl_card_info info;
		memset(&info, 0, sizeof(info));
		int r = ioctl(fd, SNDRV_CTL_IOCTL_CARD_INFO, &info);
		close(fd);
		if (r)
			continue;
		snprintf(names[i], sizeof(names[i]), "%.*s", (int)sizeof(info.id), (const char *)info.id);
		ids[i] = names[i];
		if (verbose && log)
			fprintf(log, "pekskal: ljudkort %d '%s'\n", i, ids[i]);
	}
	bool exact;
	int found = pk_mixer_pick(ids, 32, card_id, &exact);
	if (found >= 0 && log)
		fprintf(log, "pekskal: ljudkort %d för '%s'%s\n", found, card_id,
			exact ? "" : " (delsträng: inget kort heter exakt så)");
	return found;
}

int pk_mixer_open(struct pk_mixer *mx, const char *card_id, const char *master, bool verbose, FILE *log)
{
	memset(mx, 0, sizeof(*mx));
	mx->fd = -1;
	mx->card = -1;
	int found = pk_mixer_find(card_id, verbose, log);
	if (found < 0) {
		if (log)
			fprintf(log, "pekskal: inget ljudkort '%s', ingen volym\n", card_id);
		return -1;
	}
	char path[32];
	snprintf(path, sizeof(path), "/dev/snd/controlC%d", found);
	int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		if (log)
			fprintf(log, "pekskal: %s: %s\n", path, strerror(errno));
		return -1;
	}
	if (log)
		fprintf(log, "pekskal: mixer %s\n", path);
	if (pk_mixer_attach(mx, fd, NULL, NULL, master, verbose, log)) {
		close(fd);
		mx->fd = -1;
		return -1;
	}
	mx->card = found;
	return 0;
}

void pk_mixer_close(struct pk_mixer *mx)
{
	if (mx->fd >= 0)
		close(mx->fd);
	mx->fd = -1;
}

int pk_mixer_set_master(struct pk_mixer *mx, long raw)
{
	if (!mx->master.numid)
		return -1;
	if (write_elem(mx, &mx->master, raw)) {
		if (mx->log)
			fprintf(mx->log, "pekskal: Master = %ld: %s\n", raw, strerror(errno));
		return -1;
	}
	mx->raw = raw;
	return 0;
}

int pk_mixer_set_switch(struct pk_mixer *mx, enum pk_mixer_sw sw, bool on)
{
	if (!mx->sw[sw].numid)
		return 0;
	if (write_elem(mx, &mx->sw[sw], on)) {
		if (mx->log)
			fprintf(mx->log, "pekskal: %s = %d: %s\n", sw_names[sw], on, strerror(errno));
		return -1;
	}
	return 0;
}

/* Ett element har lagts till (softvol skapar 'Master Playback Volume' först när en klient öppnar
 * default, eller vid alsactl restore): är det en bättre Master byts den. true om den bytts. */
static bool upgrade(struct pk_mixer *mx)
{
	char mname[SNDRV_CTL_ELEM_ID_NAME_MAXLEN + 1] = "";
	unsigned numid;
	int rank;
	if (mx->rank >= 0 && mx->rank <= 1)
		return false;
	if (scan(mx, false, false, &numid, mname, &rank) || rank < 0 || (mx->rank >= 0 && rank >= mx->rank))
		return false;
	struct pk_mixer_elem old = mx->master;
	long raw = mx->raw;
	int old_rank = mx->rank;
	if (use_master(mx, numid, mname, rank)) {
		mx->master = old;
		mx->raw = raw;
		mx->rank = old_rank;
		return false;
	}
	return true;
}

bool pk_mixer_dispatch(struct pk_mixer *mx)
{
	bool master = false, added = false;
	struct snd_ctl_event ev[8];
	ssize_t n;
	while ((n = read(mx->fd, ev, sizeof(ev))) > 0) {
		for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++) {
			if (ev[i].type != SNDRV_CTL_EVENT_ELEM || ev[i].data.elem.mask == SNDRV_CTL_EVENT_MASK_REMOVE)
				continue;
			added |= (ev[i].data.elem.mask & SNDRV_CTL_EVENT_MASK_ADD) != 0;
			if ((ev[i].data.elem.mask & SNDRV_CTL_EVENT_MASK_VALUE) &&
			    ev[i].data.elem.id.numid == mx->master.numid)
				master = true;
		}
	}
	if (added && upgrade(mx))
		return true;
	long raw;
	if (!master || read_elem(mx, &mx->master, &raw) || raw == mx->raw)
		return false;
	mx->raw = raw;
	return true;
}
