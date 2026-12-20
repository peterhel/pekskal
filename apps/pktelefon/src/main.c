/*
 * pktelefon: telefonen för pekskal. En Wayland-klient (wl_shm, xdg_shell, wl_touch) som ritar i
 * CPU; SIP sköts av baresip, en egen process som appen styr över ctrl_tcp (bclient.c). När ett
 * samtal kommer in ringer appen (ring.c) och ber skalet visa den (xdg_activation_v1; skalet visar
 * en dold app bara om den har '|väck' i applistan). Loopen pollar Wayland, baresip, ringsignalens
 * och samtalstidens timrar och mixern; i vila vaknar processen inte alls.
 */
#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#include "bclient.h"
#include "gesture.h"
#include "mixer.h"
#include "phone.h"
#include "ring.h"
#include "ui.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define DEFAULT_FONT "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf"
#define DEFAULT_W 800
#define DEFAULT_H 840
#define DEFAULT_PORT 4444
#define VOL_STEP 10

struct tel {
	struct pt_phone ph;
	struct pt_ui ui;
	struct mu_gesture g;
	struct pt_bclient *bc;
	struct pt_ring ring;
	struct pk_mixer mx;
	struct pk_font *font;
	struct pk_metrics m;
	int clock; /* samtalets tid: en gång i sekunden medan ett samtal är kopplat */
	enum pt_call shown_call; /* senast tillämpade (ringsignal, tid, aktivering) */

	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct xdg_wm_base *wm;
	struct xdg_activation_v1 *act;
	struct wl_seat *seat;
	struct wl_touch *touch;
	struct wl_output *output;
	struct wl_surface *surf;
	struct xdg_surface *xsurf;
	struct xdg_toplevel *top;
	int out_w_px, out_h_px, out_w_mm, out_h_mm;
	int cfg_w, cfg_h;
	bool configured, quit;

	struct wl_buffer *buf;
	struct pk_fb fb;
	size_t buf_size;
	bool busy;
	bool laid_out;
};

static void nop() {}

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static long rss_kb(void)
{
	FILE *f = fopen("/proc/self/status", "r");
	char line[256];
	long kb = -1;
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "VmRSS: %ld", &kb) == 1)
			break;
	if (f)
		fclose(f);
	return kb;
}

/* ---- xdg_activation: be skalet visa appen ---- */

static void token_done(void *data, struct xdg_activation_token_v1 *tok, const char *token)
{
	struct tel *t = data;
	if (t->act && t->surf)
		xdg_activation_v1_activate(t->act, token, t->surf);
	xdg_activation_token_v1_destroy(tok);
	fprintf(stderr, "pktelefon: ber skalet visa appen (inkommande samtal)\n");
}

static const struct xdg_activation_token_v1_listener token_l = { .done = token_done };

static void activate(struct tel *t)
{
	if (!t->act || !t->surf)
		return;
	struct xdg_activation_token_v1 *tok = xdg_activation_v1_get_activation_token(t->act);
	xdg_activation_token_v1_add_listener(tok, &token_l, t);
	xdg_activation_token_v1_set_surface(tok, t->surf);
	xdg_activation_token_v1_set_app_id(tok, "pktelefon");
	xdg_activation_token_v1_commit(tok);
}

/* ---- tillståndet → yta, ringsignal, tid ---- */

static void apply(struct tel *t)
{
	struct pt_phone *p = &t->ph;
	if (t->laid_out)
		pt_ui_update(&t->ui, p);
	pt_ring_set(&t->ring, p->call == PT_C_INCOMING);
	if (p->call != t->shown_call) {
		struct itimerspec it = { 0 };
		if (p->call == PT_C_ACTIVE)
			it.it_value.tv_sec = it.it_interval.tv_sec = 1;
		timerfd_settime(t->clock, 0, &it, NULL);
		if (p->call == PT_C_INCOMING)
			activate(t);
		t->shown_call = p->call;
	}
	t->ui.now = now_ms();
}

