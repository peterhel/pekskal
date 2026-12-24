/*
 * Skalet: hem med textrad och tangentbord. Ett tryck på en tangent ritar bokstaven i samma varv
 * i loopen, så den syns i nästa flip. Varje tryck loggas med input-, ritnings- och flip-tid.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <xf86drm.h>

#include "applist.h"
#include "audio.h"
#include "chime.h"
#include "battery.h"
#include "cgroup.h"
#include "appwatch.h"
#include "ctl.h"
#include "ui_toast.h"
#include "wake.h"
#include "display.h"
#include "logbuf.h"
#include "loop.h"
#include "metakey.h"
#include "mm.h"
#include "orient.h"
#include "power.h"
#include "prio.h"
#include "repaint.h"
#include "sleep.h"
#include "wifi.h"
#include "surface.h"
#include "timelog.h"
#include "touch.h"
#include "ui_shell.h"
#include "ui_wifi.h"
#include "volume.h"
#include "wl_app.h"
#include "wl_dmabuf.h"
#include "wl_launch.h"
#include "wl_server.h"

struct shell {
	struct pk_display *disp;
	struct pk_touch touch;
	struct pk_comp comp;
	struct pk_loop loop;
	struct pk_metrics m;
	struct pk_timelog log;
	struct pk_ui ui;
	struct pk_wl *wl;
	struct pk_app app;
	struct pk_repaint rp;
	int tfd;          /* repaint-timern */
	bool timer_armed; /* tfd väntar */
	bool repaint_due; /* fönstret är nått: måla */
	int sfd;
	struct pk_volume vol;
	struct pk_battery bat; /* batterifältet och notisen när det blir lågt */
	int keys_fd, jack_fd; /* volymknapparna och hörlursuttaget, -1 = inga */
	bool keys_dropped, jack_dropped; /* SYN_DROPPED: vänta på SYN_REPORT */
	int vfd;              /* knapparnas timer: volymens upprepning, listen göms, strömknappens långa
			       * tryck, raden över appen göms */
	uint64_t vol_armed;   /* vfd:s tid, 0 = inte armerad */
	struct pk_power power;
	int power_fd;         /* strömknappen (tagen från logind), -1 = ingen */
	bool power_dropped;
	int meta_fd;          /* Windows-knappen utanför pekskärmen (tagen), -1 = ingen */
	bool meta_dropped;
	/* stderr och tidsloggen (--log) går via minnet; skrivs när loopen är ledig. */
	struct pk_logbuf errb, fileb;
	bool verbose;
	int frames; /* bildrutor sedan loopens senaste mätrad */
	uint64_t last_input; /* senaste tryck eller knapp: loggen väntar 200 ms efter den */
	uint64_t flush_max;  /* längsta loggskrivning sedan mätraden; räknas inte i loopens varv */
	struct pk_ctl ctl;   /* kontrollsocketen (pkctl) */
	struct pk_wake wake; /* 'wake' från pkpush, 'open' från pkopen, 'notify' från pknotis */
	struct pk_toast toast; /* notiserna överst (pknotis) */
	struct pk_chime chime; /* notisljudet */
	int exit_status;     /* Starta om skalet: PK_POWER_RESTART_STATUS, annars 0 */
	struct pk_appwatch aw; /* applistornas filer; fd -1 = läses bara vid start */
	const char *apps, *app_cmd, *app_user; /* --apps, --app, --app-user: som vid start */
	struct pk_audio audio; /* ljudvakten: hängd DSP, Starta om ljudet */
	const char *card_id, *master, *keys, *jack; /* --card-id, --master, --keys, --jack: mixern öppnas igen
						     * efter omstart */
	const char *audio_module; /* --audio-module, NULL = härleds ur sysfs */
	struct pk_cgroup cg;      /* apparnas cgroups: fryses med skärmen av */
	struct pk_sleep sleep;    /* skärmen av = allt sover utom ljudet */
	struct pk_wifi wifi;      /* wifi-vakten; wifi_fd -1 = av */
	int wifi_fd;              /* ICMP-socketen för ekot till gatewayen */
	const char *wifi_iface;
	uint16_t wifi_seq;
	struct pk_wifimenu wmenu; /* tryck på wifisymbolen */
	struct pk_orient orient;  /* accelerometern och rotationslåset */
};

#define LOOP_STATS 100

/* Pekskärmens (och pkctl:s) punkt är panelens: vriden till skärmens koordinater först. */
static void on_touch(void *data, const struct pk_touch_event *pev)
{
	struct shell *s = data;
	struct pk_touch_event e = *pev, *ev = &e;
	pk_comp_from_phys(&s->comp, pev->x, pev->y, &e.x, &e.y);
	if (pk_power_touch(&s->power, ev, pk_now_us())) /* strömmenyn överst; skärmen av: kastas */
		return;
	int choice;
	if (pk_wifimenu_touch(&s->wmenu, ev, &choice)) { /* sedan wifimenyn */
		if (choice >= PK_WIFIMENU_CONNECT && choice <= PK_WIFIMENU_MODULE &&
		    pk_wifi_manual(&s->wifi, PK_WIFI_STEP_CONNECT + choice, pk_now_us()))
			fprintf(stderr, "pekskal: wifi: steget för hand gick inte (ett steg kör redan?)\n");
		return;
	}
	if (pk_volume_touch(&s->vol, ev, pk_now_us())) /* sedan volymlisten */
		return;
	if (pk_toast_touch(&s->toast, ev)) /* notiserna överst */
		return;
	if (pk_battery_touch(&s->bat, ev)) /* och batteriets notis */
		return;
	pk_app_touch(&s->app, ev); /* klienten, annars tangentbord och hem */
}

/* Kontrollsocketens tryck: samma väg som pekskärmen, och loggen väntar som efter ett riktigt. */
/* Starta om skalet: loopen slutar, städningen återställer CRTC, och main avslutar med status. */
static void on_power_quit(void *data, int status)
{
	struct shell *s = data;
	s->exit_status = status;
	s->loop.quit = true;
}

/* Skärmen vriden: volymlisten och notisen under textraden, notiserna överst, strömmenyn mitt på. */
static void on_rotated(void *data, const struct pk_metrics *m)
{
	struct shell *s = data;
	int y = s->ui.home.line.y + s->ui.home.line.h;
	if (pk_volbar_set_metrics(&s->vol.bar, m, y) || pk_note_set_metrics(&s->bat.note, m, y) ||
	    pk_toast_set_metrics(&s->toast, m) ||
	    pk_power_set_metrics(&s->power, m) || pk_wifimenu_set_metrics(&s->wmenu, m))
		fprintf(stderr, "pekskal: volymlisten, notisen eller menyn kunde inte läggas ut (slut på minne)\n");
}

static void on_ctl_touch(void *data, const struct pk_touch_event *ev)
{
	struct shell *s = data;
	s->last_input = pk_now_us();
	on_touch(s, ev);
}

static void on_flip(void *data, uint64_t t_us)
{
	struct shell *s = data;
	pk_timelog_flip(&s->log, t_us);
	pk_repaint_flip(&s->rp, t_us);
	pk_wl_flip_done(s->wl, t_us);
	if (++s->frames == LOOP_STATS && s->log.out) {
		/* Stopp i loopen: längsta varv från poll-retur till nästa poll. */
		const char *fmt = "loop: längsta varv %.3f ms, längsta loggskrivning %.3f ms på %d bildrutor\n";
		double busy = s->loop.busy_max_us / 1000.0, flush = s->flush_max / 1000.0;
		fprintf(s->log.out, fmt, busy, flush, LOOP_STATS);
		if (s->verbose && s->log.out != stderr)
			fprintf(stderr, fmt, busy, flush, LOOP_STATS);
		s->loop.busy_max_us = 0;
		s->flush_max = 0;
		s->frames = 0;
	}
}

