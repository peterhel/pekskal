/*
 * Appen som test_wl startar via app-rutorna. Skriver det den ärvde till RAPPORT (uid, öppna
 * fd:er, signalmask, WAYLAND_SOCKET, XDG_RUNTIME_DIR, nice, ioprio, XDG_ACTIVATION_TOKEN,
 * DESKTOP_STARTUP_ID), ansluter via WAYLAND_SOCKET och visar ett
 * enfärgat fönster i den storlek configure säger; ritar om vid varje configure. Lägger sedan
 * till en rad i RAPPORT per händelse: enter, leave, key (och 'keycode K mods M'), close,
 * 'touch X Y' (wl_touch down), 'configure B H', 'caps C' (wl_seat.capabilities). Argument efter
 * RAPPORT hamnar i den som 'arg ARG', ett per rad (länken från pk_app_open).
 *
 *   launch_client [-c RRGGBB] [-m] [-i] [-t] [-e] [-r] [-a] [RAPPORT [ARG …]]
 *   -c  färgen (2468ac)
 *   -m  ett vitt hörn, 8x8, uppe till vänster i bilden (syns om bilden visas vriden)
 *   -i  strunta i close och tangenter (annars avslutar båda)
 *   -t  strunta i SIGTERM
 *   -e  vid tangent: ett protokollfel (klienten kopplas bort) och sedan vänta, levande
 *   -r  en ny buffert i den nya storleken när configure ändrar den (annars samma buffert igen)
 *   -a  som GTK: efter första bilden xdg_activation_v1.activate med XDG_ACTIVATION_TOKEN
 */
#include <dirent.h>
#include <linux/ioprio.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <wayland-client.h>

#include "xdg-activation-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct xdg_activation_v1 *act;
static struct wl_surface *surf;
static struct wl_buffer *buf;
static struct xdg_surface *xs;
static struct wl_display *dpy;
static int cfg_w, cfg_h, configured, quit, ignore, fail, mark, resize, activate, buf_w, buf_h;
static uint32_t mods; /* wl_keyboard.modifiers: depressed */
static uint32_t color = 0xff2468ac;
static FILE *rep;

static void nop() {}

static void event(const char *what)
{
	if (rep) {
		fprintf(rep, "%s\n", what);
		fflush(rep);
	}
}

static void report(void)
{
	FILE *f = rep;
	fprintf(f, "uid=%u\n", (unsigned)getuid());
	fprintf(f, "fds=");
	DIR *d = opendir("/proc/self/fd");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (e->d_name[0] == '.' || atoi(e->d_name) == dirfd(d) || atoi(e->d_name) == fileno(f))
			continue;
		fprintf(f, " %s", e->d_name);
	}
	if (d)
		closedir(d);
	fprintf(f, "\n");
	sigset_t m;
	sigprocmask(SIG_SETMASK, NULL, &m);
	int blocked = 0;
	for (int s = 1; s < 32; s++)
		blocked += sigismember(&m, s) == 1;
	fprintf(f, "blocked=%d\n", blocked);
	fprintf(f, "wayland_socket=%s\n", getenv("WAYLAND_SOCKET") ? getenv("WAYLAND_SOCKET") : "");
	fprintf(f, "xdg_runtime_dir=%s\n", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "");
	fprintf(f, "activation_token=%s\n", getenv("XDG_ACTIVATION_TOKEN") ? getenv("XDG_ACTIVATION_TOKEN") : "");
	fprintf(f, "startup_id=%s\n", getenv("DESKTOP_STARTUP_ID") ? getenv("DESKTOP_STARTUP_ID") : "");
	fprintf(f, "nice=%d\n", getpriority(PRIO_PROCESS, 0));
	fprintf(f, "ioprio=%ld\n", syscall(SYS_ioprio_get, IOPRIO_WHO_PROCESS, 0));
	uint32_t attr[14] = { 0 }; /* struct sched_attr: util_min är fält 12 (av 32-bitarsorden) */
	if (!syscall(SYS_sched_getattr, 0, attr, sizeof(attr), 0))
		fprintf(f, "uclamp_min=%u\n", attr[12]);
	fflush(f);
}

static void key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	(void)d, (void)k, (void)serial, (void)time;
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED)
		return;
	event("key");
	char line[64];
	snprintf(line, sizeof(line), "keycode %u mods %u", key, mods);
	event(line);
	if (fail) {
		/* Som en GL-app vars buffert servern inte tar: bortkopplad, men processen lever. */
		xdg_surface_destroy(xs);
		wl_display_flush(dpy);
		for (;;)
			pause();
	}
	if (!ignore)
		quit = 1;
}

static void keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
	(void)d, (void)k, (void)format, (void)size;
	close(fd);
}

static void enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys)
{
	(void)d, (void)k, (void)serial, (void)s, (void)keys;
	event("enter");
}

static void leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
	(void)d, (void)k, (void)serial, (void)s;
	event("leave");
}

static void modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock,
		      uint32_t group)
{
	(void)d, (void)k, (void)serial, (void)lat, (void)lock, (void)group;
	mods = dep;
}

static const struct wl_keyboard_listener kbd_l = {
	.keymap = keymap, .enter = enter, .leave = leave, .key = key, .modifiers = modifiers, .repeat_info = nop,
};

static void touch_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, struct wl_surface *s, int32_t id,
		       wl_fixed_t x, wl_fixed_t y)
{
	(void)d, (void)t, (void)serial, (void)time, (void)s, (void)id;
	char line[64];
	snprintf(line, sizeof(line), "touch %d %d", wl_fixed_to_int(x), wl_fixed_to_int(y));
	event(line);
}