static void say(struct tel *t, const char *cmd, const char *params, const char *token)
{
	if (pt_bclient_send(t->bc, cmd, params, token))
		fprintf(stderr, "pktelefon: kan inte skicka %s, ingen förbindelse med baresip\n", cmd);
}

static void on_msg(void *data, const struct pt_msg *m)
{
	struct tel *t = data;
	if (m->kind == PT_MSG_EVENT && m->ev != PT_EV_OTHER)
		fprintf(stderr, "pktelefon: %s%s%s\n", m->type, m->param[0] ? ": " : "", m->param);
	else if (m->kind == PT_MSG_RESPONSE && !m->ok)
		fprintf(stderr, "pktelefon: baresip svarade fel på %s: %s\n", m->token[0] ? m->token : "?", m->data);
	if (pt_phone_msg(&t->ph, m, now_ms()))
		apply(t);
	/* Samtalet slutade och baresip håller ett till (inkommande under samtalet): visa det. */
	if (m->kind == PT_MSG_EVENT && m->ev == PT_EV_CALL_CLOSED && t->ph.call == PT_C_IDLE && t->ph.others > 0)
		say(t, "listcalls", NULL, PT_TOK_LISTCALLS);
}

static void on_link(void *data, bool up)
{
	struct tel *t = data;
	if (pt_phone_link(&t->ph, up))
		apply(t);
}

static void volume(struct tel *t, int step)
{
	if (t->mx.fd < 0)
		return;
	int pct = pk_mixer_to_pct(&t->mx.master, t->mx.raw) + step;
	pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
	if (pk_mixer_set_master(&t->mx, pk_mixer_from_pct(&t->mx.master, pct)) == 0)
		pt_ui_set_vol(&t->ui, pk_mixer_to_pct(&t->mx.master, t->mx.raw));
}

static void tap(struct tel *t, int x, int y)
{
	struct pt_phone *p = &t->ph;
	char key = 0;
	switch (pt_ui_hit(&t->ui, x, y, &key)) {
	case PT_HIT_KEY:
		if (p->call == PT_C_IDLE) {
			if (pt_phone_key(p, key))
				apply(t);
		} else {
			char s[2] = { key, 0 };
			say(t, "sndcode", s, NULL);
			pt_phone_dtmf(p, key);
			apply(t);
		}
		break;
	case PT_HIT_DEL:
		if (pt_phone_del(p))
			apply(t);
		break;
	case PT_HIT_CALL:
		if (!pt_bclient_up(t->bc)) {
			snprintf(p->note, sizeof(p->note), "baresip svarar inte");
			apply(t);
		} else if (pt_phone_dial(p)) {
			say(t, "dial", p->number, PT_TOK_DIAL);
			apply(t);
		}
		break;
	case PT_HIT_HANGUP:
		say(t, "hangup", pt_phone_target(p), NULL);
		pt_phone_hangup(p, "Samtalet avslutades");
		apply(t);
		break;
	case PT_HIT_REJECT:
		say(t, "hangup", pt_phone_target(p), NULL);
		pt_phone_hangup(p, "Avvisat");
		apply(t);
		break;
	case PT_HIT_ANSWER:
		say(t, "accept", pt_phone_target(p), NULL);
		pt_phone_answer(p, now_ms());
		apply(t);
		break;
	case PT_HIT_MUTE:
		say(t, "mute", NULL, PT_TOK_MUTE);
		pt_phone_mute(p);
		apply(t);
		break;
	case PT_HIT_PAD:
		p->dtmf_open = !p->dtmf_open;
		apply(t);
		break;
	case PT_HIT_VOL_DOWN: volume(t, -VOL_STEP); break;
	case PT_HIT_VOL_UP: volume(t, VOL_STEP); break;
	case PT_HIT_NONE: break;
	}
}

/* ---- Wayland ---- */

