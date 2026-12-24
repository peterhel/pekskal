#include "wl_app.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <wayland-server-core.h>

#include "text-input-unstable-v3-server-protocol.h"
#include "wl_keymap.h"

#define UNKNOWN_COLOR 0xa0a0a0

/* Applistans flaggor som servern håller per klient: '|mus' och '|skala=N'. */
static void set_client_flags(struct pk_app *a, struct wl_client *c, const struct pk_app_entry *e)
{
	pk_wl_set_mouse(a->wl, c, e->mouse, e->mouse_arg);
	pk_wl_set_scale(a->wl, c, e->scale);
}

static int index_of(struct pk_app *a, struct pk_app_entry *e)
{
	return (int)(e - a->e);
}

static struct pk_app_entry *by_client(struct pk_app *a, struct wl_client *c)
{
	for (int i = 0; c && i < PK_APP_MAX; i++)
		if (a->e[i].used && a->e[i].client == c)
			return &a->e[i];
	return NULL;
}

static struct pk_app_entry *by_pid(struct pk_app *a, pid_t pid)
{
	for (int i = 0; pid > 0 && i < PK_APP_MAX; i++)
		if (a->e[i].used && a->e[i].pid == pid && !a->e[i].reaped)
			return &a->e[i];
	return NULL;
}

/* Rutans markeringar: kör (process eller klient), stängs. */
static void update_tile(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	pk_home_set_tile_state(&a->ui->home, index_of(a, e), e->pid > 0 || e->client, e->closing);
}

static void clear_entry(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	struct wl_event_source *lt = e->launch_timer, *ct = e->close_timer, *gt = e->group_timer, *st = e->start_timer;
	if (lt)
		wl_event_source_timer_update(lt, 0);
	if (ct)
		wl_event_source_timer_update(ct, 0);
	if (gt)
		wl_event_source_timer_update(gt, 0);
	if (st)
		wl_event_source_timer_update(st, 0);
	*e = (struct pk_app_entry){ .a = a, .launch_timer = lt, .close_timer = ct, .group_timer = gt, .start_timer = st };
	pk_home_set_tile(&a->ui->home, index_of(a, e), NULL, 0);
}

/* En okänd app (från socketen, eller borttagen ur listan) som gått helt: rutan bort. */
static bool clear_if_gone(struct pk_app_entry *e)
{
	if (!e->unknown || e->client || e->pid)
		return false;
	clear_entry(e);
	return true;
}

static void stop_closing(struct pk_app_entry *e)
{
	e->closing = 0;
	if (e->close_timer)
		wl_event_source_timer_update(e->close_timer, 0);
	update_tile(e);
}

/* Senast-listans namn som rutor till hemmet; namn som inte har någon ruta hoppas över. */
static void push_recent(struct pk_app *a)
{
	int tiles[PK_RECENT_MAX], n = 0;
	for (int j = 0; j < a->recent.n; j++) {
		for (int i = 0; i < PK_APP_MAX; i++) {
			const struct pk_app_entry *e = &a->e[i];
			if (e->used && !e->unknown && !strcmp(e->name, a->recent.name[j])) {
				tiles[n++] = i;
				break;
			}
		}
	}
	pk_home_set_recent(&a->ui->home, tiles, n);
}

static int on_recent_timeout(void *data)
{
	struct pk_app *a = data;
	a->recent_armed = false;
	if (a->recent.dirty && a->recent_path)
		pk_recent_save(&a->recent, a->recent_path, stderr);
	return 0;
}

/* Visad: först i listan, och spara om en stund (högst var recent_ms). */
static void touch_recent(struct pk_app *a, const struct pk_app_entry *e)
{
	pk_recent_touch(&a->recent, e->name);
	push_recent(a);
	if (!a->recent.dirty || !a->recent_path || a->recent_armed)
		return;
	if (!a->recent_timer)
		a->recent_timer = pk_wl_add_timer(a->wl, on_recent_timeout, a);
	if (a->recent_timer) {
		wl_event_source_timer_update(a->recent_timer, a->recent_ms > 0 ? a->recent_ms : 1);
		a->recent_armed = true;
	}
}

void pk_app_set_recent_path(struct pk_app *a, const char *path)
{
	a->recent_path = path;
	if (path && !pk_recent_load(&a->recent, path, stderr))
		push_recent(a);
}

static void hide_loader(struct pk_app *a)
{
	if (a->loading < 0)
		return;
	a->loading = -1;
	if (a->fail_timer)
		wl_event_source_timer_update(a->fail_timer, 0);
	pk_load_hide(&a->load);
}

/* Den visade appen, eller den vars laddare visas; -1 = hemmet. */
static int shown_index(const struct pk_app *a)
{
	return a->cur >= 0 ? a->cur : a->loading;
}

/* Skärmens vridning för e (NULL = hemmet): plattans, utom för en app som kräver liggande
 * ('|landscape') eller stående ('|stående') när plattan inte är det; då det senaste sådana läget. */
static int rot_for(const struct pk_app *a, const struct pk_app_entry *e)
{
	int d = a->dev_rot;
	if (e && e->landscape && !(d & 1))
		return a->last_land;
	if (e && e->portrait && (d & 1))
		return a->last_port;
	return d;
}

/* Appytan för e: hela skärmen för en liggande app (raden finns via Windows-knappen) och för en
 * stående med tangentbordet dolt (Tgb), annars från överkanten ned till tangentbordet. */
static struct pk_rect app_area(const struct pk_app *a, const struct pk_app_entry *e)
{
	const struct pk_comp *c = a->ui->comp;
	return e->landscape || e->kbd_hidden ? (struct pk_rect){ 0, 0, c->w, c->h } : pk_ui_app_area(a->ui);
}

/* Laddaren för e: som appytan för en liggande app, annars under textraden till skärmens kant. */
static struct pk_rect load_area(const struct pk_app *a, const struct pk_app_entry *e)
{
	const struct pk_comp *c = a->ui->comp;
	int y = a->ui->home.line.y + a->ui->home.line.h;
	return e && e->landscape ? (struct pk_rect){ 0, 0, c->w, c->h } : (struct pk_rect){ 0, y, c->w, c->h - y };
}

/*
 * Skärmen i den vridning som det som visas ska ha (allt läggs ut igen om den ändras), och appytan i
 * den visade appens storlek: ny yta och configure bara om den ändrats. Hemmet rör inte appytan.
 */
