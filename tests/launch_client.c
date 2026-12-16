/*
 * Appen som test_wl startar via app-rutan (pk_app_set_command). Skriver det den ärvde till
 * argv[1] (uid, öppna fd:er, signalmask, WAYLAND_SOCKET, XDG_RUNTIME_DIR), ansluter via
 * WAYLAND_SOCKET, visar ett enfärgat fönster i den storlek configure säger och avslutar vid
 * första tangenttryck.
 */
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>

#include "xdg-shell-client-protocol.h"

#define COLOR 0xff2468ac

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static int cfg_w, cfg_h, configured, quit;

static void nop() {}

static void report(const char *path)
{
	FILE *f = fopen(path, "w");
	if (!f)
		exit(2);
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
	fclose(f);
}

static void key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	(void)d, (void)k, (void)serial, (void)time, (void)key;
	if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
		quit = 1;
}

static void keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
	(void)d, (void)k, (void)format, (void)size;
	close(fd);
}

static const struct wl_keyboard_listener kbd_l = {
	.keymap = keymap, .enter = nop, .leave = nop, .key = key, .modifiers = nop, .repeat_info = nop,
};

static void caps(void *d, struct wl_seat *s, uint32_t c)
{
	(void)d;
	if (c & WL_SEAT_CAPABILITY_KEYBOARD)
		wl_keyboard_add_listener(wl_seat_get_keyboard(s), &kbd_l, NULL);
}

static const struct wl_seat_listener seat_l = { .capabilities = caps, .name = nop };

static void ping(void *d, struct xdg_wm_base *w, uint32_t serial)
{
	(void)d;
	xdg_wm_base_pong(w, serial);
}

static const struct xdg_wm_base_listener wm_l = { .ping = ping };

static void xsurf_cfg(void *d, struct xdg_surface *x, uint32_t serial)
{
	(void)d;
	xdg_surface_ack_configure(x, serial);
	configured = 1;
}

static const struct xdg_surface_listener xsurf_l = { .configure = xsurf_cfg };

static void top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st)
{
	(void)d, (void)t, (void)st;
	cfg_w = w;
	cfg_h = h;
}

static const struct xdg_toplevel_listener top_l = {
	.configure = top_cfg, .close = nop, .configure_bounds = nop, .wm_capabilities = nop,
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
	} else if (!strcmp(iface, wl_seat_interface.name)) {
		seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
		wl_seat_add_listener(seat, &seat_l, NULL);
	}
}

static const struct wl_registry_listener reg_l = { .global = global, .global_remove = nop };

int main(int argc, char **argv)
{
	if (argc > 1)
		report(argv[1]);
	struct wl_display *dpy = wl_display_connect(NULL); /* WAYLAND_SOCKET */
	if (!dpy)
		return 3;
	wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL);
	wl_display_roundtrip(dpy);
	if (!comp || !shm || !wm)
		return 4;
	struct wl_surface *surf = wl_compositor_create_surface(comp);
	struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
	xdg_surface_add_listener(xs, &xsurf_l, NULL);
	xdg_toplevel_add_listener(xdg_surface_get_toplevel(xs), &top_l, NULL);
	wl_surface_commit(surf);
	while (!configured && wl_display_dispatch(dpy) >= 0)
		;
	int w = cfg_w > 0 ? cfg_w : 100, h = cfg_h > 0 ? cfg_h : 100, size = w * h * 4;
	int fd = memfd_create("launch-client", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size))
		return 5;
	uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	for (int i = 0; i < w * h; i++)
		px[i] = COLOR;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	wl_surface_attach(surf, wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888), 0, 0);
	wl_surface_damage_buffer(surf, 0, 0, w, h);
	wl_surface_commit(surf);
	while (!quit && wl_display_dispatch(dpy) >= 0)
		;
	wl_display_disconnect(dpy);
	return quit ? 0 : 6;
}