static void buf_release(void *data, struct wl_buffer *b)
{
	(void)b;
	((struct tel *)data)->busy = false;
}

static const struct wl_buffer_listener buf_l = { .release = buf_release };

static int make_buffer(struct tel *t, int w, int h)
{
	if (t->buf) {
		wl_buffer_destroy(t->buf);
		munmap(t->fb.px, t->buf_size);
		t->buf = NULL;
	}
	size_t size = (size_t)w * h * 4;
	int fd = memfd_create("pktelefon", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size)) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	void *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (px == MAP_FAILED) {
		close(fd);
		return -1;
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(t->shm, fd, size);
	t->buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(t->buf, &buf_l, t);
	t->fb = (struct pk_fb){ px, w, h, w };
	t->buf_size = size;
	t->busy = false;
	return 0;
}

static void relayout(struct tel *t, int w, int h)
{
	if (make_buffer(t, w, h)) {
		fprintf(stderr, "pktelefon: ingen buffert för %dx%d\n", w, h);
		t->quit = true;
		return;
	}
	t->laid_out = pt_ui_layout(&t->ui, &t->m, t->font, w, h) == 0;
	if (!t->laid_out) {
		fprintf(stderr, "pktelefon: %dx%d är för litet\n", w, h);
		pk_fb_fill(&t->fb, (struct pk_rect){ 0, 0, w, h }, 0);
		t->ui.w = w;
		t->ui.h = h;
		t->ui.damage = (struct pk_rect){ 0, 0, w, h };
		return;
	}
	mu_gesture_init(&t->g, pt_ui_px_per_mm(&t->ui));
	apply(t);
}

static void paint(struct tel *t)
{
	struct pk_rect d = t->ui.damage;
	if (!t->buf || t->busy || pk_rect_empty(d))
		return;
	if (t->laid_out)
		pt_ui_render(&t->ui, &t->ph, &t->fb);
	d = t->ui.damage;
	wl_surface_attach(t->surf, t->buf, 0, 0);
	wl_surface_damage_buffer(t->surf, d.x, d.y, d.w, d.h);
	wl_surface_commit(t->surf);
	t->busy = true;
	t->ui.damage = (struct pk_rect){ 0 };
}

static void touch_down(void *data, struct wl_touch *w, uint32_t serial, uint32_t time, struct wl_surface *s,
		       int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)w, (void)serial, (void)time, (void)s;
	struct tel *t = data;
	mu_gesture_down(&t->g, id, wl_fixed_to_double(x), wl_fixed_to_double(y));
}

static void touch_motion(void *data, struct wl_touch *w, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)w, (void)time;
	struct tel *t = data;
	double dy;
	mu_gesture_motion(&t->g, id, wl_fixed_to_double(x), wl_fixed_to_double(y), &dy);
}

static void touch_up(void *data, struct wl_touch *w, uint32_t serial, uint32_t time, int32_t id)
{
	(void)w, (void)serial, (void)time;
	struct tel *t = data;
	if (mu_gesture_up(&t->g, id) == MU_G_TAP && t->laid_out)
		tap(t, (int)t->g.x0, (int)t->g.y0);
}

static void touch_cancel(void *data, struct wl_touch *w)
{
	(void)w;
	mu_gesture_cancel(&((struct tel *)data)->g);
}

static const struct wl_touch_listener touch_l = {
	.down = touch_down, .up = touch_up, .motion = touch_motion, .frame = nop, .cancel = touch_cancel,
	.shape = nop, .orientation = nop,
};

static void seat_caps(void *data, struct wl_seat *s, uint32_t caps)
{
	struct tel *t = data;
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !t->touch) {
		t->touch = wl_seat_get_touch(s);
		wl_touch_add_listener(t->touch, &touch_l, t);
	}
}

static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = nop };