static void apply_view(struct pk_app *a)
{
	if (a->hold_view)
		return;
	int i = shown_index(a);
	struct pk_app_entry *e = i >= 0 ? &a->e[i] : NULL;
	struct pk_comp *c = a->ui->comp;
	int q = rot_for(a, e);
	if (q != c->rot) {
		fprintf(stderr, "pekskal: skärmen vriden %d°\n", q * 90);
		if (pk_ui_rotate(a->ui, q))
			fprintf(stderr, "pekskal: hemmet och tangentbordet kunde inte läggas ut (slut på minne)\n");
		const struct pk_metrics *m = &a->ui->home.m;
		if (pk_bar_set_metrics(&a->bar, m) || pk_load_move(&a->load, m, load_area(a, e)))
			fprintf(stderr, "pekskal: raden eller laddaren kunde inte läggas ut (slut på minne)\n");
		if (a->rot_cb)
			a->rot_cb(a->rot_data, m);
	}
	if (!e)
		return;
	struct pk_rect r = app_area(a, e);
	struct pk_surface *app = &c->surf[PK_SURF_APP];
	if (app->fb.px && app->rect.x == r.x && app->rect.y == r.y && app->rect.w == r.w && app->rect.h == r.h)
		return;
	bool vis = app->visible;
	if (pk_surface_alloc(c, PK_SURF_APP, r.x, r.y, r.w, r.h)) {
		fprintf(stderr, "pekskal: appytan %dx%d: slut på minne\n", r.w, r.h);
		return;
	}
	pk_wl_configure(a->wl);
	pk_surface_set_visible(c, PK_SURF_APP, vis);
}

void pk_app_set_device_rot(struct pk_app *a, int q)
{
	q &= 3;
	a->dev_rot = q;
	if (q & 1)
		a->last_land = q;
	else
		a->last_port = q;
	apply_view(a);
}

static void show_loader(struct pk_app *a, struct pk_app_entry *e);

void pk_app_show(struct pk_app *a, int i)
{
	struct pk_app_entry *e = i >= 0 && i < PK_APP_MAX && a->e[i].used && a->e[i].client ? &a->e[i] : NULL;
	if (e && e->closing && (e->closing == 2 || (e->close_tap && e->close_tap == a->tap))) {
		/* SIGTERM är skickad, eller visningen kommer från samma tryck som × (inget nytt tryck
		 * sedan dess): stängningen går vidare, och det som visas står kvar. */
		fprintf(stderr, "pekskal: %s stängs, visas inte\n", e->name);
		return;
	}
	if (e && e->closing) {
		/* Visas den igen efter att man gått därifrån (ett nytt tryck på rutan, en 'spara
		 * ändringar?'-dialog) ska den inte dödas medan den syns. */
		fprintf(stderr, "pekskal: %s visas igen, stängs inte\n", e->name);
		stop_closing(e);
	}
	if (e && e->ping_us) {
		/* Första processen dog och klienten har inte svarat än: inte den gamla bilden som om
		 * appen levde, utan laddaren tills svaret kommer (on_group_timeout). */
		show_loader(a, e);
		return;
	}
	a->cur = e ? i : -1;
	a->pending = -1; /* det som visas nu gäller, inte en start som ännu inte mappat */
	hide_loader(a);
	if (a->remap_timer)
		wl_event_source_timer_update(a->remap_timer, 0);
	pk_bar_hide(&a->bar);
	apply_view(a);
	pk_wl_show(a->wl, e ? e->client : NULL);
	pk_surface_set_visible(a->ui->comp, PK_SURF_APP, e != NULL);
	/* Tangentbordet under en app, utom en liggande: där täcker appytan hela skärmen och
	 * tangentbordet kommer bara fram med Tgb i raden. En stående app har det om det inte dolts
	 * med Tgb. På hemmet skriver det bara i textraden, så där får dashboarden ytan. */
	pk_surface_set_visible(a->ui->comp, PK_SURF_KBD, e && !e->landscape && !e->kbd_hidden);
	pk_home_set_app_shown(&a->ui->home, e ? e->name : NULL);
	if (e && !e->unknown)
		touch_recent(a, e);
	if (e)
		pk_home_set_tile_unread(&a->ui->home, i, 0); /* visad = läst */
}

static void on_key(void *data, const char *utf8, uint32_t keysym)
{
	struct pk_app *a = data;
	if (a->cur >= 0 && pk_wl_mapped(a->wl)) {
		/* Tangentbordets keysyms är xkb:s, samma som i klientens karta. */
		if (!pk_wl_send_keysym(a->wl, keysym))
			a->key_sent = true;
		return;
	}
	pk_home_type(&a->ui->home, utf8, keysym);
}

static void set_launching(struct pk_app_entry *e, bool on)
{
	e->launching = on;
	if (e->launch_timer)
		wl_event_source_timer_update(e->launch_timer, on ? e->a->launch_ms : 0);
	update_tile(e);
}

/* Laddaren står kvar så länge appen lever; här bara en rad om att den dröjer. */
static int on_launch_timeout(void *data)
{
	struct pk_app_entry *e = data;
	if (e->launching)
		fprintf(stderr, "pekskal: %s har inte visat något på %.1f s\n", e->name, e->a->launch_ms / 1000.0);
	return 0;
}

static int on_fail_timeout(void *data)
{
	struct pk_app *a = data;
	if (a->loading >= 0 && a->load.failed)
		pk_app_show(a, -1);
	return 0;
}

/* Laddaren för e, i dess läge, i stället för det som visas. Hem och × i textraden (stående) och
 * Windows-knappens rad (liggande) gäller laddaren som en app. */
static void show_loader(struct pk_app *a, struct pk_app_entry *e)
{
	int i = index_of(a, e);
	if (a->loading == i)
		return;
	a->hold_view = true; /* hemmet bara för ett ögonblick: vrid en gång, för laddaren */
	if (a->cur >= 0)
		pk_app_show(a, -1);
	else
		hide_loader(a);
	a->hold_view = false;
	a->pending = i;
	a->loading = i;
	apply_view(a);
	const struct pk_home *h = &a->ui->home;
	if (pk_load_show(&a->load, e->name, e->color, h->tile[i].icon_big, h->big_w, h->big_h, load_area(a, e),
			 pk_now_us())) {
		fprintf(stderr, "pekskal: ingen laddare för %s (slut på minne)\n", e->name);
		a->loading = -1;
		apply_view(a);
	} else {
		pk_home_set_app_shown(&a->ui->home, e->name);
	}
	/* Visad från början (fast appytan är dold tills den mappar), så att första bilden kopieras. */
	if (e->client)
		pk_wl_show(a->wl, e->client);
}

/*
 * Första processen är död och klienten borta (eller kopplad bort för att den inte svarade): ingen
 * gammal bild, utan laddaren med 'namn svarar inte'. × i raden stänger gruppen, Hem går hem.
 */