static void on_wl(void *data, int fd, short revents)
{
	(void)fd;
	(void)revents;
	struct shell *s = data;
	pk_wl_dispatch(s->wl);
}

static void set_timer(struct shell *s, int64_t us)
{
	struct itimerspec it = { .it_value = { us / 1000000, us % 1000000 * 1000 } };
	if (timerfd_settime(s->tfd, 0, &it, NULL) == 0)
		s->timer_armed = us > 0;
}

static void on_timer(void *data, int fd, short revents)
{
	(void)revents;
	struct shell *s = data;
	uint64_t n;
	if (read(fd, &n, sizeof(n)) == sizeof(n)) {
		s->timer_armed = false;
		s->repaint_due = true;
	}
}

static void on_vol_timer(void *data, int fd, short revents)
{
	(void)revents;
	struct shell *s = data;
	uint64_t n;
	if (read(fd, &n, sizeof(n)) == sizeof(n)) {
		s->vol_armed = 0;
		pk_volume_tick(&s->vol, pk_now_us());
		int suspends = s->sleep.suspends;
		pk_power_tick(&s->power, pk_now_us());
		if (s->wifi_fd >= 0 && s->sleep.suspends != suspends)
			pk_wifi_resumed(&s->wifi, pk_now_us()); /* rtl8723bs kommer inte alltid tillbaka */
		pk_app_tick(&s->app, pk_now_us());
		pk_audio_tick(&s->audio, pk_now_us());
		pk_sleep_audio(&s->sleep, pk_audio_playing(&s->audio), pk_now_us());
		pk_battery_tick(&s->bat, pk_now_us());
		pk_toast_tick(&s->toast, pk_now_us());
		if (s->wifi_fd >= 0)
			pk_wifi_tick(&s->wifi, pk_now_us());
		if (pk_orient_tick(&s->orient, pk_now_us()))
			pk_app_set_device_rot(&s->app, pk_orient_get(&s->orient));
	}
}

static uint64_t earliest(uint64_t a, uint64_t b)
{
	return !a ? b : !b || a < b ? a : b;
}

/* Volymens, strömknappens, radens, ljudvaktens, batteriets, notisernas, wifi-vaktens och accelerometerns nästa
 * tid på vfd; inget som väntar = ingen timer, så skalet sover. */
static void arm_vol_timer(struct shell *s)
{
	uint64_t d = earliest(earliest(pk_volume_deadline(&s->vol), pk_power_deadline(&s->power)),
			      earliest(pk_app_deadline(&s->app), pk_audio_deadline(&s->audio)));
	d = earliest(d, pk_battery_deadline(&s->bat));
	d = earliest(d, pk_toast_deadline(&s->toast));
	d = earliest(d, pk_orient_deadline(&s->orient));
	if (s->wifi_fd >= 0)
		d = earliest(d, pk_wifi_deadline(&s->wifi));
	if (s->vfd < 0 || d == s->vol_armed)
		return;
	struct itimerspec it = { .it_value = { d / 1000000, d % 1000000 * 1000 } };
	if (timerfd_settime(s->vfd, TFD_TIMER_ABSTIME, &it, NULL) == 0)
		s->vol_armed = d;
}

/*
 * Loggen skrivs bara när loopen är ledig (efter flip, inget skadat, ingen fd läsbar), högst var
 * 5:e s och inte inom 200 ms efter ett tryck.
 */
static void flush_log(struct shell *s, struct pk_logbuf *b, bool idle)
{
	uint64_t now = pk_now_us();
	int64_t wait = pk_logbuf_wait(b, now, s->last_input);
	if (wait == 0 && idle && !pk_loop_pending(&s->loop)) {
		pk_logbuf_flush(b, now);
		uint64_t took = pk_now_us() - now;
		s->loop.skip_us += took;
		if (took > s->flush_max)
			s->flush_max = took;
	}
	else if (wait > 0 && (s->loop.wake_ms < 0 || wait / 1000 + 1 < s->loop.wake_ms))
		s->loop.wake_ms = (int)(wait / 1000 + 1);
}

static void load_apps(struct pk_applist *l, const char *apps, const char *app_cmd, const char *app_user);

/* En applista har ändrats och ändringarna har lagt sig: läs om, annars väck loopen i tid. */
static void reload_apps(struct shell *s)
{
	uint64_t now = pk_now_us(), due = pk_appwatch_deadline(&s->aw);
	if (pk_appwatch_due(&s->aw, now)) {
		static struct pk_applist l;
		fprintf(stderr, "pekskal: applistan har ändrats, läses om\n");
		load_apps(&l, s->apps, s->app_cmd, s->app_user);
		pk_app_update_apps(&s->app, &l);
	} else if (due) {
		int ms = (int)((due - now) / 1000 + 1);
		if (s->loop.wake_ms < 0 || ms < s->loop.wake_ms)
			s->loop.wake_ms = ms;
	}
}

static void on_appwatch(void *data, int fd, short revents)
{
	(void)fd;
	(void)revents;
	struct shell *s = data;
	if (pk_appwatch_read(&s->aw, pk_now_us()) < 0) {
		fprintf(stderr, "pekskal: bevakningen av applistan slutade fungera\n");
		pk_loop_remove(&s->loop, s->aw.fd);
		pk_appwatch_finish(&s->aw);
	}
}

/*
 * Skadat och ingen flip på väg: måla i repaint-fönstret före nästa vblank (timern), så att det
 * som kommer under tiden, t.ex. klientens commit efter ett tryck, följer med i samma flip.
 */
static void show_wifi(struct shell *s);

static void prepare(void *data)
{
	struct shell *s = data;
	/* Skärmen av: ingen målning, och repaint-timern släpps. */
	bool on = pk_power_prepare(&s->power, pk_now_us());
	pk_home_set_lab(&s->ui.home, s->sleep.lab); /* menyn eller pkctl kan ha växlat */
	show_wifi(s);
	if (!on && s->timer_armed)
		set_timer(s, 0);
	if (!on)
		s->repaint_due = false;
	/* Accelerometern läses bara med skärmen på (och rotationen inte låst). */
	pk_orient_set_active(&s->orient, pk_power_screen_on(&s->power), pk_now_us());
	arm_vol_timer(s);
	if (on && pk_comp_has_damage(&s->comp) && !pk_display_flip_pending(s->disp)) {
		uint64_t now = pk_now_us();
		int64_t wait = s->repaint_due || s->tfd < 0 ? 0 : pk_repaint_delay(&s->rp, now);
		if (wait > 0) {
			if (!s->timer_armed)
				set_timer(s, wait);
		} else {
			if (s->timer_armed)
				set_timer(s, 0);
			s->repaint_due = false;
			pk_comp_paint(&s->comp, pk_display_back(s->disp));
			uint64_t done = pk_now_us();
			pk_timelog_drawn(&s->log, done);
			pk_repaint_paint_time(&s->rp, done - now);
			pk_repaint_painted(&s->rp, now);
			if (pk_display_flip(s->disp))
				s->loop.quit = true;
			pk_wl_painted(s->wl, done);
		}
	}
	reload_apps(s);
	pk_app_reap(&s->app); /* även utan signalfd: ett dött barn väcker loopen via sin socket */
	pk_wl_flush(s->wl);
	bool idle = (!on || !pk_comp_has_damage(&s->comp)) && !pk_display_flip_pending(s->disp) && !s->timer_armed;
	flush_log(s, &s->errb, idle);
	flush_log(s, &s->fileb, idle);
}