static const struct wl_touch_listener touch_l = {
	.down = touch_down, .up = nop, .motion = nop, .frame = nop, .cancel = nop, .shape = nop, .orientation = nop,
};

static void caps(void *d, struct wl_seat *s, uint32_t c)
{
	(void)d;
	static int kbd, touch; /* capabilities kan komma igen (musläge): ett av varje */
	char line[32];
	snprintf(line, sizeof(line), "caps %u", c);
	event(line);
	if ((c & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) {
		kbd = 1;
		wl_keyboard_add_listener(wl_seat_get_keyboard(s), &kbd_l, NULL);
	}
	if ((c & WL_SEAT_CAPABILITY_TOUCH) && !touch) {
		touch = 1;
		wl_touch_add_listener(wl_seat_get_touch(s), &touch_l, NULL);
	}
}

static const struct wl_seat_listener seat_l = { .capabilities = caps, .name = nop };

static void ping(void *d, struct xdg_wm_base *w, uint32_t serial)
{
	(void)d;
	xdg_wm_base_pong(w, serial);
}

static const struct xdg_wm_base_listener wm_l = { .ping = ping };

/* En ny buffert w x h i färgen (med det vita hörnet). -1 vid fel. */
static int make_buffer(int w, int h)
{
	int size = w * h * 4;
	int fd = memfd_create("launch-client", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size))
		return -1;
	uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (px == MAP_FAILED)
		return -1;
	for (int i = 0; i < w * h; i++)
		px[i] = mark && i % w < 8 && i / w < 8 ? 0xffffffff : color;
	munmap(px, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	if (buf)
		wl_buffer_destroy(buf);
	buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	buf_w = w;
	buf_h = h;
	return 0;
}

/* Hela bilden igen (samma buffert, eller med -r en ny i ny storlek), som en riktig klient gör efter configure. */
static void redraw(void)
{
	if (resize && cfg_w > 0 && cfg_h > 0 && (cfg_w != buf_w || cfg_h != buf_h))
		make_buffer(cfg_w, cfg_h);
	wl_surface_attach(surf, buf, 0, 0);
	wl_surface_damage_buffer(surf, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(surf);
}

static void xsurf_cfg(void *d, struct xdg_surface *x, uint32_t serial)
{
	(void)d;
	xdg_surface_ack_configure(x, serial);
	configured = 1;
	if (buf)
		redraw();
}

static const struct xdg_surface_listener xsurf_l = { .configure = xsurf_cfg };

static void top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st)
{
	(void)d, (void)t, (void)st;
	cfg_w = w;
	cfg_h = h;
	char line[64];
	snprintf(line, sizeof(line), "configure %d %d", w, h);
	event(line);
}

static void top_close(void *d, struct xdg_toplevel *t)
{
	(void)d, (void)t;
	event("close");
	if (!ignore)
		quit = 1;
}

static const struct xdg_toplevel_listener top_l = {
	.configure = top_cfg, .close = top_close, .configure_bounds = nop, .wm_capabilities = nop,
};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v)
{
	(void)d, (void)v;
	if (!strcmp(iface, wl_compositor_interface.name))
		comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name))
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm, &wm_l, NULL);
	} else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
		act = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
	} else if (!strcmp(iface, wl_seat_interface.name)) {
		seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
		wl_seat_add_listener(seat, &seat_l, NULL);
	}
}

static const struct wl_registry_listener reg_l = { .global = global, .global_remove = nop };

int main(int argc, char **argv)
{
	for (int o; (o = getopt(argc, argv, "c:mitera")) != -1;) {
		switch (o) {
		case 'c': color = 0xff000000 | (uint32_t)strtoul(optarg, NULL, 16); break;
		case 'm': mark = 1; break;
		case 'i': ignore = 1; break;
		case 't': signal(SIGTERM, SIG_IGN); break;
		case 'e': fail = 1; break;
		case 'r': resize = 1; break;
		case 'a': activate = 1; break;
		default: return 2;
		}
	}
	if (optind < argc) {
		rep = fopen(argv[optind], "w");
		if (!rep)
			return 2;
		report();
		for (int i = optind + 1; i < argc; i++)
			fprintf(rep, "arg %s\n", argv[i]);
		fflush(rep);
	}
	dpy = wl_display_connect(NULL); /* WAYLAND_SOCKET */
	if (!dpy)
		return 3;
	wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL);
	wl_display_roundtrip(dpy);
	if (!comp || !shm || !wm)
		return 4;
	surf = wl_compositor_create_surface(comp);
	xs = xdg_wm_base_get_xdg_surface(wm, surf);
	xdg_surface_add_listener(xs, &xsurf_l, NULL);
	xdg_toplevel_add_listener(xdg_surface_get_toplevel(xs), &top_l, NULL);
	wl_surface_commit(surf);
	while (!configured && wl_display_dispatch(dpy) >= 0)
		;
	if (make_buffer(cfg_w > 0 ? cfg_w : 100, cfg_h > 0 ? cfg_h : 100))
		return 5;
	redraw();
	const char *token = getenv("XDG_ACTIVATION_TOKEN");
	if (activate && act && token) {
		xdg_activation_v1_activate(act, token, surf);
		unsetenv("XDG_ACTIVATION_TOKEN");
		event("activate");
	}
	while (!quit && wl_display_dispatch(dpy) >= 0)
		;
	wl_display_disconnect(dpy);
	return quit ? 0 : 6;
}