static void out_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t w_mm, int32_t h_mm,
			 int32_t sub, const char *make, const char *model, int32_t tr)
{
	(void)o, (void)x, (void)y, (void)sub, (void)make, (void)model, (void)tr;
	struct tel *t = data;
	t->out_w_mm = w_mm;
	t->out_h_mm = h_mm;
}

static void out_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r)
{
	(void)o, (void)r;
	struct tel *t = data;
	if (flags & WL_OUTPUT_MODE_CURRENT) {
		t->out_w_px = w;
		t->out_h_px = h;
	}
}

static const struct wl_output_listener out_l = {
	.geometry = out_geometry, .mode = out_mode, .done = nop, .scale = nop, .name = nop, .description = nop,
};

static void ping(void *data, struct xdg_wm_base *w, uint32_t serial)
{
	(void)data;
	xdg_wm_base_pong(w, serial);
}

static const struct xdg_wm_base_listener wm_l = { .ping = ping };

static void xsurf_configure(void *data, struct xdg_surface *x, uint32_t serial)
{
	struct tel *t = data;
	xdg_surface_ack_configure(x, serial);
	int w = t->cfg_w > 0 ? t->cfg_w : DEFAULT_W, h = t->cfg_h > 0 ? t->cfg_h : DEFAULT_H;
	if (!t->configured || w != t->fb.w || h != t->fb.h)
		relayout(t, w, h);
	else
		/* Samma storlek, men skalet kan ha släppt bilden (appen dold): rita hela fönstret. */
		pt_ui_damage(&t->ui, (struct pk_rect){ 0, 0, t->fb.w, t->fb.h });
	t->configured = true;
}

static const struct xdg_surface_listener xsurf_l = { .configure = xsurf_configure };

static void top_configure(void *data, struct xdg_toplevel *x, int32_t w, int32_t h, struct wl_array *st)
{
	(void)x, (void)st;
	struct tel *t = data;
	t->cfg_w = w;
	t->cfg_h = h;
}

static void top_close(void *data, struct xdg_toplevel *x)
{
	(void)x;
	((struct tel *)data)->quit = true;
}

static const struct xdg_toplevel_listener top_l = {
	.configure = top_configure, .close = top_close, .configure_bounds = nop, .wm_capabilities = nop,
};

static void global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v)
{
	struct tel *t = data;
	if (!strcmp(iface, wl_compositor_interface.name)) {
		t->comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	} else if (!strcmp(iface, wl_shm_interface.name)) {
		t->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		t->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(t->wm, &wm_l, t);
	} else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
		t->act = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
	} else if (!strcmp(iface, wl_seat_interface.name) && !t->seat) {
		t->seat = wl_registry_bind(r, name, &wl_seat_interface, v < 5 ? v : 5);
		wl_seat_add_listener(t->seat, &seat_l, t);
	} else if (!strcmp(iface, wl_output_interface.name) && !t->output) {
		t->output = wl_registry_bind(r, name, &wl_output_interface, v < 2 ? v : 2);
		wl_output_add_listener(t->output, &out_l, t);
	}
}

static const struct wl_registry_listener reg_l = { .global = global, .global_remove = nop };