static void show_dead(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	show_loader(a, e);
	if (a->loading != index_of(a, e))
		return;
	if (a->fail_timer)
		wl_event_source_timer_update(a->fail_timer, 0);
	char text[sizeof(a->load.fail)];
	snprintf(text, sizeof(text), "%s svarar inte", e->name);
	pk_load_fail_text(&a->load, text);
}

/* e startade inte: processen och klienten är borta. Visades dess laddare: felet, sedan Hem. */
static void launch_failed(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	set_launching(e, false);
	if (a->loading != index_of(a, e) || e->closing)
		return;
	pk_load_fail(&a->load, e->name);
	a->pending = -1;
	if (!a->fail_timer)
		a->fail_timer = pk_wl_add_timer(a->wl, on_fail_timeout, a);
	if (a->fail_timer)
		wl_event_source_timer_update(a->fail_timer, a->fail_ms > 0 ? a->fail_ms : 1);
	else
		pk_app_show(a, -1);
}

/* close fick inte appen att gå (eller den har inget fönster att få close på): SIGTERM till
 * processgruppen, sedan SIGKILL. En klient utan process (via socketen) kopplas bara bort. */
static int on_close_timeout(void *data)
{
	struct pk_app_entry *e = data;
	struct pk_app *a = e->a;
	if (!e->closing || (!e->client && !e->pid)) {
		stop_closing(e);
		return 0;
	}
	if (e->closing == 1 && e->pid) {
		fprintf(stderr, "pekskal: %s (pid %d) har inte stängt, SIGTERM\n", e->name, (int)e->pid);
		kill(-e->pid, SIGTERM);
		e->closing = 2;
		wl_event_source_timer_update(e->close_timer, a->term_ms);
	} else if (e->pid) {
		fprintf(stderr, "pekskal: %s (pid %d) lever efter SIGTERM, SIGKILL\n", e->name, (int)e->pid);
		kill(-e->pid, SIGKILL);
		stop_closing(e);
	} else {
		fprintf(stderr, "pekskal: %s har inte stängt, kopplas bort\n", e->name);
		stop_closing(e);
		wl_client_destroy(e->client); /* client_cb rensar posten */
	}
	return 0;
}

static void thaw(struct pk_app_entry *e)
{
	if (e->frozen && !pk_cg_freeze(e->a->cg, index_of(e->a, e), false))
		fprintf(stderr, "pekskal: tinar %s\n", e->name);
	e->frozen = false;
}

/* Frys e om den får frysas (startad i en cgroup, inte '|bakgrund', stängs inte). */
static void freeze(struct pk_app_entry *e)
{
	if (!e->pid || e->frozen || e->background || !e->in_cg || e->closing)
		return;
	e->frozen = !pk_cg_freeze(e->a->cg, index_of(e->a, e), true);
	if (e->frozen)
		fprintf(stderr, "pekskal: fryser %s\n", e->name);
}

int pk_app_freeze(struct pk_app *a, bool frozen)
{
	int n = 0;
	a->asleep = frozen;
	for (int i = 0; i < PK_APP_MAX; i++) {
		struct pk_app_entry *e = &a->e[i];
		if (!e->used)
			continue;
		if (!frozen) {
			thaw(e);
		} else if (e->unknown && e->client) {
			fprintf(stderr, "pekskal: %s (en klient som skalet inte startat) fryses inte\n", e->name);
		} else {
			freeze(e);
		}
		n += e->frozen;
	}
	return n;
}

void pk_app_thaw(struct pk_app *a, int i)
{
	if (i >= 0 && i < PK_APP_MAX && a->e[i].used)
		thaw(&a->e[i]);
}

const char *pk_app_awake(const struct pk_app *a)
{
	for (int i = 0; i < PK_APP_MAX; i++)
		if (a->e[i].used && a->e[i].awake && (a->e[i].pid || a->e[i].client))
			return a->e[i].name;
	return NULL;
}

void pk_app_close(struct pk_app *a, int i)
{
	if (i < 0 || i >= PK_APP_MAX || !a->e[i].used)
		return;
	struct pk_app_entry *e = &a->e[i];
	if (a->cur == i || a->loading == i)
		pk_app_show(a, -1);
	if (a->pending == i)
		a->pending = -1;
	if ((!e->client && !e->pid) || e->closing)
		return;
	thaw(e); /* close och SIGTERM ska kunna tas emot */
	if (!e->close_timer)
		e->close_timer = pk_wl_add_timer(a->wl, on_close_timeout, e);
	e->closing = 1;
	e->close_tap = a->in_touch ? a->tap : 0;
	update_tile(e);
	/* Startar den fortfarande, eller finns inget fönster som kan få close (klienten borta men
	 * processen lever, eller inget mappat): direkt till signalerna. */
	if (e->launching) {
		fprintf(stderr, "pekskal: avbryter starten av %s\n", e->name);
		on_close_timeout(e);
		return;
	}
	/* Ingen klient, eller en som inte svarar sedan första processen dog: SIGTERM till gruppen nu
	 * och SIGKILL efter close_ms. */
	bool dead = e->client && e->ping_us;
	if (dead || !e->client || !pk_wl_close(a->wl, e->client)) {
		fprintf(stderr, dead ? "pekskal: stänger %s, vars klient inte svarar\n" :
				       "pekskal: stänger %s, som inte har något fönster\n", e->name);
		on_close_timeout(e);
		if (e->closing == 2 && e->close_timer)
			wl_event_source_timer_update(e->close_timer, a->close_ms);
		return;
	}
	fprintf(stderr, "pekskal: stänger %s\n", e->name);
	if (e->close_timer)
		wl_event_source_timer_update(e->close_timer, a->close_ms);
}

/* 'release' till pkspelare, utan att vänta: socketen är icke-blockerande och svaret läses inte. */
void pk_app_release_audio(const char *path)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(sa.sun_path))
		return;
	strcpy(sa.sun_path, path);
	static const char msg[] = "release";
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) ||
	    send(fd, msg, strlen(msg), MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)strlen(msg))
		fprintf(stderr, "pekskal: kan inte be pkspelare släppa ljudet (%s): %s\n", path, strerror(errno));
	if (fd >= 0)
		close(fd);
}

/* Namnet på en ruta, högst size - 1 byte, kapat mellan två tecken. */
static void copy_name(char *dst, size_t size, const char *src)
{
	size_t n = strlen(src);
	if (n >= size) {
		n = size - 1;
		while (n > 0 && ((unsigned char)src[n] & 0xc0) == 0x80)
			n--;
	}
	memcpy(dst, src, n);
	dst[n] = 0;
}

