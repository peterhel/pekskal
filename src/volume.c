#include "volume.h"

#include <string.h>

#include "timelog.h"

static void on_field(void *data)
{
	pk_volume_show(data, pk_now_us());
}

int pk_volume_init(struct pk_volume *v, struct pk_ui *ui, FILE *log)
{
	memset(v, 0, sizeof(*v));
	v->mx.fd = -1;
	v->home = &ui->home;
	v->jack = -1;
	v->log = log;
	pk_volkeys_init(&v->keys);
	pk_home_set_on_volume(v->home, on_field, v);
	int y = ui->home.line.y + ui->home.line.h;
	return pk_volbar_init(&v->bar, ui->comp, ui->font, &ui->home.m, y);
}

bool pk_volume_active(const struct pk_volume *v)
{
	return v->mx.fd >= 0;
}

/* Nivån från mixerns Master, t.ex. när någon annan ändrat den. */
static void from_mixer(struct pk_volume *v)
{
	if (v->mx.raw <= v->mx.master.min) {
		v->muted = true;
	} else {
		v->muted = false;
		v->pct = pk_mixer_to_pct(&v->mx.master, v->mx.raw);
	}
	pk_home_set_volume(v->home, v->pct, v->muted);
	pk_volbar_set(&v->bar, v->pct, v->muted);
}

void pk_volume_start(struct pk_volume *v)
{
	if (pk_volume_active(v))
		from_mixer(v);
}

void pk_volume_finish(struct pk_volume *v)
{
	pk_mixer_close(&v->mx);
}

/* Skriv nivån till Master och visa den. */
static void apply(struct pk_volume *v, uint64_t now_us)
{
	long raw = v->muted ? v->mx.master.min : pk_mixer_from_pct(&v->mx.master, v->pct);
	if (raw != v->mx.raw)
		pk_mixer_set_master(&v->mx, raw);
	pk_home_set_volume(v->home, v->pct, v->muted);
	pk_volbar_show(&v->bar, v->pct, v->muted, now_us);
}

static void unmute(struct pk_volume *v)
{
	v->muted = false;
	if (v->pct <= 0)
		v->pct = PK_VOL_STEP;
}

static void action(struct pk_volume *v, enum pk_vol_action a, uint64_t now_us)
{
	switch (a) {
	case PK_VOL_UP:
		if (v->muted)
			unmute(v);
		else
			v->pct = v->pct + PK_VOL_STEP > 100 ? 100 : v->pct + PK_VOL_STEP;
		break;
	case PK_VOL_DOWN:
		if (!v->muted && (v->pct -= PK_VOL_STEP) <= 0) {
			v->pct = 0;
			v->muted = true;
		}
		break;
	case PK_VOL_MUTE:
		/* Den första knappen har redan stegat: nivån från före den kommer tillbaka efter tyst. */
		v->pct = v->undo_pct;
		v->muted = true;
		break;
	default:
		return;
	}
	apply(v, now_us);
}

void pk_volume_jack(struct pk_volume *v, bool in)
{
	if (!pk_volume_active(v) || v->jack == in)
		return;
	v->jack = in;
	if (v->log)
		fprintf(v->log, "pekskal: hörlurar %s\n", in ? "in, högtalaren av" : "ute, högtalaren på");
	/* Den som slås av först, så att inget hörs från båda en kort stund. */
	static const enum pk_mixer_sw spk[2] = { PK_MIX_SPK, PK_MIX_SPK_CH }, hp[2] = { PK_MIX_HP, PK_MIX_HP_CH };
	const enum pk_mixer_sw *off = in ? spk : hp, *on = in ? hp : spk;
	for (int i = 0; i < 2; i++)
		pk_mixer_set_switch(&v->mx, off[i], false);
	for (int i = 0; i < 2; i++)
		pk_mixer_set_switch(&v->mx, on[i], true);
}

void pk_volume_input(struct pk_volume *v, const struct input_event *ev, uint64_t now_us)
{
	if (!pk_volume_active(v))
		return;
	if (ev->type == EV_KEY) {
		enum pk_vol_action a = pk_volkeys_key(&v->keys, ev->code, ev->value, now_us);
		if (a == PK_VOL_UP || a == PK_VOL_DOWN)
			v->undo_pct = v->pct;
		action(v, a, now_us);
	}
	else if (ev->type == EV_SW && ev->code == SW_HEADPHONE_INSERT)
		pk_volume_jack(v, ev->value != 0);
}

bool pk_volume_touch(struct pk_volume *v, const struct pk_touch_event *ev, uint64_t now_us)
{
	int pct;
	if (!pk_volbar_touch(&v->bar, ev, now_us, &pct))
		return false;
	if (pct >= 0 && (pct != v->pct || v->muted != (pct == 0))) {
		v->pct = pct;
		v->muted = pct == 0;
		apply(v, now_us);
	}
	return true;
}

void pk_volume_show(struct pk_volume *v, uint64_t now_us)
{
	if (pk_volume_active(v))
		pk_volbar_show(&v->bar, v->pct, v->muted, now_us);
}

void pk_volume_mixer(struct pk_volume *v)
{
	if (pk_mixer_dispatch(&v->mx))
		from_mixer(v);
}

uint64_t pk_volume_deadline(const struct pk_volume *v)
{
	uint64_t k = pk_volkeys_deadline(&v->keys), b = pk_volbar_deadline(&v->bar);
	return !k ? b : !b || k < b ? k : b;
}

void pk_volume_tick(struct pk_volume *v, uint64_t now_us)
{
	action(v, pk_volkeys_tick(&v->keys, now_us), now_us);
	pk_volbar_tick(&v->bar, now_us);
}