static void on_drm(void *data, int fd, short revents)
{
	(void)fd;
	(void)revents;
	struct shell *s = data;
	if (pk_display_dispatch(s->disp) < 0)
		s->loop.quit = true;
}

static void on_input(void *data, int fd, short revents)
{
	(void)fd;
	struct shell *s = data;
	s->last_input = pk_now_us();
	if (pk_touch_read(&s->touch) < 0 || (revents & (POLLHUP | POLLERR))) {
		fprintf(stderr, "pekskal: pekskärmen försvann\n");
		s->loop.quit = true;
	}
}

static void on_vol_input(void *data, int fd, short revents)
{
	struct shell *s = data;
	bool keys = fd == s->keys_fd;
	bool *dropped = keys ? &s->keys_dropped : &s->jack_dropped;
	s->last_input = pk_now_us();
	if (pk_volume_read(&s->vol, fd, dropped, pk_now_us()) < 0 || (revents & (POLLHUP | POLLERR))) {
		fprintf(stderr, "pekskal: %s försvann\n", keys ? "volymknapparna" : "hörlursuttaget");
		pk_loop_remove(&s->loop, fd);
		close(fd);
		if (keys) {
			s->keys_fd = -1;
			pk_volume_keys_lost(&s->vol, pk_now_us());
		} else {
			s->jack_fd = -1;
		}
	}
}

static void on_power_input(void *data, int fd, short revents)
{
	struct shell *s = data;
	s->last_input = pk_now_us();
	if (pk_power_read(&s->power, fd, &s->power_dropped, pk_now_us()) < 0 || (revents & (POLLHUP | POLLERR))) {
		fprintf(stderr, "pekskal: strömknappen försvann\n");
		pk_loop_remove(&s->loop, fd);
		close(fd);
		s->power_fd = -1;
		pk_powerkey_release(&s->power.key);
	}
}

/* Windows-knappen (egen enhet eller pekskärmens hemknapp): raden eller Hem. Skärmen av: inget. */
static void on_meta(void *data)
{
	struct shell *s = data;
	s->last_input = pk_now_us();
	if (pk_power_screen_on(&s->power))
		pk_app_meta(&s->app, pk_now_us());
}

static void on_touch_key(void *data, unsigned code, int value, uint64_t t_us)
{
	(void)code, (void)t_us;
	if (value == 1)
		on_meta(data);
}

static void on_meta_input(void *data, int fd, short revents)
{
	struct shell *s = data;
	if (pk_metakey_read(fd, &s->meta_dropped, on_meta, s) < 0 || (revents & (POLLHUP | POLLERR))) {
		fprintf(stderr, "pekskal: Windows-knappen försvann\n");
		pk_loop_remove(&s->loop, fd);
		close(fd);
		s->meta_fd = -1;
	}
}

static void on_mixer(void *data, int fd, short revents)
{
	struct shell *s = data;
	if (revents & (POLLHUP | POLLERR)) {
		fprintf(stderr, "pekskal: mixern försvann\n");
		pk_loop_remove(&s->loop, fd);
		return;
	}
	pk_volume_mixer(&s->vol);
}

/* Mixern, knapparna och uttaget. Saknas mixern blir det ingen volym, men skalet går. */
/* dmabuf för EGL-klienter, med renderingsnoden bredvid kortet som main_device (den öppnar Mesa). */
static void enable_dmabuf(struct shell *s)
{
	char *node = drmGetRenderDeviceNameFromFd(pk_display_fd(s->disp));
	struct stat st;
	struct pk_dmabuf_ctx *ctx = node && !stat(node, &st) ? pk_wl_enable_dmabuf(s->wl, st.st_rdev) : NULL;
	if (ctx) {
		fprintf(stderr, "pekskal: dmabuf via %s\n", node);
		if (s->verbose)
			pk_dmabuf_set_log(ctx, stderr);
	} else {
		fprintf(stderr, "pekskal: ingen dmabuf (renderingsnod %s), bara wl_shm\n", node ? node : "saknas");
	}
	free(node);
}

/* Mixern, knapparna och uttaget som inte redan är öppna (också efter Starta om ljudet: uttaget hör
 * till ljudkortets drivrutin och kan ha försvunnit med den). */
static void open_volume(struct shell *s, bool verbose)
{
	if (pk_mixer_open(&s->vol.mx, s->card_id, s->master, verbose, stderr))
		return;
	pk_volume_start(&s->vol);
	if (s->keys_fd < 0)
		s->keys_fd = pk_volume_open_input(s->keys, EV_KEY, KEY_VOLUMEUP, stderr);
	if (s->keys_fd < 0)
		fprintf(stderr, "pekskal: inga volymknappar\n");
	if (s->jack_fd < 0)
		s->jack_fd = pk_volume_open_input(s->jack, EV_SW, SW_HEADPHONE_INSERT, stderr);
	if (s->jack_fd < 0) {
		fprintf(stderr, "pekskal: inget hörlursuttag, högtalare och hörlurar som de är\n");
		return;
	}
	int in = pk_volume_jack_state(s->jack_fd);
	s->vol.jack = -1; /* switcharna sätts igen: mixern kan vara ny */
	if (in >= 0)
		pk_volume_jack(&s->vol, in);
	/* Samma enhet som knapparna: läs den en gång, annars blir varje knapptryck två steg. */
	struct stat a, b;
	if (s->keys_fd >= 0 && !fstat(s->keys_fd, &a) && !fstat(s->jack_fd, &b) && a.st_rdev == b.st_rdev) {
		close(s->jack_fd);
		s->jack_fd = -1;
	}
}

/* ---- Ljudvakten: omstartens steg mot skalets mixer, appar och barn ---- */

/* Vakten på mixerns kort, och hur ljudet startas om: --audio-module (modprobe), annars efter kortets
 * drivrutin i sysfs: SST unbind/bind, SOF modprobe. */
static void set_audio_card(struct shell *s)
{
	char dir[48], mod[PK_AUDIO_MODULE_MAX];
	struct pk_audio *a = &s->audio;
	snprintf(dir, sizeof(dir), "/proc/asound/card%d", s->vol.mx.card);
	pk_audio_set_card(a, dir, pk_now_us());
	pk_chime_set_card(&s->chime, dir); /* samtal: kortets inspelning är öppen */
	a->dsp_dev[0] = a->dsp_drv[0] = 0;
	const char *how = "--audio-module";
	snprintf(dir, sizeof(dir), "/sys/class/sound/card%d", s->vol.mx.card);
	if (s->audio_module) {
		snprintf(mod, sizeof(mod), "%s", s->audio_module);
	} else if (!pk_audio_find_sst(dir, a->dsp_dev, sizeof(a->dsp_dev), a->dsp_drv, sizeof(a->dsp_drv), mod,
				      sizeof(mod))) {
		snprintf(a->module, sizeof(a->module), "%s", mod);
		fprintf(stderr, "pekskal: ljudvakten på kort %d, SST: unbind/bind av %s i %s, maskindrivrutin %s\n",
			s->vol.mx.card, a->dsp_dev, a->dsp_drv, mod[0] ? mod : "(syns inte, laddas inte om)");
		return;
	} else {
		how = "kortets drivrutin";
		if (pk_audio_find_module(dir, mod, sizeof(mod))) {
			snprintf(mod, sizeof(mod), "%s", PK_AUDIO_MODULE);
			how = "standard, drivrutinen syns inte i sysfs";
		}
	}
	snprintf(s->audio.module, sizeof(s->audio.module), "%s", mod);
	fprintf(stderr, "pekskal: ljudvakten på kort %d, modul %s (%s)\n", s->vol.mx.card, s->audio.module, how);
}