/* En app i listan vars namn (utan hänsyn till skiftläge) eller kommandos program är app_id. */
static const struct pk_app_entry *by_app_id(const struct pk_app *a, const char *app_id)
{
	for (int i = 0; i < PK_APP_MAX; i++) {
		const struct pk_app_entry *e = &a->e[i];
		if (!e->used || e->unknown)
			continue;
		if (!strcasecmp(e->name, app_id))
			return e;
		/* Programmet: första ordet som inte är exec, env eller VAR=värde. */
		const char *cmd = e->cmd + strspn(e->cmd, " "), *end = cmd + strcspn(cmd, " ");
		while (*cmd && (memchr(cmd, '=', end - cmd) || (end - cmd == 4 && !strncmp(cmd, "exec", 4)) ||
				(end - cmd == 3 && !strncmp(cmd, "env", 3)))) {
			cmd = end + strspn(end, " ");
			end = cmd + strcspn(cmd, " ");
		}
		const char *prog = cmd;
		for (const char *p = cmd; p < end; p++)
			if (*p == '/')
				prog = p + 1;
		if (end > prog && (size_t)(end - prog) == strlen(app_id) && !strncmp(prog, app_id, end - prog))
			return e;
	}
	return NULL;
}

/* En klient som skalet inte startat heter som sin titel, annars som appen i listan som dess app_id
 * pekar ut, annars som sitt app_id; rutan och raden överst följer med. */
static void on_title(void *data, struct wl_client *c, const char *title, const char *app_id)
{
	struct pk_app *a = data;
	struct pk_app_entry *e = by_client(a, c);
	if (!e || !e->foreign)
		return;
	const struct pk_app_entry *d = title[0] || !app_id[0] ? NULL : by_app_id(a, app_id);
	const char *name = title[0] ? title : d ? d->name : app_id[0] ? app_id : PK_APP_UNKNOWN_NAME;
	char buf[PK_APP_NAME_MAX];
	copy_name(buf, sizeof(buf), name);
	if (!strcmp(buf, e->name))
		return;
	memcpy(e->name, buf, sizeof(buf));
	int i = index_of(a, e);
	pk_home_set_tile(&a->ui->home, i, e->name, e->color);
	update_tile(e);
	if (a->cur == i)
		pk_home_set_app_shown(&a->ui->home, e->name);
}

static bool running(const struct pk_app_entry *e);

/* Starta appen. show: visas när den mappar (som ett tryck på rutan); annars i bakgrunden. url:
 * länken i kommandot (pk_applist_cmd), NULL = ingen. */
static void launch(struct pk_app_entry *e, bool show, const char *url)
{
	struct pk_app *a = e->a;
	char run[PK_APP_RUN_MAX];
	if (pk_applist_cmd(run, sizeof(run), e->cmd, url)) {
		fprintf(stderr, "pekskal: %s: kommandot med länken är för långt, startas inte\n", e->name);
		return;
	}
	e->started_us = pk_now_us();
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) {
		perror("pekskal: socketpair");
		return;
	}
	a->adding = e; /* on_client: klienten är den här appens, inte en okänd */
	struct wl_client *c = pk_wl_add_client_fd(a->wl, sv[0]);
	a->adding = NULL;
	if (!c) {
		close(sv[1]);
		return;
	}
	e->client = c;
	e->kbd_hidden = e->no_kbd;
	e->text_input = false;
	set_client_flags(a, c, e);
	if (e->audio && a->audio_sock)
		pk_app_release_audio(a->audio_sock);
	char cg[PK_CG_PATH_MAX + 16];
	e->in_cg = a->cg && !pk_cg_app_dir(a->cg, index_of(a, e), cg, sizeof(cg));
	e->frozen = false;
	char token[PK_WL_TOKEN_LEN + 1];
	bool tok = !pk_wl_launch_token(a->wl, c, token);
	pid_t pid = pk_launch(run, &a->user, sv[1], e->in_cg ? cg : NULL, tok ? token : NULL);
	close(sv[1]); /* barnet har sin kopia; dör det får servern HUP och släpper klienten */
	if (pid < 0)
		return;
	e->pid = pid;
	e->reaped = false;
	fprintf(stderr, "pekskal: startade %s: '%s' (pid %d)\n", e->name, run, (int)pid);
	if (!e->launch_timer)
		e->launch_timer = pk_wl_add_timer(a->wl, on_launch_timeout, e);
	set_launching(e, true);
	/* Laddaren, och appen visas när den mappar. I bakgrunden (wake från pkpush): ingetdera. */
	if (show)
		show_loader(a, e);
}

static void on_app(void *data, int app)
{
	struct pk_app *a = data;
	if (app == PK_HOME_HOME) {
		pk_app_show(a, -1);
		return;
	}
	if (app == PK_HOME_CLOSE) {
		pk_app_close(a, a->cur >= 0 ? a->cur : a->loading);
		return;
	}
	if (app < 0 || app >= PK_APP_MAX || !a->e[app].used)
		return;
	struct pk_app_entry *e = &a->e[app];
	if (e->client && pk_wl_client_mapped(a->wl, e->client))
		pk_app_show(a, app);
	else if (e->closing)
		return; /* rutan är markerad: vänta */
	else if (e->launching || e->client)
		show_loader(a, e); /* startar redan, eller gör om sitt fönster: laddaren tills den mappar */
	else if (e->pid && e->reaped)
		show_dead(e); /* första processen död, ingen klient: felet, × stänger gruppen */
	else if (e->pid)
		pk_app_close(a, app); /* processen utan klient går inte att visa: stäng, sedan kan den startas igen */
	else if (e->cmd[0] && a->can_launch)
		launch(e, true, NULL);
}

int pk_app_start(struct pk_app *a, int i, bool show)
{
	if (i < 0 || i >= PK_APP_MAX || !a->e[i].used)
		return -1;
	struct pk_app_entry *e = &a->e[i];
	if (running(e))
		return 0;
	if (!e->cmd[0] || !a->can_launch)
		return -1;
	launch(e, show, NULL);
	return e->pid ? 0 : -1;
}

int pk_app_open(struct pk_app *a, int i, const char *url)
{
	if (i < 0 || i >= PK_APP_MAX || !a->e[i].used || !a->e[i].cmd[0] || !a->can_launch)
		return -1;
	struct pk_app_entry *e = &a->e[i];
	if (running(e)) {
		snprintf(e->open_url, sizeof(e->open_url), "%s", url);
		fprintf(stderr, "pekskal: %s kör: stängs och startas med länken\n", e->name);
		pk_app_close(a, i);
		return 1;
	}
	e->open_url[0] = 0;
	launch(e, true, url);
	return e->pid ? 0 : -1;
}

