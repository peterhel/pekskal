/*
 * pkmusik: musikappen för pekskal. En Wayland-klient (wl_shm, xdg_shell, wl_touch) som ritar i
 * CPU. Uppspelningen sköts av pkspelare (en egen process, se spelare.c); pkmusik är
 * fjärrkontrollen och visar det pkspelare rapporterar. Loopen pollar Wayland, pkspelare och curl;
 * i vila vaknar processen inte alls (positionen kommer från pkspelare, en gång i sekunden medan
 * något spelar).
 */
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#include "app.h"
#include "conf.h"
#include "gesture.h"
#include "http.h"
#include "pclient.h"
#include "proto.h"
#include "ui.h"
#include "xdg-shell-client-protocol.h"

#define DEFAULT_FONT "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf"
#define DEFAULT_W 800
#define DEFAULT_H 840

struct musik {
	struct mu_conf conf;
	struct mu_ui ui;
	struct mu_app app;
	struct mu_gesture g;
	struct mu_pclient *pc;
	double dur; /* spårets längd enligt pkspelare (för tryck i tidslinjen) */
	struct mu_http *http;
	struct pk_font *font;
	struct pk_metrics m;
	int error_timer; /* engångs: tar bort ett uppspelningsfel från spelarens rad */

	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct xdg_wm_base *wm;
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
	bool busy; /* bufferten är hos servern */
	bool laid_out;
};

static void nop() {}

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

/* ---- glue: app → nät och spelare ---- */

static void on_fetched(void *data, unsigned tag, const char *body, size_t len, const char *err)
{
	struct musik *mu = data;
	mu_app_fetched(&mu->app, tag, body, len, err);
}

static void op_fetch(void *data, unsigned gen, const char *url, const char *hdr)
{
	struct musik *mu = data;
	if (!mu->http || mu_http_get(mu->http, gen, url, hdr))
		mu_app_fetched(&mu->app, gen, NULL, 0, "kan inte starta hämtningen");
}

static void op_cancel(void *data)
{
	struct musik *mu = data;
	if (mu->http)
		mu_http_cancel_all(mu->http);
}

static int op_play(void *data, const struct mu_playlist *l, int start)
{
	struct musik *mu = data;
	char *line = mu_cmd_play(l, start);
	int r = line && mu->pc ? mu_pclient_send(mu->pc, line) : -1;
	free(line);
	return r;
}

static void say(struct musik *mu, const char *line)
{
	if (mu->pc)
		mu_pclient_send(mu->pc, line);
}

static void op_toggle(void *data) { say(data, "toggle"); }
static void op_prev(void *data) { say(data, "prev"); }
static void op_next(void *data) { say(data, "next"); }

static void op_seek(void *data, double f)
{
	struct musik *mu = data;
	char line[64];
	if (mu->dur <= 0)
		return;
	snprintf(line, sizeof(line), "seek %.3f", f * mu->dur);
	say(mu, line);
}

static void on_state(void *data, const struct mu_state *s)
{
	struct musik *mu = data;
	mu->dur = s->dur;
	mu_app_player(&mu->app, s);
	if (s->error) {
		struct itimerspec it = { .it_value.tv_sec = MU_ERROR_HOLD_S };
		timerfd_settime(mu->error_timer, 0, &it, NULL);
	}
	mu_app_time(&mu->app, s->pos);
}

static void on_lost(void *data)
{
	struct musik *mu = data;
	mu->dur = 0;
	mu_app_lost(&mu->app);
}

/* ---- Wayland ---- */

static void buf_release(void *data, struct wl_buffer *b)
{
	(void)b;
	((struct musik *)data)->busy = false;
}

static const struct wl_buffer_listener buf_l = { .release = buf_release };

static int make_buffer(struct musik *mu, int w, int h)
{
	if (mu->buf) {
		wl_buffer_destroy(mu->buf);
		munmap(mu->fb.px, mu->buf_size);
		mu->buf = NULL;
	}
	size_t size = (size_t)w * h * 4;
	int fd = memfd_create("pkmusik", MFD_CLOEXEC);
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
	struct wl_shm_pool *pool = wl_shm_create_pool(mu->shm, fd, size);
	mu->buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(mu->buf, &buf_l, mu);
	mu->fb = (struct pk_fb){ px, w, h, w };
	mu->buf_size = size;
	mu->busy = false;
	return 0;
}

