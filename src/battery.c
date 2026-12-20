#include "battery.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ui_shell.h"

/* Spänning i vila (µV) mot procent för en Li-ion-cell, fallande. */
static const struct { long uv; int pct; } ocv[] = {
	{ 4200000, 100 }, { 4150000, 95 }, { 4110000, 90 }, { 4080000, 85 }, { 4020000, 80 },
	{ 3980000, 75 },  { 3950000, 70 }, { 3910000, 65 }, { 3870000, 60 }, { 3850000, 55 },
	{ 3840000, 50 },  { 3820000, 45 }, { 3800000, 40 }, { 3790000, 35 }, { 3770000, 30 },
	{ 3750000, 25 },  { 3730000, 20 }, { 3710000, 15 }, { 3690000, 10 }, { 3610000, 5 },
	{ 3270000, 0 },
};

int pk_battery_ocv_pct(long uv)
{
	int n = (int)(sizeof(ocv) / sizeof(ocv[0]));
	if (uv >= ocv[0].uv)
		return 100;
	for (int i = 1; i < n; i++)
		if (uv >= ocv[i].uv)
			return ocv[i].pct + (int)((uv - ocv[i].uv) * (ocv[i - 1].pct - ocv[i].pct) /
						  (ocv[i - 1].uv - ocv[i].uv));
	return 0;
}

/* Första raden i path utan radslut i buf; -1 om den inte går att läsa. */
static int read_line(const char *path, char *buf, size_t size)
{
	FILE *f = fopen(path, "re");
	if (!f)
		return -1;
	bool ok = fgets(buf, (int)size, f) != NULL;
	fclose(f);
	if (!ok)
		return -1;
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

/* Filen dir/name utan radslut i buf; -1 om den inte går att läsa. */
static int read_str(const char *dir, const char *name, char *buf, size_t size)
{
	char path[PK_BAT_PATH_MAX + 32];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	return read_line(path, buf, size);
}

static long read_long(const char *dir, const char *name)
{
	char buf[32], *end;
	if (read_str(dir, name, buf, sizeof(buf)))
		return -1;
	long v = strtol(buf, &end, 10);
	return end == buf ? -1 : v;
}

static void find(struct pk_battery *b, const char *root)
{
	DIR *d = opendir(root);
	if (!d)
		return;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		char dir[PK_BAT_PATH_MAX], type[32];
		if (snprintf(dir, sizeof(dir), "%s/%s", root, e->d_name) >= (int)sizeof(dir) ||
		    read_str(dir, "type", type, sizeof(type)))
			continue;
		if (!strcmp(type, "Battery")) {
			if (!b->dir[0] && read_long(dir, "capacity") >= 0)
				snprintf(b->dir, sizeof(b->dir), "%s", dir);
		} else if (b->ncharger < PK_BAT_CHARGERS && read_long(dir, "online") >= 0) {
			snprintf(b->charger[b->ncharger++], PK_BAT_PATH_MAX, "%s", dir);
		}
	}
	closedir(d);
	if (b->log && b->dir[0])
		fprintf(b->log, "pekskal: batteriet %s, %d laddare\n", b->dir, b->ncharger);
}

/* Medelvärdet av voltage_ocv (eller voltage_now om den saknas) över PK_BAT_AVG_US, -1 = inga
 * värden. *src blir namnet på filen som lästes nu. */
static long voltage(struct pk_battery *b, uint64_t now_us, const char **src)
{
	*src = "voltage_ocv";
	long uv = read_long(b->dir, *src);
	if (uv <= 0)
		uv = read_long(b->dir, *src = "voltage_now");
	if (uv > 0) {
		if (b->nsample == PK_BAT_SAMPLES)
			memmove(b->sample, b->sample + 1, sizeof(b->sample[0]) * --b->nsample);
		b->sample[b->nsample].t = now_us;
		b->sample[b->nsample++].uv = uv;
	}
	int k = 0;
	while (k < b->nsample && now_us - b->sample[k].t > PK_BAT_AVG_US)
		k++;
	memmove(b->sample, b->sample + k, sizeof(b->sample[0]) * (b->nsample - k));
	b->nsample -= k;
	if (!b->nsample)
		return -1;
	long long sum = 0;
	for (int i = 0; i < b->nsample; i++)
		sum += b->sample[i].uv;
	return (long)(sum / b->nsample);
}