/* En länk väntar (pk_app_open) och appen har gått: starta den med länken. */
static void open_waiting(struct pk_app_entry *e)
{
	if (!e->used || !e->open_url[0] || e->client || e->pid)
		return;
	char url[PK_APP_URL_MAX];
	snprintf(url, sizeof(url), "%s", e->open_url);
	e->open_url[0] = 0;
	if (e->cmd[0] && e->a->can_launch)
		launch(e, true, url);
}

static void autostart(struct pk_app_entry *e);

static int on_start_timeout(void *data)
{
	autostart(data);
	return 0;
}

/* Om autostart_ms (från förra starten). */
static void autostart_later(struct pk_app_entry *e, int ms)
{
	if (!e->start_timer)
		e->start_timer = pk_wl_add_timer(e->a->wl, on_start_timeout, e);
	if (e->start_timer)
		wl_event_source_timer_update(e->start_timer, ms > 0 ? ms : 1);
}

/* '|autostart' och kör inte: starta dold nu, eller när autostart_ms gått sedan förra starten. */
static void autostart(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	if (!e->used || !e->autostart || e->unknown || !e->cmd[0] || !a->can_launch || running(e))
		return;
	uint64_t now = pk_now_us(), next = e->started_us + (uint64_t)a->autostart_ms * 1000;
	if (e->started_us && now < next) {
		autostart_later(e, (int)((next - now + 999) / 1000));
		return;
	}
	fprintf(stderr, "pekskal: startar %s (autostart)\n", e->name);
	launch(e, false, NULL);
	if (!running(e))
		autostart_later(e, a->autostart_ms);
	else if (a->asleep)
		freeze(e); /* som om den kört när skärmen släcktes */
}

static struct pk_app_entry *by_group(struct pk_app *a, struct wl_client *c);

static void on_map(void *data, struct wl_client *c, bool mapped)
{
	struct pk_app *a = data;
	struct pk_app_entry *e = by_client(a, c);
	if (!e && mapped && (e = by_group(a, c))) {
		/* En till klient från appens grupp (RetroArch öppnar spelet i en ny anslutning) har fått
		 * ett fönster: den är appen nu, den gamla får finnas kvar tills den går. */
		fprintf(stderr, "pekskal: en ny klient från %s:s processgrupp %d har ett fönster, den blir appens\n",
			e->name, (int)e->pid);
		e->client = c;
		e->ping_us = 0;
		e->kbd_hidden = e->no_kbd;
		e->text_input = false;
		set_client_flags(a, c, e);
	}
	if (!e)
		return;
	int i = index_of(a, e);
	if (mapped) {
		e->ping_us = 0; /* en klient som mappar lever */
		if (e->launching)
			set_launching(e, false);
		/* Startad och inte bortvald (Hem, en annan app), ny klient medan hemmet syns och ingen
		 * annan app har tagit platsen, eller en ny klient i den visade appen: visa den. */
		if (a->pending == i || (a->cur < 0 && pk_wl_shown(a->wl) == c) || (a->cur == i && pk_wl_shown(a->wl) != c))
			pk_app_show(a, i);
	} else if (a->cur == i && a->remap_timer) {
		/* Kanske gör den bara om fönstret (ny toplevel): vänta innan Hem. */
		wl_event_source_timer_update(a->remap_timer, a->remap_ms > 0 ? a->remap_ms : 1);
	} else if (a->cur == i) {
		pk_app_show(a, -1);
	}
	if (mapped && a->cur == i && a->remap_timer)
		wl_event_source_timer_update(a->remap_timer, 0);
	update_tile(e);
}

static int on_remap_timeout(void *data)
{
	struct pk_app *a = data;
	int i = a->cur;
	if (i >= 0 && !pk_wl_mapped(a->wl)) {
		fprintf(stderr, "pekskal: %s har inget fönster efter %d ms, Hem tills den mappar igen\n", a->e[i].name,
			a->remap_ms);
		pk_app_show(a, -1);
		a->pending = i; /* som en start: visas när fönstret kommer, om inget annat valts */
	}
	return 0;
}

/* En app vars processgrupp klienten c kommer från (den första processen startade en annan som
 * ansluter via socketen, eller öppnar en anslutning till), NULL = ingen. */
static struct pk_app_entry *by_group(struct pk_app *a, struct wl_client *c)
{
	pid_t pid;
	wl_client_get_credentials(c, &pid, NULL, NULL);
	pid_t pg = pid > 0 ? getpgid(pid) : -1;
	for (int i = 0; pg > 0 && i < PK_APP_MAX; i++)
		if (a->e[i].used && !a->e[i].unknown && a->e[i].pid == pg && !a->e[i].closing)
			return &a->e[i];
	return NULL;
}

/* En klient som skalet inte startat blir en egen app (visas om inget annat visas); en klient som går släpps. */
static void on_client(void *data, struct wl_client *c, bool connected)
{
	struct pk_app *a = data;
	if (connected && a->adding) {
		a->adding->client = c;
		return;
	}
	struct pk_app_entry *own = connected ? by_group(a, c) : NULL;
	if (own && own->client) {
		/* Appen har redan en klient: den nya blir appens när den mappar (on_map), ingen egen ruta. */
		fprintf(stderr, "pekskal: en till klient från %s:s processgrupp %d ansluter\n", own->name,
			(int)own->pid);
		set_client_flags(a, c, own);
		return;
	}
	if (own) {
		fprintf(stderr, "pekskal: en klient från %s:s processgrupp %d ansluter, den blir appens\n", own->name,
			(int)own->pid);
		own->client = c;
		set_client_flags(a, c, own);
		update_tile(own);
		return;
	}
	if (connected) {
		/* Bara poster med en ruta: utan ruta vore appen onåbar efter Hem. */
		struct pk_app_entry *e = NULL;
		for (int i = 0; i < a->ui->home.ntiles && !e; i++)
			if (!a->e[i].used)
				e = &a->e[i];
		if (!e) {
			fprintf(stderr, "pekskal: ingen ledig ruta för en app till; klienten kopplas bort\n");
			wl_client_post_implementation_error(c, "pekskal: ingen ledig ruta på hemmet");
			return;
		}
		e->used = e->unknown = e->foreign = true;
		e->kbd_hidden = e->text_input = false;
		snprintf(e->name, sizeof(e->name), "%s", PK_APP_UNKNOWN_NAME);
		e->color = UNKNOWN_COLOR;
		e->client = c;
		pk_home_set_tile(&a->ui->home, index_of(a, e), e->name, e->color);
		update_tile(e);
		if (a->cur < 0 && !pk_wl_shown(a->wl))
			pk_wl_show(a->wl, c);
		return;
	}
	struct pk_app_entry *e = by_client(a, c);
	if (!e)
		return;
	e->client = NULL;
	e->ping_us = 0;
	/* Visad, eller laddaren för en som gjorde om sitt fönster (en start har sitt eget fel nedan). */
	bool shown = a->cur == index_of(a, e);
	if (shown || (a->loading == index_of(a, e) && !e->launching))
		pk_app_show(a, -1);
	/* Startar den fortfarande (processgruppen lever, en klient från den kan ansluta via socketen)
	 * visas den när den mappar, som en vanlig start. */
	if (a->pending == index_of(a, e) && !(e->launching && e->pid))
		a->pending = -1;
	/* Visades den och lever gruppen kan en annan klient från den redan vara ansluten (RetroArch:
	 * spelet): som efter remap_ms, visas när den mappar om inget annat valts. */
	if (shown && e->pid && !e->closing && a->pending < 0)
		a->pending = index_of(a, e);
	if (e->closing && !e->pid)
		stop_closing(e);
	if (e->launching && !e->pid)
		launch_failed(e);
	if (clear_if_gone(e))
		return;
	update_tile(e);
	open_waiting(e);
	autostart(e);
}

