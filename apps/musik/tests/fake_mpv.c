/*
 * Falsk libmpv.so.2 för test_spelare: det player.c använder, utan ljud och utan filer. Finns filen
 * i $FAKE_MPV_BUSY är ljudkortet upptaget: varje spår faller i ao-init (MPV_ERROR_AO_INIT_FAILED),
 * och mpv går vidare till nästa som den riktiga gör, tills listan är slut (playlist-pos -1, idle).
 * Annars "spelar" spåret: 40 s, tiden räknas med klockan.
 *
 * Ljudutgången öppnas när ett spår laddats och stängs först när listan är slut eller mpv stoppas
 * (som alsa i mpv: paus håller den öppen). Är $FAKE_MPV_AO satt skrivs "öppningar öppen" dit vid
 * varje ändring, så att testet ser om pkspelare håller ljudkortet.
 *
 * Är $FAKE_MPV_TITLE satt är det media-title när ett spår laddats (som en ICY-titel för radio);
 * när mpv stoppas eller listan tar slut blir media-title borta. Strängarna är fake_mpv:s egna och
 * frigörs vid nästa mpv_wait_event och vid stop, så att den som sparar pekaren läser frigjort minne.
 *
 * Händelserna tas fram en i taget när player.c frågar (mpv_wait_event), så att ett kommando
 * mellan två (stop) hinner verka, som i riktiga mpv där kärnan arbetar under tiden.
 */
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <mpv/client.h>

#define QUEUE 64
#define OBS 16

struct slot {
	mpv_event ev;
	mpv_event_property prop;
	mpv_event_end_file end;
	union {
		int64_t i;
		int flag;
		double d;
		char *s; /* malloc, ägs av slot */
	} val;
};

struct mpv_handle {
	int pipe[2];
	struct slot q[QUEUE], cur;
	int head, len;
	struct {
		uint64_t id;
		char name[64];
	} obs[OBS];
	int nobs;
	int n;       /* spår i listan */
	int pos;     /* -1 = inget */
	int loading; /* spåret som ska laddas härnäst, -1 = inget */
	bool paused, playing;
	bool ao;    /* ljudutgången är öppen */
	int ao_opens;
	double played, since; /* spelad tid före since, och när det började (0 = står still) */
};