static void audio_mixer_close(void *data)
{
	struct shell *s = data;
	if (s->vol.mx.fd >= 0)
		pk_loop_remove(&s->loop, s->vol.mx.fd);
	pk_volume_finish(&s->vol);
}

static bool audio_mixer_open(void *data)
{
	struct shell *s = data;
	int keys = s->keys_fd, jack = s->jack_fd;
	open_volume(s, s->verbose);
	if (!pk_volume_active(&s->vol)) {
		pk_audio_set_card(&s->audio, NULL, pk_now_us()); /* inget gammalt kortnummer */
		pk_chime_set_card(&s->chime, NULL);
		return false;
	}
	pk_loop_add(&s->loop, s->vol.mx.fd, on_mixer, s);
	if (s->keys_fd >= 0 && s->keys_fd != keys)
		pk_loop_add(&s->loop, s->keys_fd, on_vol_input, s);
	if (s->jack_fd >= 0 && s->jack_fd != jack)
		pk_loop_add(&s->loop, s->jack_fd, on_vol_input, s);
	set_audio_card(s);
	return true;
}

static void audio_release(void *data)
{
	struct shell *s = data;
	if (s->app.audio_sock)
		pk_app_release_audio(s->app.audio_sock);
}

/* Skalets appar (deras sessioner) och pkspelare som håller ljudkortet. */
static int audio_holders(void *data, struct pk_audio_holder *out, int max)
{
	struct shell *s = data;
	pid_t apps[PK_APP_MAX];
	for (int i = 0; i < PK_APP_MAX; i++)
		apps[i] = s->app.e[i].used ? s->app.e[i].pid : 0;
	uid_t player = s->app.user.drop ? s->app.user.uid : getuid(); /* pkspelare kör som appanvändaren */
	return pk_audio_holders("/proc", getpid(), s->vol.mx.card, player, apps, PK_APP_MAX, out, max, stderr);
}

/* sig till hållaren och, för en app, till hållarens processgrupp. */
static void audio_signal(void *data, const struct pk_audio_holder *h, int sig)
{
	(void)data;
	fprintf(stderr, "pekskal: ljudet: signal %d till pid %d", sig, (int)h->pid);
	if (h->pgrp > 1) {
		fprintf(stderr, " och grupp %d", (int)h->pgrp);
		kill(-h->pgrp, sig);
	}
	fprintf(stderr, "\n");
	kill(h->pid, sig);
}

static bool audio_alive(void *data, pid_t pid)
{
	(void)data;
	return !kill(pid, 0) || errno == EPERM;
}

static pid_t audio_spawn(void *data, char *const argv[])
{
	(void)data;
	return pk_audio_spawn(argv, stderr);
}

static pid_t audio_write(void *data, const char *path, const char *text)
{
	(void)data;
	return pk_audio_write(path, text, stderr);
}

static bool audio_card_ready(void *data)
{
	struct shell *s = data;
	return pk_mixer_find(s->card_id, false, NULL) >= 0;
}

static void audio_hung(void *data, uint64_t now_us, bool first)
{
	struct shell *s = data;
	if (pk_power_restart_audio(&s->power, now_us, first ? PK_POWER_AUDIO_NOTICE : PK_POWER_AUDIO_QUIET))
		fprintf(stderr, "pekskal: ljudet hängde sig, men ett val i strömmenyn pågår\n");
}

static const struct pk_audio_ops audio_ops = {
	.mixer_close = audio_mixer_close,
	.mixer_open = audio_mixer_open,
	.release = audio_release,
	.holders = audio_holders,
	.signal = audio_signal,
	.alive = audio_alive,
	.spawn = audio_spawn,
	.write = audio_write,
	.card_ready = audio_card_ready,
	.hung = audio_hung,
};

static void on_reap(void *data, pid_t pid, int status)
{
	struct shell *s = data;
	if (pk_wifi_child(&s->wifi, pid, status, pk_now_us()))
		pk_wifi_refresh(&s->wifi); /* radion eller modulen kan ha gått och kommit */
	else if (!pk_chime_child(&s->chime, pid, status))
		pk_audio_child(&s->audio, pid, status, pk_now_us());
}

static void on_audio_inotify(void *data, int fd, short revents)
{
	(void)fd;
	(void)revents;
	struct shell *s = data;
	pk_audio_inotify(&s->audio, pk_now_us());
	pk_sleep_audio(&s->sleep, pk_audio_playing(&s->audio), pk_now_us());
}

/* ---- Skärmen av: apparna fryses, suspend när inget spelar ---- */

/* Skärmen släcks eller tänds: apparna fryses eller tinas, batteriets notis och notiserna överst
 * väntar till skärmen är på. */
static void sleep_freeze(void *data, bool frozen)
{
	struct shell *s = data;
	pk_app_freeze(&s->app, frozen);
	pk_battery_set_asleep(&s->bat, frozen, pk_now_us());
	pk_toast_set_asleep(&s->toast, frozen, pk_now_us());
	s->wifi.off = frozen;
}

static bool sleep_playing(void *data)
{
	struct shell *s = data;
	return pk_audio_playing(&s->audio) || pk_audio_busy(&s->audio);
}

/* Loggen ut först: skrivningen till /sys/power/state återvänder först efter väckningen. */
static int sleep_suspend(void *data)
{
	struct shell *s = data;
	pk_logbuf_flush(&s->errb, pk_now_us());
	pk_logbuf_flush(&s->fileb, pk_now_us());
	return pk_sleep_suspend_default(PK_SLEEP_POWER_STATE, stderr);
}

/* Ingen suspend medan någon är inloggad över SSH (plattan vore onåbar tills knappen trycks) eller
 * medan en app med '|vaken' kör (t.ex. en telefon som ska ta emot samtal). */
static const char *sleep_hold(void *data)
{
	struct shell *s = data;
	static char why[PK_SLEEP_HELD_MAX];
	if (pk_sleep_ssh_sessions("/proc"))
		return "ssh";
	const char *app = pk_app_awake(&s->app);
	if (!app)
		return NULL;
	snprintf(why, sizeof(why), "app %s", app);
	return why;
}

/* wake från pkpush: appens cgroup tinas (viloläget fryser apparna när skärmen släcks). */
static void wake_thaw(void *data, int app)
{
	pk_app_thaw(data, app);
}

/* Tryck på en notis överst: som ett tryck på appens ruta. */
static void on_toast_tap(void *data, int app)
{
	struct shell *s = data;
	if (s->app.cur != app && s->ui.home.on_app)
		s->ui.home.on_app(s->ui.home.app_data, app);
}

/* xdg_activation_v1: en app vill visas (wake.h). */
static bool on_activate(void *data, struct wl_client *c, bool trusted, bool launch)
{
	struct shell *s = data;
	return pk_wake_activate(&s->wake, c, trusted, launch, pk_now_us());
}

static const struct pk_sleep_ops sleep_ops = {
	.freeze = sleep_freeze,
	.playing = sleep_playing,
	.suspend = sleep_suspend,
	.hold = sleep_hold,
};