static void relayout(struct musik *mu, int w, int h)
{
	if (make_buffer(mu, w, h)) {
		fprintf(stderr, "pkmusik: ingen buffert för %dx%d\n", w, h);
		mu->quit = true;
		return;
	}
	mu->laid_out = mu_ui_layout(&mu->ui, &mu->m, mu->font, w, h) == 0;
	if (!mu->laid_out) {
		fprintf(stderr, "pkmusik: %dx%d är för litet\n", w, h);
		pk_fb_fill(&mu->fb, (struct pk_rect){ 0, 0, w, h }, 0);
		mu->ui.w = w;
		mu->ui.h = h;
		mu->ui.damage = (struct pk_rect){ 0, 0, w, h };
		return;
	}
	mu_gesture_init(&mu->g, mu_ui_px_per_mm(&mu->ui));
	mu_app_show(&mu->app);
}

static void paint(struct musik *mu)
{
	struct pk_rect d = mu->ui.damage;
	if (!mu->buf || mu->busy || pk_rect_empty(d))
		return;
	if (mu->laid_out)
		mu_ui_render(&mu->ui, &mu->fb);
	d = mu->ui.damage;
	wl_surface_attach(mu->surf, mu->buf, 0, 0);
	wl_surface_damage_buffer(mu->surf, d.x, d.y, d.w, d.h);
	wl_surface_commit(mu->surf);
	mu->busy = true;
	mu->ui.damage = (struct pk_rect){ 0 };
}

static void touch_down(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
		       struct wl_surface *s, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)t, (void)serial, (void)time, (void)s;
	struct musik *mu = data;
	mu_gesture_down(&mu->g, id, wl_fixed_to_double(x), wl_fixed_to_double(y));
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x,
			 wl_fixed_t y)
{
	(void)t, (void)time;
	struct musik *mu = data;
	double dy;
	if (mu_gesture_motion(&mu->g, id, wl_fixed_to_double(x), wl_fixed_to_double(y), &dy) == MU_G_DRAG &&
	    mu->laid_out)
		mu_ui_scroll(&mu->ui, dy);
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id)
{
	(void)t, (void)serial, (void)time;
	struct musik *mu = data;
	if (mu_gesture_up(&mu->g, id) == MU_G_TAP && mu->laid_out)
		mu_app_tap(&mu->app, (int)mu->g.x0, (int)mu->g.y0);
}

static void touch_cancel(void *data, struct wl_touch *t)
{
	(void)t;
	mu_gesture_cancel(&((struct musik *)data)->g);
}

static const struct wl_touch_listener touch_l = {
	.down = touch_down, .up = touch_up, .motion = touch_motion, .frame = nop, .cancel = touch_cancel,
	.shape = nop, .orientation = nop,
};

static void seat_caps(void *data, struct wl_seat *s, uint32_t caps)
{
	struct musik *mu = data;
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !mu->touch) {
		mu->touch = wl_seat_get_touch(s);
		wl_touch_add_listener(mu->touch, &touch_l, mu);
	}
}

static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = nop };

static void out_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t w_mm, int32_t h_mm,
			 int32_t sub, const char *make, const char *model, int32_t tr)
{
	(void)o, (void)x, (void)y, (void)sub, (void)make, (void)model, (void)tr;
	struct musik *mu = data;
	mu->out_w_mm = w_mm;
	mu->out_h_mm = h_mm;
}

static void out_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r)
{
	(void)o, (void)r;
	struct musik *mu = data;
	if (flags & WL_OUTPUT_MODE_CURRENT) {
		mu->out_w_px = w;
		mu->out_h_px = h;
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
	struct musik *mu = data;
	xdg_surface_ack_configure(x, serial);
	int w = mu->cfg_w > 0 ? mu->cfg_w : DEFAULT_W, h = mu->cfg_h > 0 ? mu->cfg_h : DEFAULT_H;
	if (!mu->configured || w != mu->fb.w || h != mu->fb.h)
		relayout(mu, w, h);
	else
		/* Samma storlek, men skalet kan ha släppt bilden (appen dold, Hem och tillbaka):
		 * rita och committa hela fönstret. Är bufferten hos servern väntar paint på release. */
		mu_ui_damage(&mu->ui, (struct pk_rect){ 0, 0, mu->fb.w, mu->fb.h });
	mu->configured = true;
}

static const struct xdg_surface_listener xsurf_l = { .configure = xsurf_configure };

static void top_configure(void *data, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st)
{
	(void)t, (void)st;
	struct musik *mu = data;
	mu->cfg_w = w;
	mu->cfg_h = h;
}

static void top_close(void *data, struct xdg_toplevel *t)
{
	(void)t;
	((struct musik *)data)->quit = true;
}

static const struct xdg_toplevel_listener top_l = {
	.configure = top_configure, .close = top_close, .configure_bounds = nop, .wm_capabilities = nop,
};

static void global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v)
{
	struct musik *mu = data;
	if (!strcmp(iface, wl_compositor_interface.name)) {
		mu->comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	} else if (!strcmp(iface, wl_shm_interface.name)) {
		mu->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		mu->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(mu->wm, &wm_l, mu);
	} else if (!strcmp(iface, wl_seat_interface.name) && !mu->seat) {
		mu->seat = wl_registry_bind(r, name, &wl_seat_interface, v < 5 ? v : 5);
		wl_seat_add_listener(mu->seat, &seat_l, mu);
	} else if (!strcmp(iface, wl_output_interface.name) && !mu->output) {
		mu->output = wl_registry_bind(r, name, &wl_output_interface, v < 2 ? v : 2);
		wl_output_add_listener(mu->output, &out_l, mu);
	}
}

