#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jf.h"
#include "localdir.h"

#define NOT_CONFIGURED "Jellyfin är inte konfigurerad\nse ~/.config/pekskal/musik.conf"

/* Det som hämtas nu behövs inte längre: avbryt det, och svar som ändå kommer är inaktuella. */
static void abandon(struct mu_app *a)
{
	if (a->loading)
		a->ops.cancel(a->ops.data);
	a->loading = false;
	a->gen++;
}

/* Spelarens rad: det som spelas, utom medan ett fel står kvar. */
static void set_now(struct mu_app *a, const char *title, const char *sub)
{
	snprintf(a->now_title, sizeof(a->now_title), "%s", title ? title : "");
	snprintf(a->now_sub, sizeof(a->now_sub), "%s", sub ? sub : "");
	if (!a->error_shown)
		mu_ui_set_now(a->ui, a->now_title, a->now_sub);
}

static void show_sources(struct mu_app *a)
{
	a->view = MU_V_SOURCES;
	abandon(a);
	mu_ui_set_list(a->ui, "Musik", false, &a->sources, "", 0);
}

static void show_albums(struct mu_app *a, const char *status, int scroll)
{
	mu_ui_set_list(a->ui, a->src == MU_SRC_JELLYFIN ? "Jellyfin" : "Lokalt", true, &a->albums,
		       status, scroll);
}

static void show_tracks(struct mu_app *a, const char *status)
{
	if (a->src == MU_SRC_RADIO)
		mu_ui_set_list(a->ui, "Radio", true, &a->conf->radio, "Inga kanaler i musik.conf", 0);
	else
		mu_ui_set_list(a->ui, a->album_title, true, &a->tracks, status, 0);
}

int mu_app_init(struct mu_app *a, const struct mu_conf *conf, struct mu_ui *ui, struct mu_ops ops)
{
	*a = (struct mu_app){ .conf = conf, .ui = ui, .ops = ops };
	char radio[64];
	snprintf(radio, sizeof(radio), "%d kanaler", conf->radio.n);
	if (mu_list_add(&a->sources, "Jellyfin",
			mu_conf_jellyfin_ok(conf) ? conf->jellyfin_url : "ej konfigurerad", "") ||
	    mu_list_add(&a->sources, "Lokalt", conf->music_dir, "") ||
	    mu_list_add(&a->sources, "Radio", radio, ""))
		return -1;
	return 0;
}

void mu_app_finish(struct mu_app *a)
{
	mu_list_clear(&a->sources);
	mu_list_clear(&a->albums);
	mu_list_clear(&a->tracks);
}

void mu_app_show(struct mu_app *a)
{
	int s = a->ui->scroll;
	switch (a->view) {
	case MU_V_SOURCES: mu_ui_set_list(a->ui, "Musik", false, &a->sources, "", s); break;
	case MU_V_ALBUMS: show_albums(a, a->ui->status, s); break;
	case MU_V_TRACKS: show_tracks(a, a->ui->status); break;
	}
}

static void fetch(struct mu_app *a, char *url)
{
	char *hdr = mu_jf_auth_header(a->conf);
	abandon(a);
	a->loading = url && hdr;
	if (a->loading)
		a->ops.fetch(a->ops.data, a->gen, url, hdr);
	free(url);
	free(hdr);
}

static void open_source(struct mu_app *a, int i)
{
	mu_list_clear(&a->albums);
	abandon(a);
	if (i == 0) {
		a->src = MU_SRC_JELLYFIN;
		a->view = MU_V_ALBUMS;
		if (!mu_conf_jellyfin_ok(a->conf)) {
			show_albums(a, NOT_CONFIGURED, 0);
			return;
		}
		fetch(a, mu_jf_albums_url(a->conf));
		show_albums(a, a->loading ? "Laddar …" : "Slut på minne", 0);
	} else if (i == 1) {
		a->src = MU_SRC_LOCAL;
		a->view = MU_V_ALBUMS;
		char st[sizeof(a->ui->status)];
		if (mu_local_albums(a->conf->music_dir, &a->albums))
			snprintf(st, sizeof(st), "Hittar inte mappen\n%s", a->conf->music_dir);
		else
			snprintf(st, sizeof(st), "Inga album i\n%s", a->conf->music_dir);
		show_albums(a, st, 0);
	} else {
		a->src = MU_SRC_RADIO;
		a->view = MU_V_TRACKS;
		show_tracks(a, "");
	}
}

static void open_album(struct mu_app *a, int i)
{
	const struct mu_item *al = &a->albums.v[i];
	a->album_scroll = a->ui->scroll;
	snprintf(a->album_title, sizeof(a->album_title), "%s", al->title);
	mu_list_clear(&a->tracks);
	a->view = MU_V_TRACKS;
	if (a->src == MU_SRC_JELLYFIN) {
		fetch(a, mu_jf_tracks_url(a->conf, al->id));
		show_tracks(a, a->loading ? "Laddar …" : "Slut på minne");
	} else {
		abandon(a);
		show_tracks(a, mu_local_tracks(al->id, &a->tracks) ? "Kan inte läsa mappen" : "Inga ljudfiler här");
	}
}

static void back(struct mu_app *a)
{
	if (a->view == MU_V_TRACKS && a->src != MU_SRC_RADIO) {
		abandon(a);
		a->view = MU_V_ALBUMS;
		show_albums(a, "", a->album_scroll);
	} else {
		show_sources(a);
	}
}