/* Sömnen: governor, pekskärmens inhibited, strömknappen som väckningskälla. */
static void setup_sleep(struct shell *s, const char *governor, int suspend_s, bool inhibit)
{
	struct pk_sleep *z = &s->sleep;
	pk_sleep_init(z, &sleep_ops, s, stderr);
	snprintf(z->gov, sizeof(z->gov), "%s", governor);
	if (*governor)
		snprintf(z->cpufreq, sizeof(z->cpufreq), "%s", PK_SLEEP_CPUFREQ);
	snprintf(z->state, sizeof(z->state), "%s", PK_SLEEP_STATE);
	snprintf(z->lab_path, sizeof(z->lab_path), "%s", PK_SLEEP_LAB);
	pk_sleep_lab_load(z);
	z->suspend_ms = (uint64_t)suspend_s * 1000;
	if (inhibit && pk_sleep_input_sysfs(s->touch.fd, "device/inhibited", z->inhibit, sizeof(z->inhibit)) == 0 &&
	    access(z->inhibit, W_OK)) {
		fprintf(stderr, "pekskal: %s: %s\n", z->inhibit, strerror(errno));
		z->inhibit[0] = 0;
	}
	pk_sleep_recover(z);
	char wake[128];
	if (s->power_fd >= 0 && suspend_s) {
		/* Knappens plattformsenhet (axp20x-pek) bär power/wakeup; annars inputN:s egen. */
		if (pk_sleep_input_sysfs(s->power_fd, "device/device/power/wakeup", wake, sizeof(wake)) ||
		    access(wake, F_OK))
			pk_sleep_input_sysfs(s->power_fd, "device/power/wakeup", wake, sizeof(wake));
		pk_sleep_wakeup(wake, stderr);
	} else if (suspend_s) {
		fprintf(stderr, "pekskal: ingen strömknapp att väcka plattan med: ingen suspend\n");
		z->suspend_ms = 0;
	}
	fprintf(stderr, "pekskal: med skärmen av: governor %s, suspend %s, pekskärmen %s\n",
		*governor ? governor : "orörd", z->suspend_ms ? "efter tystnad" : "aldrig",
		z->inhibit[0] ? "avstängd (inhibited)" : "läses och kastas");
	s->power.sleep = z;
}

/* ---- Wifi-vakten: eko till gatewayen, steg i ett barn ---- */

static int wifi_probe(void *data)
{
	struct shell *s = data;
	struct in_addr gw;
	pk_wifi_refresh(&s->wifi);
	if (pk_wifi_gateway(PK_WIFI_ROUTE, s->wifi_iface, &gw))
		return -1;
	if (pk_wifi_ping_send(s->wifi_fd, gw, ++s->wifi_seq)) {
		if (!s->wifi.waiting) /* en gång per tapp */
			fprintf(stderr, "pekskal: wifi: eko till %s: %s\n", inet_ntoa(gw), strerror(errno));
		return -1;
	}
	return 0;
}

static pid_t wifi_run(void *data, const char *cmd)
{
	(void)data;
	char *argv[] = { "/bin/sh", "-c", (char *)cmd, NULL };
	return pk_audio_spawn(argv, stderr);
}

static const struct pk_wifi_ops wifi_ops = { .probe = wifi_probe, .run = wifi_run };

static void on_wifi(void *data, int fd, short revents)
{
	(void)revents;
	struct shell *s = data;
	if (pk_wifi_ping_read(fd) > 0)
		pk_wifi_answer(&s->wifi, pk_now_us());
}

/* Wifisymbolen i textraden och, om den är öppen, menyns rader: efter vaktens läge. */
static void show_wifi(struct shell *s)
{
	if (!s->wifi_iface || !*s->wifi_iface)
		return;
	struct pk_wifi *w = &s->wifi;
	pk_home_set_wifi(&s->ui.home, pk_wifi_look(w), w->step, w->signal);
	if (s->wmenu.open) {
		char text[PK_WIFI_TEXT_MAX];
		pk_wifi_menu_text(w, pk_now_us(), text, sizeof(text));
		pk_wifimenu_set(&s->wmenu, text, w->child != 0);
	}
}

/* Tryck på wifisymbolen: menyn med länken läst nyss. */
static void on_wifi_field(void *data)
{
	struct shell *s = data;
	char text[PK_WIFI_TEXT_MAX];
	pk_wifi_refresh(&s->wifi);
	pk_wifi_menu_text(&s->wifi, pk_now_us(), text, sizeof(text));
	if (pk_wifimenu_show(&s->wmenu, text, s->wifi.child != 0))
		fprintf(stderr, "pekskal: wifimenyn: slut på minne\n");
}

/* Wifi-vakten för iface; finns inte gränssnittet eller ingen ICMP-socket: ingen vakt, men symbolen
 * och stegen för hand i menyn. */
static void setup_wifi(struct shell *s, const char *iface)
{
	char path[64];
	s->wifi_iface = iface;
	pk_wifi_init(&s->wifi, &wifi_ops, s, stderr, iface, pk_now_us());
	pk_wifimenu_init(&s->wmenu, s->ui.comp, s->ui.font, &s->ui.home.m);
	if (!*iface)
		return;
	pk_wifi_refresh(&s->wifi);
	pk_home_set_on_wifi(&s->ui.home, on_wifi_field, s);
	if (strlen(iface) >= 16 || snprintf(path, sizeof(path), "/sys/class/net/%s", iface) < 0 || access(path, F_OK)) {
		fprintf(stderr, "pekskal: inget %s: ingen wifi-vakt\n", iface);
		return;
	}
	s->wifi_fd = pk_wifi_ping_open(stderr);
	s->wifi.watching = s->wifi_fd >= 0;
	if (s->wifi_fd >= 0)
		fprintf(stderr, "pekskal: wifi-vakt på %s: eko till gatewayen var %d s\n", iface, PK_WIFI_POLL_MS / 1000);
}

static void on_signal(void *data, int fd, short revents)
{
	(void)revents;
	struct shell *s = data;
	struct signalfd_siginfo si;
	if (read(fd, &si, sizeof(si)) != sizeof(si))
		return;
	if (si.ssi_signo == SIGCHLD) {
		pk_app_reap(&s->app);
		return;
	}
	fprintf(stderr, "pekskal: signal %u, avslutar\n", si.ssi_signo);
	s->loop.quit = true;
}

/*
 * Allt som finns nu (kod, ytor, dumb buffers, buffertar) låses i minnet: under last ska ett tryck
 * inte vänta på att skalets sidor läses in från swap. Ytor som skapas senare låses var för sig.
 */
static void lock_memory(struct shell *s)
{
	if (mlockall(MCL_CURRENT)) {
		fprintf(stderr, "pekskal: mlockall: %s, minnet låses inte\n", strerror(errno));
		return;
	}
	s->comp.lock = true;
	long kb = -1;
	char line[128];
	FILE *f = fopen("/proc/self/status", "re");
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "VmLck: %ld kB", &kb) == 1)
			break;
	if (f)
		fclose(f);
	fprintf(stderr, "pekskal: %.1f MB låsta i minnet\n", kb / 1024.0);
}

/* Bara om signalfd inte gick att få. */
static struct shell *sig_shell;
static void on_signal_handler(int sig)
{
	(void)sig;
	sig_shell->loop.quit = 1;
}

/* SIGCHLD utan signalfd: bara att poll() avbryts, så att prepare skördar barnet (pk_app_reap) och
 * ljudets omstart går vidare direkt i stället för efter PK_AUDIO_EXEC_MS. */
static void on_sigchld_handler(int sig)
{
	(void)sig;
}