static int run_wayland(struct tel *t)
{
	t->dpy = wl_display_connect(NULL);
	if (!t->dpy) {
		fprintf(stderr, "pktelefon: ingen Wayland-server (WAYLAND_SOCKET/WAYLAND_DISPLAY)\n");
		return 1;
	}
	wl_registry_add_listener(wl_display_get_registry(t->dpy), &reg_l, t);
	wl_display_roundtrip(t->dpy);
	wl_display_roundtrip(t->dpy);
	if (!t->comp || !t->shm || !t->wm) {
		fprintf(stderr, "pktelefon: servern saknar wl_compositor, wl_shm eller xdg_wm_base\n");
		return 1;
	}
	if (!t->act)
		fprintf(stderr, "pktelefon: servern saknar xdg_activation_v1: inkommande samtal visar inte appen\n");
	if (t->out_w_px > 0 && t->out_h_px > 0 && t->out_w_mm > 0 && t->out_h_mm > 0)
		t->m = (struct pk_metrics){ t->out_w_px, t->out_h_px, t->out_w_mm, t->out_h_mm };

	t->surf = wl_compositor_create_surface(t->comp);
	t->xsurf = xdg_wm_base_get_xdg_surface(t->wm, t->surf);
	xdg_surface_add_listener(t->xsurf, &xsurf_l, t);
	t->top = xdg_surface_get_toplevel(t->xsurf);
	xdg_toplevel_add_listener(t->top, &top_l, t);
	xdg_toplevel_set_title(t->top, "Telefon");
	xdg_toplevel_set_app_id(t->top, "pktelefon");
	wl_surface_commit(t->surf);

	while (!t->quit) {
		paint(t);
		while (wl_display_prepare_read(t->dpy))
			wl_display_dispatch_pending(t->dpy);
		if (wl_display_flush(t->dpy) < 0 && errno != EAGAIN) {
			wl_display_cancel_read(t->dpy);
			break;
		}
		struct pollfd fds[] = {
			{ .fd = wl_display_get_fd(t->dpy), .events = POLLIN },
			{ .fd = pt_bclient_fd(t->bc), .events = pt_bclient_events(t->bc) },
			{ .fd = pt_bclient_timer_fd(t->bc), .events = POLLIN },
			{ .fd = pt_ring_fd(&t->ring), .events = POLLIN },
			{ .fd = t->clock, .events = POLLIN },
			{ .fd = t->mx.fd, .events = POLLIN },
		};
		if (poll(fds, sizeof(fds) / sizeof(fds[0]), -1) < 0 && errno != EINTR) {
			wl_display_cancel_read(t->dpy);
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(t->dpy) < 0)
				break;
		} else {
			wl_display_cancel_read(t->dpy);
		}
		if (wl_display_dispatch_pending(t->dpy) < 0)
			break;
		if (fds[1].revents || (fds[2].revents & POLLIN))
			pt_bclient_dispatch(t->bc);
		if (fds[3].revents & POLLIN)
			pt_ring_dispatch(&t->ring);
		if (fds[4].revents & POLLIN) {
			uint64_t ticks;
			if (read(t->clock, &ticks, sizeof(ticks)) > 0 && t->laid_out)
				pt_ui_tick(&t->ui, &t->ph, now_ms());
		}
		if ((fds[5].revents & POLLIN) && pk_mixer_dispatch(&t->mx))
			pt_ui_set_vol(&t->ui, pk_mixer_to_pct(&t->mx.master, t->mx.raw));
	}
	return 0;
}

/* ---- utan Wayland: rita en vy till PPM och mät minnet ---- */

static int run_headless(struct tel *t, const char *dump, const char *view)
{
	int w = DEFAULT_W, h = DEFAULT_H;
	uint32_t *px = calloc((size_t)w * h, 4);
	if (!px || pt_ui_layout(&t->ui, &t->m, t->font, w, h))
		return 1;
	struct pt_phone *p = &t->ph;
	p->link = PT_L_UP;
	p->reg = PT_R_OK;
	snprintf(p->dial, sizeof(p->dial), "0123456789");
	if (view && strcmp(view, "knappsats")) {
		pt_phone_dial(p);
		snprintf(p->name, sizeof(p->name), "Namn Namnsson");
		p->call = PT_C_INCOMING;
		if (strcmp(view, "inkommande"))
			pt_phone_answer(p, now_ms() - 83000);
		p->dtmf_open = !strcmp(view, "dtmf");
		if (p->dtmf_open)
			snprintf(p->dtmf, sizeof(p->dtmf), "1234#");
	}
	t->fb = (struct pk_fb){ px, w, h, w };
	pt_ui_update(&t->ui, p);
	pt_ui_tick(&t->ui, p, now_ms());
	pt_ui_render(&t->ui, p, &t->fb);
	printf("RSS i vila: %ld kB\n", rss_kb());
	if (dump && pk_fb_write_ppm(&t->fb, dump))
		fprintf(stderr, "pktelefon: kan inte skriva %s\n", dump);
	free(px);
	return 0;
}

