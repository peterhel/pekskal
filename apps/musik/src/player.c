#include "player.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <mpv/client.h>

/*
 * libmpv laddas med dlopen vid första uppspelningen: länkas den in drar den med sig ffmpeg och
 * ett hundratal bibliotek till, ~40 MB RSS redan innan något spelas.
 */
#define MPV_FUNCS(X)                                                                         \
	X(mpv_handle *, create, (void))                                                     \
	X(int, set_option_string, (mpv_handle *, const char *, const char *))               \
	X(int, initialize, (mpv_handle *))                                                  \
	X(void, terminate_destroy, (mpv_handle *))                                          \
	X(int, observe_property, (mpv_handle *, uint64_t, const char *, mpv_format))        \
	X(int, get_wakeup_pipe, (mpv_handle *))                                             \
	X(int, command, (mpv_handle *, const char **))                                      \
	X(int, set_property, (mpv_handle *, const char *, mpv_format, void *))              \
	X(int, set_property_string, (mpv_handle *, const char *, const char *))             \
	X(mpv_event *, wait_event, (mpv_handle *, double))                                  \
	X(int, get_property, (mpv_handle *, const char *, mpv_format, void *))              \
	X(const char *, error_string, (int))

static struct {
#define X(ret, name, args) ret(*name) args;
	MPV_FUNCS(X)
#undef X
} M;