static const char *const src_names[] = { [MU_SRC_JELLYFIN] = "jellyfin", [MU_SRC_LOCAL] = "local", [MU_SRC_RADIO] = "radio" };

static void play(struct mu_app *a, int start)
{
	const struct mu_list *l = a->src == MU_SRC_RADIO ? &a->conf->radio : &a->tracks;
	struct mu_playlist pl = { 0 };
	int ok = 1;
	for (int i = 0; i < l->n && ok; i++) {
		char *url = a->src == MU_SRC_JELLYFIN ? mu_jf_stream_url(a->conf, l->v[i].id) : strdup(l->v[i].id);
		ok = url && !mu_playlist_add(&pl, l->v[i].title, l->v[i].sub, url, src_names[a->src]);
		free(url);
	}
	if (ok) {
		a->error_shown = a->error_held = false;
		if (a->ops.play(a->ops.data, &pl, start)) {
			/* Ingen uppspelning: spelaren förblir inaktiv. */
			mu_ui_set_state(a->ui, false, false, 0);
			set_now(a, MU_CANT_PLAY, "spelaren svarar inte");
		} else {
			/* Det pkspelare rapporterar kommer strax; tills dess raden ur listan. */
			set_now(a, l->v[start].title, l->v[start].sub);
			mu_ui_set_state(a->ui, true, false, 0);
			mu_ui_set_pos(a->ui, 0);
		}
	}
	mu_playlist_clear(&pl);
}

void mu_app_tap(struct mu_app *a, int x, int y)
{
	int row = -1;
	double frac = 0;
	switch (mu_ui_hit(a->ui, x, y, &row, &frac)) {
	case MU_HIT_NONE: break;
	case MU_HIT_BACK: back(a); break;
	case MU_HIT_ROW:
		if (a->view == MU_V_SOURCES)
			open_source(a, row);
		else if (a->view == MU_V_ALBUMS)
			open_album(a, row);
		else
			play(a, row);
		break;
	case MU_HIT_PLAY:
		if (a->ui->active)
			a->ops.toggle(a->ops.data);
		break;
	case MU_HIT_PREV: if (a->ui->active) a->ops.prev(a->ops.data); break;
	case MU_HIT_NEXT: if (a->ui->active) a->ops.next(a->ops.data); break;
	case MU_HIT_SEEK: a->ops.seek(a->ops.data, frac); break;
	}
}

void mu_app_fetched(struct mu_app *a, unsigned gen, const char *body, size_t len, const char *err)
{
	if (gen != a->gen || !a->loading)
		return;
	a->loading = false;
	char st[sizeof(a->ui->status)];
	bool albums = a->view == MU_V_ALBUMS;
	struct mu_list *l = albums ? &a->albums : &a->tracks;
	if (err) {
		snprintf(st, sizeof(st), "Kunde inte hämta\n%s", err);
	} else if ((albums ? mu_jf_parse_albums : mu_jf_parse_tracks)(body, len, l)) {
		mu_list_clear(l);
		snprintf(st, sizeof(st), "Kunde inte läsa svaret");
	} else {
		snprintf(st, sizeof(st), albums ? "Inga album" : "Inga spår");
	}
	if (albums)
		show_albums(a, st, 0);
	else
		show_tracks(a, st);
}

static void show_error(struct mu_app *a, const struct mu_state *s)
{
	const char *what = s->error_title ? s->error_title : "";
	/* Bara namnet ur listan på stderr, aldrig adressen: Jellyfins innehåller nyckeln. */
	fprintf(stderr, "pkmusik: kunde inte spela \"%s\": %s\n", what, s->error);
	char title[256];
	snprintf(title, sizeof(title), MU_ERROR_PREFIX "%s", s->error);
	a->error_shown = true;
	mu_ui_set_now(a->ui, title, what);
}

void mu_app_player(struct mu_app *a, const struct mu_state *s)
{
	if (s->error) {
		show_error(a, s);
		a->error_held = s->paused && s->index >= 0;
	} else if (a->error_held) {
		a->error_held = false;
		mu_app_clear_error(a);
	}
	if (s->index < 0 || !s->title) {
		set_now(a, "", "");
		mu_ui_set_state(a->ui, false, false, 0);
		return;
	}
	bool radio = s->src && !strcmp(s->src, "radio");
	const char *sub = s->sub;
	if (!sub || !sub[0])
		sub = radio ? s->media_title : s->artist;
	if (sub && !strcmp(sub, s->title))
		sub = NULL;
	set_now(a, s->title, sub);
	/* Radio är direktsändning: mpv:s längd är bara det buffrade och växer. */
	mu_ui_set_state(a->ui, true, s->paused, radio ? 0 : s->dur);
}

void mu_app_lost(struct mu_app *a)
{
	a->error_shown = a->error_held = false;
	set_now(a, MU_NO_PLAYER, "");
	mu_ui_set_state(a->ui, false, false, 0);
}

bool mu_app_error_shown(const struct mu_app *a)
{
	return a->error_shown;
}

void mu_app_clear_error(struct mu_app *a)
{
	if (!a->error_shown || a->error_held)
		return;
	a->error_shown = false;
	mu_ui_set_now(a->ui, a->now_title, a->now_sub);
}

void mu_app_time(struct mu_app *a, double pos)
{
	mu_ui_set_pos(a->ui, pos);
}