static void warn(struct pk_battery *b, int level, uint64_t now_us)
{
	char t[PK_NOTE_TEXT_MAX];
	snprintf(t, sizeof(t), "Batteriet: %s%d %% – %s", b->est >= 0 ? "~" : "", b->pct,
		 level == PK_BAT_CRIT ? "snart slut, sätt i laddaren" : "sätt i laddaren");
	b->warned = level;
	if (b->asleep)
		snprintf(b->held, sizeof(b->held), "%s", t);
	else
		pk_note_show(&b->note, t, now_us);
	if (b->log)
		fprintf(b->log, "pekskal: %s\n", t);
}

/* ---- Batteriskyddet ---- */

static const char *const knob[PK_BAT_GUARD_KNOBS] = { "constant_charge_voltage", "constant_charge_current",
						      "input_current_limit" };
static const long knob_low[PK_BAT_GUARD_KNOBS] = { PK_BAT_GUARD_CV, PK_BAT_GUARD_CC, PK_BAT_GUARD_ILIM };

static int write_long(const char *dir, const char *name, long v)
{
	char path[PK_BAT_PATH_MAX + 32];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "we");
	int ret = !f || fprintf(f, "%ld\n", v) < 0 ? -1 : 0;
	if (f && fclose(f))
		ret = -1;
	return ret;
}

/* De sänkta värdenas gamla till guard_state, en rad 'namn värde' per värde; inget sänkt: bort. */
static void guard_save(struct pk_battery *b)
{
	if (!b->guard_state[0])
		return;
	bool any = false;
	for (int i = 0; i < PK_BAT_GUARD_KNOBS; i++)
		any |= b->low[i];
	if (!any) {
		unlink(b->guard_state);
		return;
	}
	FILE *f = fopen(b->guard_state, "we");
	if (!f) {
		if (b->log)
			fprintf(b->log, "pekskal: %s: %s (laddarens värden återställs inte om skalet dör)\n",
				b->guard_state, strerror(errno));
		return;
	}
	for (int i = 0; i < PK_BAT_GUARD_KNOBS; i++)
		if (b->low[i])
			fprintf(f, "%s %ld\n", knob[i], b->back[i]);
	fclose(f);
}

/* Sänk värde i (det gamla läses först) eller skriv tillbaka det gamla. 1 = redan så lågt, inget
 * gjort; -1 om en sänkning inte gick. */
static int knob_set(struct pk_battery *b, int i, bool lower)
{
	long from = lower ? read_long(b->ctl, knob[i]) : knob_low[i], to = lower ? knob_low[i] : b->back[i];
	if (lower && from >= 0 && from <= to) /* inget att sänka eller skriva tillbaka */
		return 1;
	if (from < 0 || write_long(b->ctl, knob[i], to)) {
		if (b->log)
			fprintf(b->log, "pekskal: batteriskydd: %s/%s går inte att %s: %s\n", b->ctl, knob[i],
				lower ? "sänka" : "sätta tillbaka", strerror(errno));
		if (!lower)
			b->low[i] = false; /* ger upp: försöker inte igen varje läsning */
		return lower ? -1 : 0;
	}
	if (b->log)
		fprintf(b->log, "pekskal: batteriskydd: %s %ld → %ld\n", knob[i], from, to);
	if (lower)
		b->back[i] = from;
	b->low[i] = lower;
	return 0;
}