static bool running(const struct pk_app_entry *e)
{
	return e->used && (e->client || e->pid || e->launching || e->closing);
}

/* Posten får appen d; rutan ritas om (och ikonen läses) bara om namn, färg eller ikon ändrats. */
static void set_def(struct pk_app_entry *e, const struct pk_app_def *d)
{
	struct pk_app *a = e->a;
	struct pk_home *h = &a->ui->home;
	int i = index_of(a, e);
	uint32_t color = d->has_color ? d->color : PK_HOME_TILE_COLOR;
	bool same = e->used && h->tile[i].used && !strcmp(e->name, d->name) && e->color == color && !strcmp(e->icon, d->icon);
	pk_home_set_tile_cat(h, i, d->cat);
	e->used = true;
	e->unknown = false;
	snprintf(e->name, sizeof(e->name), "%s", d->name);
	snprintf(e->cmd, sizeof(e->cmd), "%s", d->cmd);
	snprintf(e->icon, sizeof(e->icon), "%s", d->icon);
	snprintf(e->push, sizeof(e->push), "%s", d->push);
	snprintf(e->cat, sizeof(e->cat), "%s", d->cat);
	e->color = color;
	e->landscape = d->landscape;
	e->portrait = d->portrait;
	e->audio = d->audio;
	e->mouse = d->mouse;
	e->mouse_arg = d->mouse_arg;
	e->scale = d->scale;
	e->background = d->background;
	e->awake = d->awake;
	e->wake = d->wake;
	e->no_kbd = d->no_kbd;
	e->autostart = d->autostart;
	e->link = d->link;
	e->quiet = d->quiet;
	if (e->client)
		set_client_flags(a, e->client, e);
	if (same)
		return;
	pk_home_set_tile(h, i, e->name, e->color);
	if (e->icon[0])
		pk_home_set_tile_icon(h, i, e->icon, stderr);
	update_tile(e);
}

static int find_def(const struct pk_applist *l, const char *name)
{
	for (int k = 0; k < l->n; k++)
		if (!strcmp(l->a[k].name, name))
			return k;
	return -1;
}

void pk_app_update_apps(struct pk_app *a, const struct pk_applist *l)
{
	struct pk_home *h = &a->ui->home;
	bool placed[PK_APPLIST_MAX] = { false }, keep[PK_APP_MAX] = { false };
	/* Appar som kör står kvar på sin ruta. */
	for (int i = 0; i < PK_APP_MAX; i++) {
		struct pk_app_entry *e = &a->e[i];
		if (!running(e))
			continue;
		keep[i] = true;
		int k = e->foreign ? -1 : find_def(l, e->name); /* en titel är inte appen i listan */
		if (k >= 0 && !placed[k]) {
			set_def(e, &l->a[k]);
			placed[k] = true;
		} else if (!e->unknown) {
			fprintf(stderr, "pekskal: %s finns inte längre i applistan; rutan tas bort när den gått\n", e->name);
			e->unknown = true;
			e->cmd[0] = 0;
			e->push[0] = 0;
		}
	}
	/* Resten i listans ordning på de lediga rutorna. */
	int k = 0, left = 0, out = 0;
	for (int i = 0; i < h->ntiles; i++) {
		if (keep[i])
			continue;
		while (k < l->n && placed[k])
			k++;
		if (k < l->n) {
			set_def(&a->e[i], &l->a[k]);
			placed[k++] = true;
		} else if (a->e[i].used) {
			clear_entry(&a->e[i]);
		}
	}
	for (int j = 0; j < l->n; j++)
		out += !placed[j];
	if ((left = out)) {
		fprintf(stderr, "pekskal: %d av %d appar får inte plats på hemmet:", left, l->n);
		for (int j = 0; j < l->n; j++)
			if (!placed[j])
				fprintf(stderr, " %s%s", l->a[j].name, --left ? "," : "\n");
	}
	push_recent(a); /* rutorna kan ha bytt plats, och borttagna appar visas inte */
	/* Var listan tom vid start är användaren inte prövad än. */
	if (!a->can_launch && l->n > out && a->user_name)
		a->can_launch = pk_launch_user(&a->user, a->user_name) == 0;
	for (int i = 0; i < PK_APP_MAX; i++)
		autostart(&a->e[i]);
}

int pk_app_set_apps(struct pk_app *a, const struct pk_applist *l, const char *user)
{
	pk_app_show(a, -1);
	for (int i = 0; i < PK_APP_MAX; i++)
		clear_entry(&a->e[i]);
	a->user_name = user;
	a->can_launch = false;
	pk_app_update_apps(a, l);
	bool any = a->e[0].used;
	return any && !a->can_launch ? -1 : 0;
}

int pk_app_set_command(struct pk_app *a, const char *cmd, const char *user)
{
	struct pk_applist l = { .n = 0 };
	if (cmd && *cmd)
		pk_applist_single(&l, cmd, stderr);
	return pk_app_set_apps(a, &l, user);
}