static void usage(void)
{
	fprintf(stderr, "användning: pekskal [--card /dev/dri/card1] [--input /dev/input/event0]\n"
			"                [--mm BREDDxHÖJD] [--log FIL] [--font TTF] [--socket NAMN]\n"
			"                [--repaint-ms MS (auto = följ målningstiden, 4–12 ms; 0 = måla direkt)]\n"
			"                [--apps FIL] [--app KOMMANDO (\"\" = ingen)] [--app-user ANVÄNDARE (phablet)]\n"
			"                [--swap-xy] [--invert-x] [--invert-y]\n"
			"                [--card-id ID (rt5640)] [--master ELEMENT] [--keys DEV] [--jack DEV] [--verbose]\n"
			"                [--nice N (-10)] [--ctl SÖKVÄG (/run/pekskal/ctl, \"\" = av)]\n"
			"                [--wake-sock SÖKVÄG (/run/pekskal-wake.sock, \"\" = av)]\n"
			"                [--power DEV (\"\" = rör inte strömknappen)]\n"
			"                [--audio-module NAMN (ljudprocessorns, ur sysfs; annars " PK_AUDIO_MODULE ")]\n"
			"                [--cgroup KATALOG (skalets egen, \"\" = frys inga appar)]\n"
			"                [--sleep-governor NAMN (" PK_SLEEP_GOVERNOR ", \"\" = rör inte)]\n"
			"                [--suspend-s S (120, 0 = aldrig)] [--no-inhibit]\n"
			"                [--wifi IFACE (" PK_WIFI_IFACE ", \"\" = ingen wifi-vakt)]\n");
}

/* Appanvändarens lista: som root i dess hem, annars i vårt eget. false om sökvägen inte finns. */
static bool user_apps_path(const char *app_user, char *path, size_t size)
{
	const char *home = geteuid() == 0 ? NULL : getenv("HOME");
	struct passwd *pw = geteuid() == 0 ? getpwnam(app_user) : NULL;
	if (pw)
		home = pw->pw_dir;
	return home && snprintf(path, size, "%s/%s", home, PK_APPLIST_USER) < (int)size;
}

/*
 * Applistan: --apps FIL vinner, sedan --app (en rad), annars /etc/pekskal/apps.conf följd av
 * appanvändarens ~/.config/pekskal/apps.conf. Ingen lista alls: 'Terminal|foot'.
 */
static void load_apps(struct pk_applist *l, const char *apps, const char *app_cmd, const char *app_user)
{
	l->n = 0;
	if (apps) {
		if (pk_applist_load(l, apps, stderr) >= 0)
			return;
		if (errno == ENOENT)
			fprintf(stderr, "pekskal: %s: %s\n", apps, strerror(errno));
	} else if (app_cmd) {
		if (*app_cmd)
			pk_applist_single(l, app_cmd, stderr);
		return;
	} else {
		int found = pk_applist_load(l, PK_APPLIST_SYSTEM, stderr) >= 0;
		char path[512];
		if (user_apps_path(app_user, path, sizeof(path)))
			found |= pk_applist_load(l, path, stderr) >= 0;
		if (found)
			return;
	}
	fprintf(stderr, "pekskal: ingen applista, en ruta Terminal|foot\n");
	pk_applist_default(l);
}

/* Bevaka filerna som load_apps läser (inte --app); ändras de läses listan om. */
static void watch_apps(struct shell *s)
{
	s->aw.fd = -1;
	if (s->app_cmd && !s->apps)
		return;
	if (pk_appwatch_init(&s->aw, stderr) < 0)
		return;
	char path[PATH_MAX];
	if (s->apps) {
		if (s->apps[0] == '/' || !realpath(s->apps, path))
			snprintf(path, sizeof(path), "%s", s->apps);
		pk_appwatch_add(&s->aw, path);
	} else {
		pk_appwatch_add(&s->aw, PK_APPLIST_SYSTEM);
		if (user_apps_path(s->app_user, path, sizeof(path)))
			pk_appwatch_add(&s->aw, path);
	}
	if (!s->aw.n)
		pk_appwatch_finish(&s->aw);
	else
		pk_loop_add(&s->loop, s->aw.fd, on_appwatch, s);
}