/* Laddarens värden efter guard och held. Går en sänkning inte blir skyddet av (inte sparat). */
static void guard_apply(struct pk_battery *b)
{
	bool changed = false;
	for (int i = 0; i < PK_BAT_GUARD_KNOBS; i++) {
		bool want = b->guard && (i == 0 || b->holding);
		if (want == b->low[i])
			continue;
		int r = knob_set(b, i, want);
		changed |= r <= 0;
		if (r < 0) {
			if (b->log)
				fprintf(b->log, "pekskal: batteriskydd av: laddaren går inte att styra\n");
			b->guard = 0;
			b->holding = false;
			i = -1; /* allt som hann sänkas tillbaka */
		}
	}
	if (changed)
		guard_save(b);
}

/* Regulatorn och laddarens värden efter senaste läsningen (gest, online, status). */
static void guard_step(struct pk_battery *b, uint64_t now_us)
{
	/* Har kärnan satt ett sänkt värde på nytt är det nya det gamla. */
	bool reset = false;
	for (int i = 0; i < PK_BAT_GUARD_KNOBS; i++) {
		long v = b->low[i] ? read_long(b->ctl, knob[i]) : -1;
		if (v >= 0 && v != knob_low[i]) {
			if (b->log)
				fprintf(b->log, "pekskal: batteriskydd: %s är %ld igen\n", knob[i], v);
			b->back[i] = v;
			b->low[i] = false;
			reset = true;
		}
	}
	if (reset)
		guard_save(b);
	bool hold = b->holding;
	bool off = b->guard != PK_BAT_GUARD_HOLD || b->online != 1;
	if (off)
		hold = false;
	else if (b->gest >= PK_BAT_GUARD_HOLD)
		hold = true;
	else if (b->gest >= 0 && b->gest < PK_BAT_GUARD_RESUME)
		hold = false;
	/* Högst en ändring per minut, utom när skyddet eller laddaren släpper. */
	if (hold != b->holding && (off || !b->held_at || now_us - b->held_at >= PK_BAT_GUARD_GAP_US)) {
		if (b->log && !off)
			fprintf(b->log, "pekskal: batteriskydd: ~%d %%, laddningen %s\n", b->gest,
				hold ? "hålls tillbaka" : "släpps");
		if (!off)
			b->held_at = now_us;
		b->holding = hold;
	}
	guard_apply(b);
	pk_home_set_battery_guard(b->home, b->online == 1 && b->guard &&
					   (b->holding || (b->guard == 90 && strcmp(b->status, "Charging"))));
}