static const struct wl_registry_listener reg_l = { .global = global, .global_remove = nop };

static int run_wayland(struct musik *mu)
{
	mu->dpy = wl_display_connect(NULL);
	if (!mu->dpy) {
		fprintf(stderr, "pkmusik: ingen Wayland-server (WAYLAND_SOCKET/WAYLAND_DISPLAY)\n");
		return 1;
	}
	wl_registry_add_listener(wl_display_get_registry(mu->dpy), &reg_l, mu);
	wl_display_roundtrip(mu->dpy);
	wl_display_roundtrip(mu->dpy); /* wl_output:s och wl_seat:s händelser */
	if (!mu->comp || !mu->shm || !mu->wm) {
		fprintf(stderr, "pkmusik: servern saknar wl_compositor, wl_shm eller xdg_wm_base\n");
		return 1;
	}
	if (mu->out_w_px > 0 && mu->out_h_px > 0 && mu->out_w_mm > 0 && mu->out_h_mm > 0)
		mu->m = (struct pk_metrics){ mu->out_w_px, mu->out_h_px, mu->out_w_mm, mu->out_h_mm };

	mu->surf = wl_compositor_create_surface(mu->comp);
	mu->xsurf = xdg_wm_base_get_xdg_surface(mu->wm, mu->surf);
	xdg_surface_add_listener(mu->xsurf, &xsurf_l, mu);
	mu->top = xdg_surface_get_toplevel(mu->xsurf);
	xdg_toplevel_add_listener(mu->top, &top_l, mu);
	xdg_toplevel_set_title(mu->top, "Musik");
	xdg_toplevel_set_app_id(mu->top, "pkmusik");
	wl_surface_commit(mu->surf);

	enum { MAXFD = 4 + 16 };
	struct pollfd fds[MAXFD];
	while (!mu->quit) {
		paint(mu);
		while (wl_display_prepare_read(mu->dpy))
			wl_display_dispatch_pending(mu->dpy);
		if (wl_display_flush(mu->dpy) < 0 && errno != EAGAIN) {
			wl_display_cancel_read(mu->dpy);
			break;
		}
		int n = 0, timeout = -1;
		fds[n++] = (struct pollfd){ .fd = wl_display_get_fd(mu->dpy), .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = mu_pclient_fd(mu->pc), .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = mu_pclient_timer_fd(mu->pc), .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = mu->error_timer, .events = POLLIN };
		int nhttp = mu->http ? mu_http_fds(mu->http, fds + n, MAXFD - n, &timeout) : 0;
		n += nhttp;
		if (poll(fds, n, timeout) < 0 && errno != EINTR) {
			wl_display_cancel_read(mu->dpy);
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(mu->dpy) < 0)
				break;
		} else {
			wl_display_cancel_read(mu->dpy);
		}
		if (wl_display_dispatch_pending(mu->dpy) < 0)
			break;
		if ((fds[1].revents | fds[2].revents) & (POLLIN | POLLHUP | POLLERR))
			mu_pclient_dispatch(mu->pc);
		if (fds[3].revents & POLLIN) {
			uint64_t ticks;
			if (read(mu->error_timer, &ticks, sizeof(ticks)) > 0)
				mu_app_clear_error(&mu->app);
		}
		if (nhttp || timeout >= 0)
			mu_http_run(mu->http);
	}
	return 0;
}

/* ---- utan Wayland: rita till PPM och mät minnet ---- */

static int run_headless(struct musik *mu, const char *dump)
{
	int w = DEFAULT_W, h = DEFAULT_H;
	uint32_t *px = calloc((size_t)w * h, 4);
	if (!px || mu_ui_layout(&mu->ui, &mu->m, mu->font, w, h))
		return 1;
	mu->fb = (struct pk_fb){ px, w, h, w };
	mu_app_show(&mu->app);
	mu_ui_render(&mu->ui, &mu->fb);
	printf("RSS i vila: %ld kB\n", rss_kb());
	if (dump && pk_fb_write_ppm(&mu->fb, dump))
		fprintf(stderr, "pkmusik: kan inte skriva %s\n", dump);
	free(px);
	return 0;
}