static double mono(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void kick(mpv_handle *h)
{
	char c = 1;
	if (write(h->pipe[1], &c, 1) < 0) {
		/* full pipa: player.c vaknar ändå */
	}
}

static struct slot *push(mpv_handle *h, mpv_event_id id)
{
	if (h->len == QUEUE)
		return NULL;
	struct slot *s = &h->q[(h->head + h->len++) % QUEUE];
	memset(s, 0, sizeof(*s));
	s->ev.event_id = id;
	kick(h);
	return s;
}

static void prop(mpv_handle *h, const char *name, mpv_format f, const void *v)
{
	for (int i = 0; i < h->nobs; i++) {
		if (strcmp(h->obs[i].name, name))
			continue;
		struct slot *s = push(h, MPV_EVENT_PROPERTY_CHANGE);
		if (!s)
			return;
		s->ev.reply_userdata = h->obs[i].id;
		s->prop.name = h->obs[i].name;
		s->prop.format = v ? f : MPV_FORMAT_NONE;
		if (f == MPV_FORMAT_INT64 && v)
			s->val.i = *(const int64_t *)v;
		else if (f == MPV_FORMAT_FLAG && v)
			s->val.flag = *(const int *)v;
		else if (f == MPV_FORMAT_DOUBLE && v)
			s->val.d = *(const double *)v;
		else if (f == MPV_FORMAT_STRING && v && !(s->val.s = strdup(v)))
			s->prop.format = MPV_FORMAT_NONE;
	}
}

static void drop_str(struct slot *s)
{
	if (s->prop.format == MPV_FORMAT_STRING) {
		/* Skriv över först: ASan ser frigjort minne, utan ASan blir det skräp. */
		memset(s->val.s, 0xbf, strlen(s->val.s));
		free(s->val.s);
	}
	s->prop.format = MPV_FORMAT_NONE;
	s->val.s = NULL;
}

static void set_pos(mpv_handle *h, int pos)
{
	h->pos = pos;
	int64_t p = pos;
	int idle = pos < 0;
	prop(h, "playlist-pos", MPV_FORMAT_INT64, &p);
	prop(h, "idle-active", MPV_FORMAT_FLAG, &idle);
}

static void set_ao(mpv_handle *h, bool open)
{
	if (open == h->ao)
		return;
	h->ao = open;
	h->ao_opens += open;
	const char *path = getenv("FAKE_MPV_AO");
	FILE *f = path && *path ? fopen(path, "w") : NULL;
	if (f) {
		fprintf(f, "%d %d\n", h->ao_opens, h->ao);
		fclose(f);
	}
}

static void halt(mpv_handle *h)
{
	if (h->since)
		h->played += mono() - h->since;
	h->since = 0;
}

static void go(mpv_handle *h)
{
	if (h->playing && !h->paused && !h->since)
		h->since = mono();
}

static void load(mpv_handle *h, int i)
{
	halt(h);
	h->playing = false;
	h->played = 0;
	if (i < 0 || i >= h->n) {
		h->loading = -1;
		set_pos(h, -1);
		set_ao(h, false);
		drop_str(&h->cur); /* senaste händelsens sträng */
		prop(h, "media-title", MPV_FORMAT_STRING, NULL);
		return;
	}
	h->loading = i;
	kick(h);
}

static bool busy(void)
{
	const char *b = getenv("FAKE_MPV_BUSY");
	return b && *b && access(b, F_OK) == 0;
}

/* Nästa steg i laddningen av h->loading. */
static void step(mpv_handle *h)
{
	int i = h->loading;
	h->loading = -1;
	set_pos(h, i);
	push(h, MPV_EVENT_START_FILE);
	if (busy()) {
		struct slot *s = push(h, MPV_EVENT_END_FILE);
		if (s) {
			s->end.reason = MPV_END_FILE_REASON_ERROR;
			s->end.error = MPV_ERROR_AO_INIT_FAILED;
		}
		load(h, i + 1); /* som mpv: nästa spår */
		return;
	}
	push(h, MPV_EVENT_FILE_LOADED);
	set_ao(h, true);
	double dur = 40;
	int paused = h->paused;
	prop(h, "duration", MPV_FORMAT_DOUBLE, &dur);
	prop(h, "pause", MPV_FORMAT_FLAG, &paused);
	const char *title = getenv("FAKE_MPV_TITLE");
	if (title && *title)
		prop(h, "media-title", MPV_FORMAT_STRING, title);
	h->playing = true;
	go(h);
}

mpv_handle *mpv_create(void)
{
	mpv_handle *h = calloc(1, sizeof(*h));
	if (!h || pipe2(h->pipe, O_CLOEXEC | O_NONBLOCK)) {
		free(h);
		return NULL;
	}
	h->pos = h->loading = -1;
	return h;
}

int mpv_set_option_string(mpv_handle *h, const char *name, const char *data)
{
	(void)h, (void)name, (void)data;
	return 0;
}

int mpv_initialize(mpv_handle *h)
{
	(void)h;
	return 0;
}

void mpv_terminate_destroy(mpv_handle *h)
{
	drop_str(&h->cur);
	for (; h->len; h->len--, h->head = (h->head + 1) % QUEUE)
		drop_str(&h->q[h->head]);
	close(h->pipe[0]);
	close(h->pipe[1]);
	free(h);
}

int mpv_observe_property(mpv_handle *h, uint64_t id, const char *name, mpv_format f)
{
	(void)f;
	if (h->nobs == OBS)
		return MPV_ERROR_NOMEM;
	h->obs[h->nobs].id = id;
	strncpy(h->obs[h->nobs].name, name, sizeof(h->obs[0].name) - 1);
	h->nobs++;
	return 0;
}

int mpv_get_wakeup_pipe(mpv_handle *h)
{
	return h->pipe[0];
}

static void set_pause(mpv_handle *h, bool p)
{
	h->paused = p;
	if (p)
		halt(h);
	else
		go(h);
	int f = p;
	prop(h, "pause", MPV_FORMAT_FLAG, &f);
}

int mpv_command(mpv_handle *h, const char **args)
{
	const char *c = args[0];
	if (!strcmp(c, "stop")) {
		h->n = 0;
		load(h, -1);
	} else if (!strcmp(c, "loadfile")) {
		h->n++;
	} else if (!strcmp(c, "playlist-next") || !strcmp(c, "playlist-prev")) {
		int to = h->pos + (c[9] == 'n' ? 1 : -1);
		if (to >= 0 && to < h->n)
			load(h, to);
	} else if (!strcmp(c, "cycle")) {
		set_pause(h, !h->paused);
	} else if (!strcmp(c, "seek")) {
		halt(h);
		h->played = atof(args[1]);
		go(h);
	} else {
		return MPV_ERROR_INVALID_PARAMETER;
	}
	return 0;
}

int mpv_set_property(mpv_handle *h, const char *name, mpv_format f, void *v)
{
	if (!strcmp(name, "playlist-pos") && f == MPV_FORMAT_INT64) {
		int64_t i = *(int64_t *)v;
		if (i < 0 || i >= h->n)
			return MPV_ERROR_PROPERTY_ERROR;
		load(h, (int)i);
	}
	return 0;
}

int mpv_set_property_string(mpv_handle *h, const char *name, const char *v)
{
	if (!strcmp(name, "pause"))
		set_pause(h, !strcmp(v, "yes"));
	return 0;
}

mpv_event *mpv_wait_event(mpv_handle *h, double timeout)
{
	(void)timeout;
	drop_str(&h->cur);
	if (!h->len && h->loading >= 0)
		step(h);
	if (!h->len) {
		h->cur = (struct slot){ .ev.event_id = MPV_EVENT_NONE };
		return &h->cur.ev;
	}
	h->cur = h->q[h->head];
	h->head = (h->head + 1) % QUEUE;
	h->len--;
	if (h->cur.ev.event_id == MPV_EVENT_PROPERTY_CHANGE) {
		h->cur.prop.data = &h->cur.val;
		h->cur.ev.data = &h->cur.prop;
	} else if (h->cur.ev.event_id == MPV_EVENT_END_FILE) {
		h->cur.ev.data = &h->cur.end;
	}
	return &h->cur.ev;
}

int mpv_get_property(mpv_handle *h, const char *name, mpv_format f, void *v)
{
	if (strcmp(name, "playback-time") || f != MPV_FORMAT_DOUBLE || !h->playing)
		return MPV_ERROR_PROPERTY_UNAVAILABLE;
	*(double *)v = h->played + (h->since ? mono() - h->since : 0);
	return 0;
}

const char *mpv_error_string(int error)
{
	return error == MPV_ERROR_AO_INIT_FAILED ? "audio output initialization failed" : "error";
}