void pk_app_finish(struct pk_app *a)
{
	if (a->recent.dirty && a->recent_path)
		pk_recent_save(&a->recent, a->recent_path, stderr);
	if (a->recent_timer)
		wl_event_source_remove(a->recent_timer);
	a->recent_timer = NULL;
	a->recent_armed = false;
	for (int i = 0; i < PK_APP_MAX; i++) {
		struct pk_app_entry *e = &a->e[i];
		if (e->launch_timer)
			wl_event_source_remove(e->launch_timer);
		if (e->close_timer)
			wl_event_source_remove(e->close_timer);
		if (e->group_timer)
			wl_event_source_remove(e->group_timer);
		if (e->start_timer)
			wl_event_source_remove(e->start_timer);
		e->launch_timer = e->close_timer = e->group_timer = e->start_timer = NULL;
	}
	if (!a->wl) /* main kom aldrig så långt som till pk_app_init */
		return;
	if (a->remap_timer)
		wl_event_source_remove(a->remap_timer);
	a->remap_timer = NULL;
	if (a->fail_timer)
		wl_event_source_remove(a->fail_timer);
	a->fail_timer = NULL;
	pk_wl_set_map_cb(a->wl, NULL, NULL);
	pk_wl_set_client_cb(a->wl, NULL, NULL);
	pk_wl_set_title_cb(a->wl, NULL, NULL);
	pk_wl_set_text_cb(a->wl, NULL, NULL);
	pk_wl_set_commit_cb(a->wl, NULL, NULL);
}

/* Lever någon process i gruppen (även en zombie, eller en som bytt användare)? */
static bool group_alive(pid_t pgid)
{
	return pgid > 0 && (kill(-pgid, 0) == 0 || errno == EPERM);
}

/* Appens processer är borta: posten följer efter (startfel, stängd, rutan bort). */
static void processes_gone(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	e->pid = 0;
	e->reaped = false;
	e->ping_us = 0;
	e->frozen = false;
	if (e->in_cg)
		pk_cg_remove(a->cg, index_of(a, e));
	e->in_cg = false;
	/* Lever klienten (ett barn till processen) kan appen fortfarande visa något. */
	if (e->launching && !e->client)
		launch_failed(e);
	if (e->closing && !e->client)
		stop_closing(e);
	if (!clear_if_gone(e)) {
		update_tile(e);
		open_waiting(e);
		autostart(e);
	}
}

/*
 * Första processen dog medan klienten hade ett fönster, men gruppen lever. Klienten kan vara den
 * döda processen, vars socket en annan i gruppen ärvt och aldrig läser (en push-tjänst som startats
 * med appen): pinga den. En klient som mappar efteråt lever (on_map).
 */
static void ping_client(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	if (e->client && pk_wl_client_mapped(a->wl, e->client) && pk_wl_ping(a->wl, e->client))
		e->ping_us = pk_now_us();
}

/* Har klienten svarat? Visas laddaren i väntan på svaret visas appen. Inget svar på ping_ms (fryst
 * räknas inte): klienten kopplas bort, och visades appen står felet i stället. */
static void check_ping(struct pk_app_entry *e)
{
	struct pk_app *a = e->a;
	int i = index_of(a, e);
	if (!e->ping_us || !e->client)
		return;
	if (!pk_wl_ping_pending(a->wl, e->client)) {
		e->ping_us = 0;
		if (a->loading == i && a->pending == i)
			pk_app_show(a, i);
		return;
	}
	uint64_t now = pk_now_us();
	if (e->frozen) {
		e->ping_us = now;
		return;
	}
	if (now - e->ping_us < (uint64_t)a->ping_ms * 1000)
		return;
	fprintf(stderr, "pekskal: %s: första processen är död och klienten svarar inte på %d ms, kopplas bort\n",
		e->name, a->ping_ms);
	e->ping_us = 0;
	bool shown = a->cur == i || a->loading == i;
	wl_client_destroy(e->client); /* on_client: posten utan klient */
	if (shown && e->used && e->pid && !e->closing)
		show_dead(e);
}

static int on_group_timeout(void *data)
{
	struct pk_app_entry *e = data;
	if (!e->reaped)
		return 0;
	if (group_alive(e->pid)) {
		check_ping(e);
		wl_event_source_timer_update(e->group_timer, e->a->group_ms > 0 ? e->a->group_ms : 1);
		return 0;
	}
	fprintf(stderr, "pekskal: %s: processgrupp %d är tom\n", e->name, (int)e->pid);
	processes_gone(e);
	return 0;
}

void pk_app_reap(struct pk_app *a)
{
	int status;
	for (pid_t pid; (pid = waitpid(-1, &status, WNOHANG)) > 0;) {
		struct pk_app_entry *e = by_pid(a, pid);
		if (!e) {
			if (a->reap_cb)
				a->reap_cb(a->reap_data, pid, status);
			continue;
		}
		const char *early = e->launching ? " innan den visat något" : "";
		if (WIFEXITED(status))
			fprintf(stderr, "pekskal: %s (pid %d) avslutades med status %d%s\n", e->name, (int)pid,
				WEXITSTATUS(status), early);
		else if (WIFSIGNALED(status))
			fprintf(stderr, "pekskal: %s (pid %d) dog av signal %d%s\n", e->name, (int)pid,
				WTERMSIG(status), early);
		/* Det den startat lever (sh, en startare): appen lever tills gruppen är tom. */
		if (group_alive(pid)) {
			if (!e->group_timer)
				e->group_timer = pk_wl_add_timer(a->wl, on_group_timeout, e);
			if (e->group_timer) {
				fprintf(stderr, "pekskal: %s: processgrupp %d lever, appen räknas som igång\n", e->name,
					(int)pid);
				e->reaped = true;
				ping_client(e);
				wl_event_source_timer_update(e->group_timer, a->group_ms > 0 ? a->group_ms : 1);
				continue;
			}
		}
		processes_gone(e);
	}
}

static void on_commit(void *data, uint64_t t_us, uint64_t cost_us)
{
	struct pk_app *a = data;
	if (a->log)
		pk_timelog_commit(a->log, t_us);
	if (a->rp)
		pk_repaint_commit(a->rp, t_us, cost_us);
}

static void on_text(void *data, struct wl_client *c, enum pk_wl_text ev, uint32_t purpose);

int pk_app_init(struct pk_app *a, struct pk_ui *ui, struct pk_wl *wl, struct pk_timelog *log)
{
	*a = (struct pk_app){ .ui = ui, .wl = wl, .log = log, .cur = -1, .pending = -1, .loading = -1, .launch_ms = PK_APP_LAUNCH_MS,
			      .close_ms = PK_APP_CLOSE_MS, .term_ms = PK_APP_TERM_MS, .remap_ms = PK_APP_REMAP_MS, .fail_ms = PK_APP_FAIL_MS, .group_ms = PK_APP_GROUP_MS, .ping_ms = PK_APP_PING_MS, .autostart_ms = PK_APP_AUTOSTART_MS,
			      .audio_sock = PK_APP_AUDIO_SOCK, .recent_ms = PK_RECENT_SAVE_MS };
	for (int i = 0; i < PK_APP_MAX; i++)
		a->e[i].a = a;
	a->last_land = 1; /* som förut: plattan vriden moturs */
	struct pk_rect r = pk_ui_app_area(ui);
	if (pk_surface_alloc(ui->comp, PK_SURF_APP, r.x, r.y, r.w, r.h) ||
	    pk_bar_init(&a->bar, ui->comp, ui->font, &ui->home.m))
		return -1;
	pk_load_init(&a->load, ui->comp, ui->font, &ui->home.m);
	pk_wl_configure(wl);
	pk_kbd_set_on_key(&ui->kbd, on_key, a);
	pk_home_set_on_app(&ui->home, on_app, a);
	pk_surface_set_visible(ui->comp, PK_SURF_KBD, false);
	pk_home_set_bottom(&ui->home, ui->comp->h);
	a->remap_timer = pk_wl_add_timer(wl, on_remap_timeout, a);
	pk_wl_set_map_cb(wl, on_map, a);
	pk_wl_set_client_cb(wl, on_client, a);
	pk_wl_set_title_cb(wl, on_title, a);
	pk_wl_set_text_cb(wl, on_text, a);
	pk_wl_set_commit_cb(wl, on_commit, a);
	return 0;
}