/* pkspelare bredvid den här binären. */
static char *sibling(const char *name)
{
	char exe[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n <= 0)
		return NULL;
	exe[n] = 0;
	char *slash = strrchr(exe, '/'), *out;
	if (!slash)
		return NULL;
	*slash = 0;
	return asprintf(&out, "%s/%s", exe, name) < 0 ? NULL : out;
}

static void usage(void)
{
	fprintf(stderr, "användning: pkmusik [--font TTF] [--conf FIL]\n"
			"               [--socket SÖKVÄG ($XDG_RUNTIME_DIR/pkspelare)]\n"
			"               [--spelare PKSPELARE (bredvid pkmusik), \"\" = starta inte;\n"
			"                aldrig med pkspelare.socket eller spelare_start = nej]\n"
			"               [--ao alsa|null (till pkspelare om pkmusik startar den)]\n"
			"               [--headless [--dump FIL.ppm]]\n");
}

int main(int argc, char **argv)
{
	const char *font = DEFAULT_FONT, *conf = NULL, *ao = "alsa", *dump = NULL;
	const char *sock = NULL, *spelare = NULL;
	bool headless = false;
	static const struct option opts[] = {
		{ "font", required_argument, NULL, 'f' },   { "conf", required_argument, NULL, 'c' },
		{ "ao", required_argument, NULL, 'a' },     { "headless", no_argument, NULL, 'H' },
		{ "dump", required_argument, NULL, 'd' },   { "socket", required_argument, NULL, 's' },
		{ "spelare", required_argument, NULL, 'p' }, { "help", no_argument, NULL, 'h' },
		{ 0 },
	};
	for (int c; (c = getopt_long(argc, argv, "", opts, NULL)) != -1;) {
		switch (c) {
		case 'f': font = optarg; break;
		case 'c': conf = optarg; break;
		case 'a': ao = optarg; break;
		case 'H': headless = true; break;
		case 'd': dump = optarg; break;
		case 's': sock = optarg; break;
		case 'p': spelare = optarg; break;
		default: usage(); return c == 'h' ? 0 : 2;
		}
	}

	static struct musik mu;
	const char *home = getenv("HOME");
	char *conf_path = NULL;
	if (!conf && asprintf(&conf_path, "%s/.config/pekskal/musik.conf", home ? home : "") > 0)
		conf = conf_path;
	if (mu_conf_load(&mu.conf, conf, home)) {
		fprintf(stderr, "pkmusik: slut på minne\n");
		return 1;
	}
	free(conf_path);
	mu.font = pk_font_open(font);
	if (!mu.font)
		return 1;
	mu.m = (struct pk_metrics){ 800, 1280, PK_DEFAULT_W_MM, PK_DEFAULT_H_MM };
	mu.error_timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (!headless)
		mu.http = mu_http_new(on_fetched, &mu);
	struct mu_ops ops = { &mu, op_fetch, op_cancel, op_play, op_toggle, op_prev, op_next, op_seek };
	if (mu.error_timer < 0 || (!headless && !mu.http) || mu_app_init(&mu.app, &mu.conf, &mu.ui, ops)) {
		fprintf(stderr, "pkmusik: kan inte starta\n");
		return 1;
	}
	if (!headless) {
		char path[108];
		char *own = spelare ? NULL : sibling("pkspelare");
		const char *start = spelare ? (*spelare ? spelare : NULL) : own;
		/* Med pkspelare.socket startar systemd pkspelare: aldrig en egen bredvid. */
		bool unit = !sock && mu_unit_present(MU_UNIT_FILE, MU_UNIT_SOCK);
		if (unit) {
			sock = MU_UNIT_SOCK;
			start = NULL;
			fprintf(stderr, "pkmusik: pkspelare.socket finns: %s, startar ingen egen pkspelare\n", sock);
		} else if (mu.conf.no_spawn) {
			start = NULL;
		}
		if (!sock && mu_sock_path(path, sizeof(path)) == 0)
			sock = path;
		if (sock)
			mu.pc = mu_pclient_new(sock, start, ao, (struct mu_pclient_cb){ &mu, on_state, on_lost });
		free(own);
		if (!mu.pc) {
			fprintf(stderr, "pkmusik: ingen socket för pkspelare (XDG_RUNTIME_DIR)\n");
			return 1;
		}
	}

	int r = headless ? run_headless(&mu, dump) : run_wayland(&mu);

	mu_http_free(mu.http);
	mu_pclient_free(mu.pc);
	mu_app_finish(&mu.app);
	pk_font_close(mu.font);
	mu_conf_free(&mu.conf);
	if (mu.dpy)
		wl_display_disconnect(mu.dpy);
	return r;
}