int main(int argc, char **argv)
{
	const char *card = "/dev/dri/card1", *input = "/dev/input/event0", *logpath = NULL;
	const char *font = PK_DEFAULT_FONT;
	const char *socket = NULL;
	int repaint_ms = PK_REPAINT_AUTO;
	const char *app_cmd = NULL, *apps = NULL, *app_user = PK_APP_DEFAULT_USER;
	int flag_w_mm = 0, flag_h_mm = 0;
	unsigned touch_flags = 0;
	const char *card_id = PK_MIXER_CARD_ID, *master = NULL, *keys = NULL, *jack = NULL, *power = NULL, *audio_module = NULL;
	const char *cgroup = NULL, *governor = PK_SLEEP_GOVERNOR;
	int suspend_s = PK_SLEEP_SUSPEND_MS / 1000;
	bool inhibit = true;
	const char *wifi = PK_WIFI_IFACE;
	const char *accel = PK_ORIENT_ROOT;
	bool verbose = false;
	int nice = PK_PRIO_DEFAULT_NICE;
	const char *ctl = PK_CTL_DEFAULT, *wake_sock = PK_CTL_WAKE_DEFAULT;
	static const struct option opts[] = {
		{ "card", required_argument, NULL, 'c' },
		{ "input", required_argument, NULL, 'i' },
		{ "mm", required_argument, NULL, 'm' },
		{ "log", required_argument, NULL, 'l' },
		{ "font", required_argument, NULL, 'f' },
		{ "socket", required_argument, NULL, 'w' },
		{ "repaint-ms", required_argument, NULL, 'r' },
		{ "app", required_argument, NULL, 'a' },
		{ "apps", required_argument, NULL, 'A' },
		{ "app-user", required_argument, NULL, 'u' },
		{ "swap-xy", no_argument, NULL, 's' },
		{ "invert-x", no_argument, NULL, 'x' },
		{ "invert-y", no_argument, NULL, 'y' },
		{ "card-id", required_argument, NULL, 'C' },
		{ "master", required_argument, NULL, 'V' },
		{ "keys", required_argument, NULL, 'k' },
		{ "jack", required_argument, NULL, 'j' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "nice", required_argument, NULL, 'n' },
		{ "ctl", required_argument, NULL, 'S' },
		{ "wake-sock", required_argument, NULL, 'W' },
		{ "power", required_argument, NULL, 'P' },
		{ "audio-module", required_argument, NULL, 'M' },
		{ "cgroup", required_argument, NULL, 'G' },
		{ "sleep-governor", required_argument, NULL, 'g' },
		{ "suspend-s", required_argument, NULL, 'z' },
		{ "no-inhibit", no_argument, NULL, 'I' },
		{ "wifi", required_argument, NULL, 'F' },
		{ "accel", required_argument, NULL, 'X' },
		{ "help", no_argument, NULL, 'h' },
		{ 0 },
	};
	for (int o; (o = getopt_long(argc, argv, "", opts, NULL)) != -1;) {
		switch (o) {
		case 'c': card = optarg; break;
		case 'i': input = optarg; break;
		case 'l': logpath = optarg; break;
		case 'f': font = optarg; break;
		case 'w': socket = optarg; break;
		case 'a': app_cmd = optarg; break;
		case 'A': apps = optarg; break;
		case 'u': app_user = optarg; break;
		case 'C': card_id = optarg; break;
		case 'V': master = optarg; break;
		case 'k': keys = optarg; break;
		case 'j': jack = optarg; break;
		case 'v': verbose = true; break;
		case 'S': ctl = optarg; break;
		case 'W': wake_sock = optarg; break;
		case 'P': power = optarg; break;
		case 'G': cgroup = optarg; break;
		case 'I': inhibit = false; break;
		case 'F': wifi = optarg; break;
		case 'X': accel = optarg; break;
		case 'g':
			if (strlen(optarg) >= PK_SLEEP_GOV_MAX || strspn(optarg, "abcdefghijklmnopqrstuvwxyz_") != strlen(optarg)) {
				usage();
				return 2;
			}
			governor = optarg;
			break;
		case 'z':
			if (sscanf(optarg, "%d", &suspend_s) != 1 || suspend_s < 0 || suspend_s > 86400) {
				usage();
				return 2;
			}
			break;
		case 'M':
			/* Ett modulnamn, inget som modprobe kan läsa som en flagga eller sökväg. */
			if (!*optarg || *optarg == '-' || strlen(optarg) >= PK_AUDIO_MODULE_MAX ||
			    strspn(optarg, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(optarg)) {
				usage();
				return 2;
			}
			audio_module = optarg;
			break;
		case 'n':
			if (sscanf(optarg, "%d", &nice) != 1 || nice < -20 || nice > 19) {
				usage();
				return 2;
			}
			break;
		case 'r':
			if (strcmp(optarg, "auto") == 0)
				repaint_ms = PK_REPAINT_AUTO;
			else if (sscanf(optarg, "%d", &repaint_ms) != 1 || repaint_ms < 0 || repaint_ms > 16) {
				usage();
				return 2;
			}
			break;
		case 's': touch_flags |= PK_TOUCH_SWAP_XY; break;
		case 'x': touch_flags |= PK_TOUCH_INVERT_X; break;
		case 'y': touch_flags |= PK_TOUCH_INVERT_Y; break;
		case 'm':
			if (sscanf(optarg, "%dx%d", &flag_w_mm, &flag_h_mm) != 2 || flag_w_mm <= 0 ||
			    flag_h_mm <= 0) {
				usage();
				return 2;
			}
			break;
		default: usage(); return o == 'h' ? 0 : 2;
		}
	}

	pk_prio_raise(nice, stderr);
	static struct shell s;
	s.touch.fd = -1;
	s.tfd = -1;
	s.vfd = s.keys_fd = s.jack_fd = s.power_fd = s.meta_fd = s.wifi_fd = -1;
	s.vol.mx.fd = -1;
	s.aw.fd = -1;
	s.verbose = verbose;
	int logfd = -1;
	if (logpath && (logfd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666)) < 0) {
		fprintf(stderr, "pekskal: %s: %s\n", logpath, strerror(errno));
		return 1;
	}
	/*
	 * Från och med nu går stderr till minnet. Alla fprintf(stderr, …), även i modulerna, blir då
	 * en memcpy; write() görs i loopen när den är ledig och vid avslut. Barnet skriver med fd 2.
	 */
	FILE *real_err = stderr, *logf;
	pk_logbuf_init(&s.errb, STDERR_FILENO, NULL);
	pk_logbuf_init(&s.fileb, logfd, NULL);
	FILE *errf = pk_logbuf_file(&s.errb);
	if (errf)
		stderr = errf;
	logf = logfd < 0 ? stderr : pk_logbuf_file(&s.fileb);
	pk_logbuf_on_crash(&s.errb, logfd < 0 ? NULL : &s.fileb);
	pk_timelog_init(&s.log, logf);
	pk_repaint_init(&s.rp, repaint_ms, stderr);
	if (repaint_ms && (s.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)) < 0)
		fprintf(stderr, "pekskal: timerfd: %s, målar direkt\n", strerror(errno));

	/* Signaler som fd, så att loopen tar dem och städar på vanligt sätt. */
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGHUP);
	sigaddset(&mask, SIGCHLD);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	s.sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
	if (s.sfd < 0) {
		/* Utan SA_RESTART avbryts poll() och loopen ser quit. */
		fprintf(stderr, "pekskal: signalfd: %s, använder signalhanterare\n", strerror(errno));
		sig_shell = &s;
		struct sigaction sa = { .sa_handler = on_signal_handler };
		sigemptyset(&sa.sa_mask);
		sigaction(SIGINT, &sa, NULL);
		sigaction(SIGTERM, &sa, NULL);
		sigaction(SIGHUP, &sa, NULL);
		struct sigaction chld = { .sa_handler = on_sigchld_handler, .sa_flags = SA_NOCLDSTOP };
		sigemptyset(&chld.sa_mask);
		sigaction(SIGCHLD, &chld, NULL);
		sigprocmask(SIG_UNBLOCK, &mask, NULL);
	}

	int ret = 1;
	s.disp = pk_display_open_kms(card);
	if (!s.disp)
		goto out;
	s.m.w_px = pk_display_width(s.disp);
	s.m.h_px = pk_display_height(s.disp);
	/* --mm vinner (i915/VBT kan ljuga), sedan connectorn, sist 7-tumsstandarden. */
	pk_display_mm(s.disp, &s.m.w_mm, &s.m.h_mm);
	if (flag_w_mm) {
		s.m.w_mm = flag_w_mm;
		s.m.h_mm = flag_h_mm;
	} else if (!s.m.w_mm || !s.m.h_mm) {
		s.m.w_mm = PK_DEFAULT_W_MM;
		s.m.h_mm = PK_DEFAULT_H_MM;
	}
	fprintf(stderr, "pekskal: %dx%d px, %dx%d mm\n", s.m.w_px, s.m.h_px, s.m.w_mm, s.m.h_mm);
	pk_display_set_flip_cb(s.disp, on_flip, &s);

	if (pk_touch_open(&s.touch, input, s.m.w_px, s.m.h_px, touch_flags, on_touch, &s))
		goto out;

	pk_comp_init(&s.comp, s.m.w_px, s.m.h_px);
	if (pk_ui_init(&s.ui, &s.comp, &s.m, font))
		goto out;
	s.ui.log = &s.log;

	s.wl = pk_wl_create(&s.comp, s.disp, s.m.w_mm, s.m.h_mm);
	if (!s.wl)
		goto out;
	enable_dmabuf(&s);
	if (verbose)
		pk_wl_set_mouse_log(s.wl, stderr);
	int listen = pk_wl_listen_default(s.wl, socket);
	if (listen < 0) {
		fprintf(stderr, "pekskal: kunde inte öppna wayland-socketen %s i XDG_RUNTIME_DIR (%s)\n",
			socket ? socket : "wayland-N", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "osatt");
		goto out;
	}
	if (listen)
		fprintf(stderr, "pekskal: XDG_RUNTIME_DIR saknas och ingen --socket: ingen wayland-socket, "
				"appen nås bara via app-rutan\n");
	else
		fprintf(stderr, "pekskal: WAYLAND_DISPLAY=%s\n", pk_wl_socket(s.wl));
	if (pk_app_init(&s.app, &s.ui, s.wl, &s.log))
		goto out;
	s.app.rp = &s.rp;
	if (!pk_cg_init(&s.cg, cgroup, stderr))
		s.app.cg = &s.cg;
	if (pk_volume_init(&s.vol, &s.ui, stderr))
		goto out;
	if (pk_battery_init(&s.bat, &s.ui, PK_BAT_ROOT, stderr, pk_now_us()))
		goto out;
	pk_toast_init(&s.toast, &s.comp, s.ui.font, &s.ui.home.m);
	pk_toast_set_on_tap(&s.toast, on_toast_tap, &s);
	s.vfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (s.vfd < 0)
		fprintf(stderr, "pekskal: timerfd för knapparna: %s\n", strerror(errno));
	s.card_id = card_id;
	s.master = master;
	s.keys = keys;
	s.jack = jack;
	open_volume(&s, verbose);
	pk_audio_init(&s.audio, &audio_ops, &s, stderr);
	s.audio.verbose = verbose;
	/* Notisljudet spelas som appanvändaren (samma dmix som apparna), aldrig som root. */
	pk_chime_init(&s.chime, PK_CHIME_PATH, stderr);
	s.chime.spawn_data = &s.app.user;
	s.audio_module = audio_module;
	if (audio_module)
		snprintf(s.audio.module, sizeof(s.audio.module), "%s", audio_module);
	if (s.vol.mx.card >= 0) {
		set_audio_card(&s);
	} else {
		fprintf(stderr, "pekskal: inget ljudkort: ingen ljudvakt\n");
	}
	if (pk_power_init(&s.power, &s.ui, s.disp, s.wl, &s.app, stderr))
		goto out;
	s.power.quit = on_power_quit;
	s.app.rot_cb = on_rotated;
	s.app.rot_data = &s;
	/* Skärmen i plattans läge (eller låsets) från start; sensorn läses när loopen går. */
	pk_orient_init(&s.orient, accel, PK_ORIENT_LOCK, stderr);
	s.power.orient = &s.orient;
	pk_app_set_device_rot(&s.app, pk_orient_get(&s.orient));
	s.power.quit_data = &s;
	s.power.audio = &s.audio;
	s.power.chime = &s.chime;
	pk_battery_guard_load(&s.bat, PK_BAT_GUARD_PATH, PK_BAT_GUARD_STATE, pk_now_us());
	s.power.bat = &s.bat;
	s.app.reap_cb = on_reap;
	s.app.reap_data = &s;
	/* Strömknappen tas ifrån logind; inte pekskärmen eller volymknapparna om de också har KEY_POWER. */
	if (!power || *power) {
		int skip[] = { s.touch.fd, s.keys_fd };
		s.power_fd = pk_power_open_input(power, skip, 2, stderr);
	}
	/* Windows-knappen: pekskärmens hemknapp i dess ström, och en egen enhet om det finns en. */
	s.touch.key_cb = on_touch_key;
	s.touch.key_data = &s;
	setup_sleep(&s, governor, suspend_s, inhibit);
	setup_wifi(&s, wifi);
	int meta_skip[] = { s.touch.fd, s.keys_fd, s.jack_fd, s.power_fd };
	s.meta_fd = pk_metakey_open(NULL, meta_skip, 4, stderr);
	static struct pk_applist apps_list;
	s.apps = apps;
	s.app_cmd = app_cmd;
	s.app_user = app_user;
	load_apps(&apps_list, apps, app_cmd, app_user);
	if (pk_app_set_apps(&s.app, &apps_list, app_user))
		fprintf(stderr, "pekskal: app-rutorna startar inga appar\n");
	pk_app_set_recent_path(&s.app, PK_RECENT_PATH);
	lock_memory(&s);

	pk_loop_init(&s.loop);
	pk_loop_set_prepare(&s.loop, prepare, &s);
	pk_loop_add(&s.loop, pk_display_fd(s.disp), on_drm, &s);
	pk_loop_add(&s.loop, s.touch.fd, on_input, &s);
	pk_loop_add(&s.loop, pk_wl_fd(s.wl), on_wl, &s);
	if (s.tfd >= 0)
		pk_loop_add(&s.loop, s.tfd, on_timer, &s);
	if (s.sfd >= 0)
		pk_loop_add(&s.loop, s.sfd, on_signal, &s);
	if (pk_volume_active(&s.vol))
		pk_loop_add(&s.loop, s.vol.mx.fd, on_mixer, &s);
	if (s.vfd >= 0)
		pk_loop_add(&s.loop, s.vfd, on_vol_timer, &s);
	if (s.keys_fd >= 0)
		pk_loop_add(&s.loop, s.keys_fd, on_vol_input, &s);
	if (s.jack_fd >= 0)
		pk_loop_add(&s.loop, s.jack_fd, on_vol_input, &s);
	if (s.power_fd >= 0)
		pk_loop_add(&s.loop, s.power_fd, on_power_input, &s);
	if (s.wifi_fd >= 0)
		pk_loop_add(&s.loop, s.wifi_fd, on_wifi, &s);
	if (s.meta_fd >= 0)
		pk_loop_add(&s.loop, s.meta_fd, on_meta_input, &s);
	if (pk_audio_watch(&s.audio, PK_AUDIO_SND_DIR) >= 0)
		pk_loop_add(&s.loop, s.audio.ifd, on_audio_inotify, &s);
	watch_apps(&s);
	s.wake = (struct pk_wake){ .app = &s.app, .power = &s.power, .toast = &s.toast, .chime = &s.chime,
				   .thaw = wake_thaw, .thaw_data = &s.app };
	pk_wl_set_activate_cb(s.wl, on_activate, &s);
	/* Utan kontrollsocket går skalet som vanligt. */
	if (*ctl && !pk_ctl_init(&s.ctl, &s.loop, &s.app, &s.vol, on_ctl_touch, &s, stderr)) {
		s.ctl.power = &s.power;
		s.ctl.wake = &s.wake;
		if (*s.wifi_iface)
			s.ctl.wifi = &s.wifi;
		if (pk_ctl_listen(&s.ctl, ctl))
			fprintf(stderr, "pekskal: ingen kontrollsocket\n");
		else
			fprintf(stderr, "pekskal: kontrollsocket %s\n", ctl);
		/* pkpush kör som appanvändaren. */
		uid_t wake_uid = s.app.user.drop ? s.app.user.uid : getuid();
		if (*wake_sock && !pk_ctl_listen_wake(&s.ctl, wake_sock, wake_uid))
			fprintf(stderr, "pekskal: väckningssocket %s (uid %d)\n", wake_sock, (int)wake_uid);
	}
	ret = pk_loop_run(&s.loop) ? 1 : s.exit_status;