static void usage(void)
{
	fprintf(stderr, "användning: pktelefon [--font TTF] [--host 127.0.0.1] [--port 4444]\n"
			"               [--start SKRIPT ($PKTELEFON_START, annars ~/.baresip/start.sh), \"\" = starta inte]\n"
			"               [--ring ALSA-ENHET (default) | none] [--card-id rt5640, \"\" = ingen volym]\n"
			"               [--master ELEMENT]\n"
			"               [--headless [--dump FIL.ppm] [--view knappsats|samtal|dtmf|inkommande]]\n");
}

int main(int argc, char **argv)
{
	const char *font = DEFAULT_FONT, *host = "127.0.0.1", *start = getenv("PKTELEFON_START");
	const char *ring = "default", *card = PK_MIXER_CARD_ID, *master = NULL, *dump = NULL, *view = NULL;
	int port = DEFAULT_PORT;
	bool headless = false;
	static const struct option opts[] = {
		{ "font", required_argument, NULL, 'f' },    { "host", required_argument, NULL, 'o' },
		{ "port", required_argument, NULL, 'p' },    { "start", required_argument, NULL, 's' },
		{ "ring", required_argument, NULL, 'r' },    { "card-id", required_argument, NULL, 'c' },
		{ "master", required_argument, NULL, 'm' },  { "headless", no_argument, NULL, 'H' },
		{ "dump", required_argument, NULL, 'd' },    { "view", required_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'h' },          { 0 },
	};
	for (int c; (c = getopt_long(argc, argv, "", opts, NULL)) != -1;) {
		switch (c) {
		case 'f': font = optarg; break;
		case 'o': host = optarg; break;
		case 'p': port = atoi(optarg); break;
		case 's': start = optarg; break;
		case 'r': ring = optarg; break;
		case 'c': card = optarg; break;
		case 'm': master = optarg; break;
		case 'H': headless = true; break;
		case 'd': dump = optarg; break;
		case 'v': view = optarg; break;
		default: usage(); return c == 'h' ? 0 : 2;
		}
	}

	static struct tel t;
	pt_phone_init(&t.ph);
	t.mx.fd = -1;
	t.ui.vol = -1;
	t.font = pk_font_open(font);
	if (!t.font)
		return 1;
	t.m = (struct pk_metrics){ 800, 1280, PK_DEFAULT_W_MM, PK_DEFAULT_H_MM };
	if (headless) {
		int r = run_headless(&t, dump, view);
		pk_font_close(t.font);
		return r;
	}

	char *own = NULL;
	const char *home = getenv("HOME");
	if (!start && asprintf(&own, "%s/.baresip/start.sh", home ? home : "") > 0)
		start = own;
	t.clock = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	t.bc = pt_bclient_new(host, port, start, (struct pt_bclient_cb){ &t, on_msg, on_link });
	if (t.clock < 0 || !t.bc || pt_ring_init(&t.ring, strcmp(ring, "none") ? ring : NULL)) {
		fprintf(stderr, "pktelefon: kan inte starta\n");
		return 1;
	}
	free(own);
	if (*card && pk_mixer_open(&t.mx, card, master, false, stderr) == 0)
		t.ui.vol = pk_mixer_to_pct(&t.mx.master, t.mx.raw);
	else
		t.mx.fd = -1;

	int r = run_wayland(&t);

	pt_bclient_free(t.bc);
	pt_ring_finish(&t.ring);
	pk_mixer_close(&t.mx);
	pk_font_close(t.font);
	if (t.dpy)
		wl_display_disconnect(t.dpy);
	return r;
}