static void update(struct pk_battery *b, uint64_t now_us)
{
	int cap = (int)read_long(b->dir, "capacity");
	if (cap < 0) {
		if (b->pct >= 0 && b->log)
			fprintf(b->log, "pekskal: batteriets capacity gick inte att läsa\n");
		b->pct = b->capacity = b->est = -1;
		pk_home_set_battery(b->home, -1, false, false, false);
		return;
	}
	char status[sizeof(b->status)];
	if (read_str(b->dir, "status", status, sizeof(status)))
		status[0] = 0;
	int online = b->ncharger ? 0 : -1;
	for (int i = 0; i < b->ncharger; i++)
		if (read_long(b->charger[i], "online") == 1)
			online = 1;
	if (online != b->online && b->online >= 0 && b->log)
		fprintf(b->log, "pekskal: laddaren %s (online = %d), %d %%\n", online ? "i" : "ur", online, cap);
	if (strcmp(status, b->status) && b->status[0] && b->log)
		fprintf(b->log, "pekskal: batteriet %s -> %s, %d %%\n", b->status, status, cap);
	if (b->online < 0 && b->status[0] == 0 && b->capacity < 0 && b->log)
		fprintf(b->log, "pekskal: batteriet %d %%, %s, laddaren %s\n", cap, status[0] ? status : "okänt",
			online < 0 ? "saknas i sysfs" : online ? "i" : "ur");
	b->online = online;
	snprintf(b->status, sizeof(b->status), "%s", status);
	if (cap != b->capacity) {
		b->capacity = cap;
		b->cap_since = now_us;
	}

	const char *src;
	long uv = voltage(b, now_us, &src);
	int raw = uv > 0 ? pk_battery_ocv_pct(uv) : -1;
	/* Full står still med rätta; under urladdning och laddning gör den inte det. */
	bool stuck = now_us - b->cap_since > PK_BAT_STUCK_US && strcmp(status, "Full");
	bool empty = read_long(b->dir, "charge_now") == 0;
	bool far = raw >= 0 && abs(raw - cap) > PK_BAT_FAR;
	/* En uppskattning som visas fortsätter tills capacity rör sig (cap_since == now_us). */
	bool kept = b->est >= 0 && b->cap_since < now_us;
	if (raw >= 0 && (stuck || empty || far || kept)) {
		if (b->est < 0 || abs(raw - b->est) >= PK_BAT_HYST) {
			if (b->est < 0 && b->log) {
				fprintf(b->log, "pekskal: batteriets capacity ");
				if (stuck)
					fprintf(b->log, "har stått på %d %% i %llu min %s%s", cap,
						(unsigned long long)((now_us - b->cap_since) / 60000000),
						strcmp(status, "Discharging") ? "med status " : "under urladdning",
						strcmp(status, "Discharging") ? status : "");
				else if (empty)
					fprintf(b->log, "%d %% med charge_now 0", cap);
				else
					fprintf(b->log, "%d %% skiljer mer än %d från spänningen", cap, PK_BAT_FAR);
				fprintf(b->log, "; %s %.3f V ger ~%d %%, som visas\n", src, uv / 1e6, (raw + 2) / 5 * 5);
			}
			b->est = (raw + 2) / 5 * 5;
		}
	} else if (b->est >= 0) {
		if (b->log)
			fprintf(b->log, "pekskal: batteriets capacity visas igen (%d %%, %s)\n", cap, status);
		b->est = -1;
	}

	b->pct = b->est >= 0 ? b->est : cap;
	b->charging = online >= 0 ? online == 1 : !strcmp(status, "Charging");
	if (b->charging || b->pct >= PK_BAT_REARM)
		b->warned = 0;
	else if (b->pct < PK_BAT_CRIT && b->warned != PK_BAT_CRIT)
		warn(b, PK_BAT_CRIT, now_us);
	else if (b->pct < PK_BAT_LOW && !b->warned)
		warn(b, PK_BAT_LOW, now_us);
	pk_home_set_battery(b->home, b->pct, b->est >= 0, b->charging, !b->charging && b->pct < PK_BAT_LOW);

	/* Skyddets skattning: under laddning är voltage_now förhöjd av strömmen genom cellen. */
	long g = uv;
	if (uv > 0 && !strcmp(src, "voltage_now") && b->charging)
		g -= labs(read_long(b->dir, "current_now")) * PK_BAT_GUARD_MOHM / 1000;
	b->gest = g > 0 ? pk_battery_ocv_pct(g) : -1;
	if (b->ctl[0])
		guard_step(b, now_us);
}

int pk_battery_init(struct pk_battery *b, struct pk_ui *ui, const char *root, FILE *log, uint64_t now_us)
{
	memset(b, 0, sizeof(*b));
	b->home = &ui->home;
	b->log = log;
	b->capacity = b->online = b->est = b->pct = b->gest = -1;
	if (pk_note_init(&b->note, ui->comp, ui->font, &ui->home.m, ui->home.line.y + ui->home.line.h))
		return -1;
	find(b, root);
	if (b->dir[0])
		pk_battery_tick(b, now_us);
	return 0;
}