enum pk_app_meta pk_app_meta(struct pk_app *a, uint64_t now_us)
{
	int i = shown_index(a);
	if (i < 0)
		return PK_APP_META_NONE;
	/* En app täcker textraden, och en liggande apps laddare hela skärmen; andra laddare har
	 * textraden kvar, så där gäller Hem direkt. */
	if ((a->cur >= 0 || a->e[i].landscape) && !pk_bar_visible(&a->bar) && !pk_bar_show(&a->bar, a->e[i].name, now_us))
		return PK_APP_META_BAR;
	pk_app_show(a, -1);
	return PK_APP_META_HOME;
}

void pk_app_tick(struct pk_app *a, uint64_t now_us)
{
	pk_bar_tick(&a->bar, now_us);
	if (!a->asleep)
		pk_load_tick(&a->load, now_us);
}

uint64_t pk_app_deadline(const struct pk_app *a)
{
	uint64_t b = pk_bar_deadline(&a->bar), l = a->asleep ? 0 : pk_load_deadline(&a->load);
	return !b ? l : !l || b < l ? b : l;
}

/* Tangentbordet dolt eller visat för e: liggande bara över appytan medan den visas; stående
 * hör läget till appen, och visas den får appytan ny storlek. */
static void set_kbd(struct pk_app *a, struct pk_app_entry *e, bool hidden)
{
	struct pk_comp *c = a->ui->comp;
	bool cur = a->cur == index_of(a, e);
	if (e->landscape) {
		if (cur)
			pk_surface_set_visible(c, PK_SURF_KBD, !hidden);
		return;
	}
	e->kbd_hidden = hidden;
	if (cur) {
		pk_surface_set_visible(c, PK_SURF_KBD, !hidden);
		apply_view(a);
	}
}

/* zwp_text_input_v3: ett nytt textfält döljer tangentbordet tills något fält får fokus; enable
 * visar det (123 för sifferfält), disable döljer det. */
static void on_text(void *data, struct wl_client *c, enum pk_wl_text ev, uint32_t purpose)
{
	struct pk_app *a = data;
	struct pk_app_entry *e = by_client(a, c);
	if (!e)
		return;
	if (ev == PK_WL_TEXT_NEW) {
		if (!e->text_input)
			set_kbd(a, e, true);
		e->text_input = true;
		return;
	}
	if (ev == PK_WL_TEXT_ON) {
		bool num = purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DIGITS ||
			   purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NUMBER ||
			   purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PHONE ||
			   purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN;
		pk_kbd_set_layer(&a->ui->kbd, num);
	}
	set_kbd(a, e, ev == PK_WL_TEXT_OFF);
}

/* Tgb i raden: i en liggande app tangentbordet på eller av, över appytans nederkant (appytan står
 * kvar; pk_app_show gömmer det igen). I en stående app döljs eller visas det under appen, och appytan
 * får ny storlek och configure; läget hör till appen och står kvar när den visas igen. */
static void toggle_kbd(struct pk_app *a)
{
	if (a->cur < 0)
		return;
	struct pk_app_entry *e = &a->e[a->cur];
	set_kbd(a, e, e->landscape ? a->ui->comp->surf[PK_SURF_KBD].visible : !e->kbd_hidden);
}

/* Raden över appen: Hem och × som textraden, Esc och Meny som tangenter till appen, Tgb
 * tangentbordet. */
static bool bar_touch(struct pk_app *a, const struct pk_touch_event *ev)
{
	enum pk_bar_action act;
	unsigned seq = a->ui->comp->seq;
	if (!pk_bar_touch(&a->bar, ev, &act))
		return false;
	bool key = false;
	switch (act) {
	case PK_BAR_HOME: pk_app_show(a, -1); break;
	case PK_BAR_CLOSE: pk_app_close(a, shown_index(a)); break;
	case PK_BAR_ESC: key = !pk_wl_send_key(a->wl, PK_KEYSYM_ESCAPE, 0); break;
	case PK_BAR_MENU: key = !pk_wl_send_key(a->wl, PK_KEYSYM_F(5), PK_MOD_CTRL); break;
	case PK_BAR_KBD: toggle_kbd(a); break;
	case PK_BAR_NONE: break;
	}
	if (a->log && ev->type == PK_TOUCH_DOWN && (key || a->ui->comp->seq != seq)) {
		pk_timelog_input(a->log, ev->t_us, ev->x, ev->y);
		if (key)
			pk_timelog_await_commit(a->log);
	}
	return true;
}

static void touch(struct pk_app *a, const struct pk_touch_event *ev)
{
	if (bar_touch(a, ev) || pk_load_touch(&a->load, ev)) /* laddaren täcker hemmet */
		return;
	if (pk_wl_touch(a->wl, ev)) {
		if (a->log && ev->type == PK_TOUCH_DOWN) {
			pk_timelog_input(a->log, ev->t_us, ev->x, ev->y);
			pk_timelog_await_commit(a->log);
		}
		return;
	}
	a->key_sent = false;
	pk_ui_touch(a->ui, ev); /* loggar trycket om det ritade något (tangenten) */
	/* Gick tangenten till klienten är det klientens bild som räknas, inte tangentens. */
	struct pk_timelog *l = a->log;
	if (a->key_sent && l && l->n && l->e[l->n - 1].t_input == ev->t_us)
		pk_timelog_await_commit(a->log);
	a->key_sent = false;
}

void pk_app_touch(struct pk_app *a, const struct pk_touch_event *ev)
{
	if (ev->type == PK_TOUCH_DOWN && !++a->tap)
		a->tap = 1;
	a->in_touch = true;
	touch(a, ev);
	a->in_touch = false;
}