static int load(void)
{
	if (M.create)
		return 0;
	void *h = dlopen("libmpv.so.2", RTLD_NOW | RTLD_LOCAL);
	if (!h) {
		fprintf(stderr, "pkspelare: %s\n", dlerror());
		return -1;
	}
#define X(ret, name, args)                                                  \
	if (!(*(void **)&M.name = dlsym(h, "mpv_" #name))) {                \
		fprintf(stderr, "pkspelare: libmpv saknar mpv_%s\n", #name); \
		M.create = NULL;                                            \
		return -1;                                                  \
	}
	MPV_FUNCS(X)
#undef X
	return 0;
}

enum { P_POS = 1, P_PAUSE, P_IDLE, P_DUR, P_TITLE, P_ARTIST };

struct mu_player {
	char *ao;
	mpv_handle *mpv;
	int fd;
	struct mu_now now;
	char *title, *artist;
	int volume;
	double at; /* hoppa hit när nästa fil laddats (s, 0 = nej) */
	bool halted; /* ljudutgången föll: inga fler fel förrän nästa mu_player_play */
};

struct mu_player *mu_player_new(const char *ao)
{
	struct mu_player *p = calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	p->ao = strdup(ao);
	p->fd = -1;
	p->volume = 100;
	p->now = (struct mu_now){ .pos = -1, .idle = true };
	if (!p->ao) {
		free(p);
		return NULL;
	}
	return p;
}

void mu_player_free(struct mu_player *p)
{
	if (!p)
		return;
	if (p->mpv)
		M.terminate_destroy(p->mpv);
	free(p->title);
	free(p->artist);
	free(p->ao);
	free(p);
}

bool mu_player_loaded(const struct mu_player *p)
{
	return p->mpv != NULL;
}

int mu_player_fd(const struct mu_player *p)
{
	return p->fd;
}

static int start(struct mu_player *p)
{
	if (p->mpv)
		return 0;
	if (load())
		return -1;
	mpv_handle *m = M.create();
	if (!m)
		return -1;
	static const char *const opts[][2] = {
		{ "config", "no" },
		{ "terminal", "no" },
		{ "vid", "no" },
		{ "video", "no" },
		{ "audio-display", "no" }, /* inga omslagsbilder */
		{ "osd-level", "0" },
		{ "osc", "no" },
		{ "load-scripts", "no" },
		{ "ytdl", "no" },
		{ "input-default-bindings", "no" },
		{ "idle", "yes" },
		/* Strömmar buffras annars upp till 150 MiB i minnet. */
		{ "demuxer-max-bytes", "4MiB" },
		{ "demuxer-max-back-bytes", "1MiB" },
	};
	for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); i++)
		M.set_option_string(m, opts[i][0], opts[i][1]);
	M.set_option_string(m, "ao", p->ao);
	char vol[16];
	snprintf(vol, sizeof(vol), "%d", p->volume);
	M.set_option_string(m, "volume", vol);
	if (!strcmp(p->ao, "alsa"))
		M.set_option_string(m, "audio-device", "alsa/default");
	if (M.initialize(m) < 0) {
		fprintf(stderr, "pkspelare: mpv startar inte\n");
		M.terminate_destroy(m);
		return -1;
	}
	M.observe_property(m, P_POS, "playlist-pos", MPV_FORMAT_INT64);
	M.observe_property(m, P_PAUSE, "pause", MPV_FORMAT_FLAG);
	M.observe_property(m, P_IDLE, "idle-active", MPV_FORMAT_FLAG);
	M.observe_property(m, P_DUR, "duration", MPV_FORMAT_DOUBLE);
	M.observe_property(m, P_TITLE, "media-title", MPV_FORMAT_STRING);
	M.observe_property(m, P_ARTIST, "metadata/by-key/Artist", MPV_FORMAT_STRING);
	p->mpv = m;
	p->fd = M.get_wakeup_pipe(m);
	return 0;
}

static int cmd(struct mu_player *p, const char *a, const char *b, const char *c)
{
	if (!p->mpv)
		return -1;
	const char *args[] = { a, b, c, NULL };
	return M.command(p->mpv, args) < 0 ? -1 : 0;
}

int mu_player_play(struct mu_player *p, char *const *urls, int n, int first, double at)
{
	if (start(p))
		return -1;
	cmd(p, "stop", NULL, NULL); /* tömmer också spellistan */
	int ok = 0;
	for (int i = 0; i < n; i++)
		ok += cmd(p, "loadfile", urls[i], "append") == 0;
	int64_t pos = first;
	if (!ok || M.set_property(p->mpv, "playlist-pos", MPV_FORMAT_INT64, &pos) < 0)
		return -1;
	M.set_property_string(p->mpv, "pause", "no");
	p->at = at;
	p->halted = false;
	return 0;
}

void mu_player_toggle(struct mu_player *p)
{
	cmd(p, "cycle", "pause", NULL);
}

void mu_player_pause(struct mu_player *p, bool pause)
{
	if (p->mpv)
		M.set_property_string(p->mpv, "pause", pause ? "yes" : "no");
}

void mu_player_prev(struct mu_player *p)
{
	cmd(p, "playlist-prev", NULL, NULL);
}

void mu_player_next(struct mu_player *p)
{
	cmd(p, "playlist-next", NULL, NULL);
}

void mu_player_seek(struct mu_player *p, double frac)
{
	char pct[32];
	snprintf(pct, sizeof(pct), "%.2f", frac * 100);
	cmd(p, "seek", pct, "absolute-percent");
}

void mu_player_seek_to(struct mu_player *p, double s)
{
	char sec[32];
	snprintf(sec, sizeof(sec), "%.3f", s);
	cmd(p, "seek", sec, "absolute");
}

void mu_player_stop(struct mu_player *p)
{
	p->at = 0;
	cmd(p, "stop", NULL, NULL);
}

void mu_player_volume(struct mu_player *p, int vol)
{
	p->volume = vol;
	if (p->mpv) {
		double v = vol;
		M.set_property(p->mpv, "volume", MPV_FORMAT_DOUBLE, &v);
	}
}

static void set_str(char **dst, const mpv_event_property *e)
{
	free(*dst);
	*dst = e->format == MPV_FORMAT_STRING ? strdup(*(char **)e->data) : NULL;
}

bool mu_player_events(struct mu_player *p, struct mu_now *now)
{
	if (!p->mpv)
		return false;
	char buf[64];
	while (read(p->fd, buf, sizeof(buf)) > 0)
		;
	bool changed = false;
	for (;;) {
		mpv_event *ev = M.wait_event(p->mpv, 0);
		if (ev->event_id == MPV_EVENT_NONE)
			break;
		if (ev->event_id == MPV_EVENT_FILE_LOADED && p->at > 0) {
			mu_player_seek_to(p, p->at);
			p->at = 0;
			continue;
		}
		if (ev->event_id == MPV_EVENT_END_FILE) {
			mpv_event_end_file *ef = ev->data;
			if (ef->reason == MPV_END_FILE_REASON_ERROR && !p->halted) {
				/* playlist-pos har inte flyttats än: det är spåret som föll. */
				p->now.error = M.error_string(ef->error);
				p->now.error_pos = p->now.pos;
				changed = true;
				if (ef->error == MPV_ERROR_AO_INIT_FAILED) {
					/* Ljudkortet är upptaget: alla spår faller likadant. Gå inte vidare. */
					p->halted = true;
					p->now.ao_failed = true;
					p->at = 0;
					cmd(p, "stop", NULL, NULL);
				}
			}
			continue;
		}
		if (ev->event_id != MPV_EVENT_PROPERTY_CHANGE)
			continue;
		mpv_event_property *e = ev->data;
		bool has = e->format != MPV_FORMAT_NONE;
		switch (ev->reply_userdata) {
		case P_POS: p->now.pos = has ? (int)*(int64_t *)e->data : -1; break;
		case P_PAUSE: p->now.paused = has && *(int *)e->data; break;
		case P_IDLE: p->now.idle = !has || *(int *)e->data; break;
		case P_DUR: p->now.dur = has ? *(double *)e->data : 0; break;
		case P_TITLE: set_str(&p->title, e); break;
		case P_ARTIST: set_str(&p->artist, e); break;
		}
		changed = true;
	}
	p->now.media_title = p->title;
	p->now.artist = p->artist;
	*now = p->now;
	p->now.error = NULL; /* rapporteras en gång */
	p->now.ao_failed = false;
	return changed;
}

double mu_player_time(struct mu_player *p)
{
	double t = 0;
	if (p->mpv && M.get_property(p->mpv, "playback-time", MPV_FORMAT_DOUBLE, &t) < 0)
		t = 0;
	return t;
}