void pk_battery_guard_load(struct pk_battery *b, const char *path, const char *state, uint64_t now_us)
{
	if (path)
		snprintf(b->guard_path, sizeof(b->guard_path), "%s", path);
	if (state)
		snprintf(b->guard_state, sizeof(b->guard_state), "%s", state);
	char v[16];
	b->guard = 0;
	if (b->guard_path[0] && !read_line(b->guard_path, v, sizeof(v)))
		b->guard = !strcmp(v, "80") ? 80 : !strcmp(v, "90") ? 90 : 0;
	for (int i = 0; i < b->ncharger && !b->ctl[0]; i++)
		if (read_long(b->charger[i], knob[0]) > 0)
			snprintf(b->ctl, sizeof(b->ctl), "%s", b->charger[i]);
	if (b->log)
		fprintf(b->log, "pekskal: batteriskydd %s%s%s\n", b->guard ? (b->guard == 80 ? "80 %" : "90 %") : "av",
			b->ctl[0] ? ", laddaren " : ", ingen laddare att styra", b->ctl);
	FILE *f = b->guard_state[0] && b->ctl[0] ? fopen(b->guard_state, "re") : NULL;
	if (f) {
		char line[128], name[64];
		long val;
		while (fgets(line, sizeof(line), f))
			for (int i = 0; i < PK_BAT_GUARD_KNOBS; i++)
				if (sscanf(line, "%63s %ld", name, &val) == 2 && !strcmp(name, knob[i])) {
					b->low[i] = true;
					b->back[i] = val;
				}
		fclose(f);
		if (b->log)
			fprintf(b->log, "pekskal: %s finns (skalet dog med batteriskyddet på)\n", b->guard_state);
	}
	if (b->ctl[0])
		guard_step(b, now_us);
}

int pk_battery_set_guard(struct pk_battery *b, int pct, uint64_t now_us)
{
	if (pct != 0 && pct != 80 && pct != 90)
		return -1;
	if (b->log)
		fprintf(b->log, "pekskal: batteriskydd %s\n", pct ? (pct == 80 ? "80 %" : "90 %") : "av");
	b->guard = pct;
	b->held_at = 0; /* regulatorn får ändra direkt */
	if (b->ctl[0])
		guard_step(b, now_us);
	if (!b->guard_path[0])
		return 0;
	char dir[PK_BAT_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s", b->guard_path);
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = 0;
		mkdir(dir, 0755);
	}
	FILE *f = fopen(b->guard_path, "we");
	int ret = !f || fprintf(f, "%s\n", pct ? (pct == 80 ? "80" : "90") : "av") < 0 ? -1 : 0;
	if (f && fclose(f))
		ret = -1;
	if (ret && b->log)
		fprintf(b->log, "pekskal: %s: %s, batteriskyddet sparas inte\n", b->guard_path, strerror(errno));
	return ret;
}

void pk_battery_finish(struct pk_battery *b)
{
	b->guard = 0;
	b->holding = false;
	if (b->ctl[0])
		guard_apply(b);
}

void pk_battery_set_asleep(struct pk_battery *b, bool asleep, uint64_t now_us)
{
	if (b->asleep == asleep)
		return;
	b->asleep = asleep;
	if (asleep && pk_note_visible(&b->note))
		pk_note_tick(&b->note, b->note.hide_at); /* göms nu: ingen timer för den medan skärmen är av */
	if (!asleep && b->held[0]) {
		pk_note_show(&b->note, b->held, now_us);
		b->held[0] = 0;
	}
}

bool pk_battery_touch(struct pk_battery *b, const struct pk_touch_event *ev)
{
	return pk_note_touch(&b->note, ev);
}

uint64_t pk_battery_deadline(const struct pk_battery *b)
{
	uint64_t n = pk_note_deadline(&b->note);
	if (!b->dir[0])
		return n;
	return !n || b->next < n ? b->next : n;
}

void pk_battery_tick(struct pk_battery *b, uint64_t now_us)
{
	if (b->dir[0] && now_us >= b->next) {
		update(b, now_us);
		b->next = now_us + PK_BAT_POLL_US;
	}
	pk_note_tick(&b->note, now_us);
}