out:
	pk_ctl_finish(&s.ctl);
	pk_appwatch_finish(&s.aw);
	pk_audio_finish(&s.audio);
	pk_volume_finish(&s.vol);
	if (s.keys_fd >= 0)
		close(s.keys_fd);
	if (s.jack_fd >= 0)
		close(s.jack_fd);
	if (s.power_fd >= 0)
		close(s.power_fd); /* släpper greppet: logind får knappen igen */
	if (s.meta_fd >= 0)
		close(s.meta_fd);
	if (s.vfd >= 0)
		close(s.vfd);
	if (s.wifi_fd >= 0)
		close(s.wifi_fd);
	pk_sleep_finish(&s.sleep); /* governorn tillbaka, pekskärmen på */
	pk_battery_finish(&s.bat); /* laddarens värden tillbaka */
	pk_orient_finish(&s.orient); /* accelerometerns frekvens tillbaka */
	pk_app_finish(&s.app);
	pk_cg_finish(&s.cg); /* apparna tinas: de får sin HUP när servern går */
	pk_wl_destroy(s.wl);
	pk_touch_close(&s.touch);
	pk_display_close(s.disp);
	if (s.toast.comp)
		pk_toast_finish(&s.toast);
	pk_ui_finish(&s.ui);
	pk_comp_finish(&s.comp);
	if (s.sfd >= 0)
		close(s.sfd);
	if (s.tfd >= 0)
		close(s.tfd);
	if (logfd >= 0 && logf)
		fclose(logf);
	if (errf) {
		stderr = real_err;
		fclose(errf);
	}
	pk_logbuf_flush(&s.fileb, pk_now_us());
	pk_logbuf_flush(&s.errb, pk_now_us());
	if (logfd >= 0)
		close(logfd);
	return ret;
}
