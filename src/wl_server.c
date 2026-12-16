#include "wl_server.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-server.h>

#include "timelog.h"
#include "wl_keymap.h"
#include "xdg-shell-server-protocol.h"

#define COMPOSITOR_VERSION 4
#define OUTPUT_VERSION 3
#define SEAT_VERSION 5
#define WM_BASE_VERSION 5

/* En wl_surface. Bara den som är wl->top (har xdg_toplevel) visas. */
struct surf {
	struct pk_wl *wl;
	struct wl_resource *res, *xdg, *top;
	/* Väntande tillstånd till nästa commit. */
	bool attached; /* attach har kommit (buffer kan vara NULL) */
	struct wl_resource *buffer;
	struct wl_listener buffer_destroy;
	struct pk_damage damage; /* i buffertkoordinater (skala 1, ingen transform) */
	struct wl_list frames;   /* wl_callback */
	/* Aktuellt. */
	bool configured, mapped;
	int buf_w, buf_h;
};

struct pk_wl {
	struct wl_display *dpy;
	struct wl_event_loop *el;
	struct pk_comp *comp;
	struct pk_display *disp;
	int w_mm, h_mm;
	char socket[64];
	struct wl_client *client; /* den enda */
	struct wl_listener client_created, client_destroy;
	struct surf *top;
	struct wl_list keyboards, touches;
	/* Frame-callbacks: next skickas vid nästa flip, later vid flippen därefter. */
	struct wl_list frames_next, frames_later;
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned i klienten */
	int keymap_fd;
	size_t keymap_len;
	pk_wl_map_cb map_cb;
	void *map_data;
	pk_wl_commit_cb commit_cb;
	void *commit_data;
};

static uint32_t now_ms(void)
{
	return (uint32_t)(pk_now_us() / 1000);
}

static void destroy_res(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	wl_resource_destroy(r);
}

static void unlink_res(struct wl_resource *r)
{
	wl_list_remove(wl_resource_get_link(r));
}

/* Objekt vi bara låtsas ha (region, positioner, popup, pekare, toplevel-önskemål): allt ignoreras
 * utom destroy/release. */
static int inert_dispatch(const void *impl, void *target, uint32_t opcode, const struct wl_message *msg,
			  union wl_argument *args)
{
	(void)impl;
	(void)opcode;
	(void)args;
	if (!strcmp(msg->name, "destroy") || !strcmp(msg->name, "release"))
		wl_resource_destroy(target);
	return 0;
}

static struct wl_resource *create_inert(struct wl_client *c, const struct wl_interface *iface, int version,
					uint32_t id, wl_resource_destroy_func_t destroy, void *data)
{
	struct wl_resource *r = wl_resource_create(c, iface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return NULL;
	}
	wl_resource_set_dispatcher(r, inert_dispatch, NULL, data, destroy);
	return r;
}

/* ---- fokus, karta, configure ---- */

static void send_enter(struct pk_wl *wl, struct wl_resource *kbd)
{
	struct wl_array keys;
	wl_array_init(&keys);
	wl_keyboard_send_enter(kbd, wl_display_next_serial(wl->dpy), wl->top->res, &keys);
	wl_keyboard_send_modifiers(kbd, wl_display_next_serial(wl->dpy), 0, 0, 0, 0);
	wl_array_release(&keys);
}

static void set_mapped(struct pk_wl *wl, struct surf *s, bool mapped)
{
	if (s->mapped == mapped)
		return;
	s->mapped = mapped;
	if (!mapped) {
		struct pk_fb *fb = pk_surface_fb(wl->comp, PK_SURF_APP);
		struct pk_rect all = { 0, 0, fb->w, fb->h };
		pk_fb_fill(fb, all, 0);
		pk_surface_damage(wl->comp, PK_SURF_APP, all);
	}
	if (wl->map_cb)
		wl->map_cb(wl->map_data, mapped);
}

/* Toplevel försvinner. surface_alive: wl_surface finns kvar, så leave kan skickas. */
static void drop_top(struct pk_wl *wl, bool surface_alive)
{
	struct surf *s = wl->top;
	if (!s)
		return;
	struct wl_resource *r;
	if (surface_alive)
		wl_resource_for_each(r, &wl->keyboards)
			wl_keyboard_send_leave(r, wl_display_next_serial(wl->dpy), s->res);
	bool any = false;
	for (int i = 0; i < PK_TOUCH_SLOTS; i++) {
		any |= wl->owned[i];
		wl->owned[i] = false;
	}
	if (any)
		wl_resource_for_each(r, &wl->touches)
			wl_touch_send_cancel(r);
	set_mapped(wl, s, false);
	wl->top = NULL;
}

static void set_top(struct pk_wl *wl, struct surf *s)
{
	drop_top(wl, true);
	wl->top = s;
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->keyboards)
		send_enter(wl, r);
}

static void send_configure(struct pk_wl *wl, struct surf *s)
{
	struct pk_fb *fb = pk_surface_fb(wl->comp, PK_SURF_APP);
	if (wl_resource_get_version(s->top) >= XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION)
		xdg_toplevel_send_configure_bounds(s->top, fb->w, fb->h);
	/* Maximerad: klienten ska ta exakt den här storleken och strunta i skuggor. */
	struct wl_array states;
	wl_array_init(&states);
	uint32_t *st = wl_array_add(&states, 2 * sizeof(*st));
	if (st) {
		st[0] = XDG_TOPLEVEL_STATE_MAXIMIZED;
		st[1] = XDG_TOPLEVEL_STATE_ACTIVATED;
	}
	xdg_toplevel_send_configure(s->top, fb->w, fb->h, &states);
	wl_array_release(&states);
	xdg_surface_send_configure(s->xdg, wl_display_next_serial(wl->dpy));
}

/* ---- wl_surface ---- */

static void clear_buffer(struct surf *s)
{
	if (s->buffer)
		wl_list_remove(&s->buffer_destroy.link);
	s->buffer = NULL;
}

static void on_buffer_destroy(struct wl_listener *l, void *data)
{
	(void)data;
	struct surf *s = wl_container_of(l, s, buffer_destroy);
	wl_list_remove(&s->buffer_destroy.link);
	s->buffer = NULL;
}

static void surface_attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *buffer, int32_t x,
			   int32_t y)
{
	(void)c;
	(void)x;
	(void)y;
	struct surf *s = wl_resource_get_user_data(r);
	clear_buffer(s);
	s->attached = true;
	s->buffer = buffer;
	if (buffer) {
		s->buffer_destroy.notify = on_buffer_destroy;
		wl_resource_add_destroy_listener(buffer, &s->buffer_destroy);
	}
}

/* Klienter skadar gärna (0, 0, INT32_MAX, INT32_MAX): klipp innan rektangelräkningen. */
static int clampi(int64_t v)
{
	return v < 0 ? 0 : v > 1 << 15 ? 1 << 15 : (int)v;
}

static void surface_damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w,
			   int32_t h)
{
	(void)c;
	struct surf *s = wl_resource_get_user_data(r);
	if (w <= 0 || h <= 0)
		return;
	int x0 = clampi(x), y0 = clampi(y);
	int x1 = clampi((int64_t)x + w), y1 = clampi((int64_t)y + h);
	pk_damage_add(&s->damage, (struct pk_rect){ x0, y0, x1 - x0, y1 - y0 });
}

static void callback_destroyed(struct wl_resource *r)
{
	unlink_res(r);
}

static void surface_frame(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct surf *s = wl_resource_get_user_data(r);
	struct wl_resource *cb = wl_resource_create(c, &wl_callback_interface, 1, id);
	if (!cb) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(cb, NULL, NULL, callback_destroyed);
	wl_list_insert(s->frames.prev, wl_resource_get_link(cb));
}

static void surface_set_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *region)
{
	(void)c;
	(void)r;
	(void)region;
}

static void surface_set_int(struct wl_client *c, struct wl_resource *r, int32_t v)
{
	(void)c;
	(void)r;
	(void)v;
}

/* Kopiera de skadade delarna av klientens buffert till appytan. false vid protokollfel. */
static bool copy_buffer(struct pk_wl *wl, struct surf *s, struct wl_resource *buffer)
{
	struct wl_shm_buffer *shm = wl_shm_buffer_get(buffer);
	if (!shm) {
		wl_client_post_implementation_error(wl_resource_get_client(buffer),
						    "pekskal tar bara wl_shm-buffertar");
		return false;
	}
	/* wl_shm annonserar bara ARGB8888/XRGB8888; alfa ignoreras, allt ritas som XRGB. */
	int bw = wl_shm_buffer_get_width(shm), bh = wl_shm_buffer_get_height(shm);
	int32_t stride = wl_shm_buffer_get_stride(shm);
	if (stride % 4 || stride / 4 < bw) {
		wl_resource_post_error(s->res, WL_SURFACE_ERROR_INVALID_SIZE,
				       "stride %d för bredd %d", stride, bw);
		return false;
	}
	struct pk_fb *fb = pk_surface_fb(wl->comp, PK_SURF_APP);
	struct pk_rect clip = { 0, 0, bw < fb->w ? bw : fb->w, bh < fb->h ? bh : fb->h };
	struct pk_damage d = s->damage;
	/* Ny storlek eller första bilden: allt är nytt oavsett vad klienten skadade. */
	if (!d.n || !s->mapped || bw != s->buf_w || bh != s->buf_h) {
		d.n = 0;
		pk_damage_add(&d, (struct pk_rect){ 0, 0, fb->w, fb->h });
	}
	s->buf_w = bw;
	s->buf_h = bh;

	wl_shm_buffer_begin_access(shm);
	struct pk_fb src = { wl_shm_buffer_get_data(shm), bw, bh, stride / 4 };
	for (int i = 0; i < d.n; i++) {
		struct pk_rect r = d.r[i];
		/* Det klienten inte täcker blir svart. */
		struct pk_rect in = pk_rect_intersect(r, clip);
		if (!pk_rect_contains(clip, r))
			pk_fb_fill(fb, r, 0);
		if (!pk_rect_empty(in))
			pk_fb_blit(fb, in.x, in.y, &src, in);
		pk_surface_damage(wl->comp, PK_SURF_APP, r);
	}
	wl_shm_buffer_end_access(shm);
	return true;
}

static void surface_commit(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	struct surf *s = wl_resource_get_user_data(r);
	struct pk_wl *wl = s->wl;

	/* Det som committas nu kommer med i den flip som begärs härnäst. Är en flip redan på
	 * väg syns det först i flippen efter den. */
	struct wl_list *dst = pk_display_flip_pending(wl->disp) ? &wl->frames_later : &wl->frames_next;
	wl_list_insert_list(dst->prev, &s->frames);
	wl_list_init(&s->frames);

	if (s->top && !s->configured) {
		/* Första commit utan buffert: svara med configure. */
		s->configured = true;
		send_configure(wl, s);
	}
	if (s->attached) {
		struct wl_resource *b = s->buffer;
		clear_buffer(s);
		s->attached = false;
		if (s == wl->top) {
			if (!b)
				set_mapped(wl, s, false);
			else if (copy_buffer(wl, s, b)) {
				set_mapped(wl, s, true);
				if (wl->commit_cb)
					wl->commit_cb(wl->commit_data, pk_now_us());
			}
		}
		/* Pixlarna är kopierade: klienten får bufferten tillbaka direkt. */
		if (b)
			wl_buffer_send_release(b);
	}
	s->damage.n = 0;
}

static const struct wl_surface_interface surface_impl = {
	.destroy = destroy_res,
	.attach = surface_attach,
	.damage = surface_damage,
	.frame = surface_frame,
	.set_opaque_region = surface_set_region,
	.set_input_region = surface_set_region,
	.commit = surface_commit,
	.set_buffer_transform = surface_set_int,
	.set_buffer_scale = surface_set_int,
	.damage_buffer = surface_damage,
};

static void surface_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s->wl->top == s)
		drop_top(s->wl, false);
	if (s->xdg)
		wl_resource_set_user_data(s->xdg, NULL);
	if (s->top)
		wl_resource_set_user_data(s->top, NULL);
	clear_buffer(s);
	/* Ej committade callbacks skickas aldrig; släpp dem ur listan som försvinner. */
	struct wl_resource *cb, *tmp;
	wl_resource_for_each_safe(cb, tmp, &s->frames)
	{
		unlink_res(cb);
		wl_list_init(wl_resource_get_link(cb));
	}
	free(s);
}

/* ---- wl_compositor ---- */

static void compositor_create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct surf *s = calloc(1, sizeof(*s));
	struct wl_resource *res = s ? wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id)
				    : NULL;
	if (!res) {
		free(s);
		wl_client_post_no_memory(c);
		return;
	}
	s->wl = wl_resource_get_user_data(r);
	s->res = res;
	wl_list_init(&s->frames);
	wl_resource_set_implementation(res, &surface_impl, s, surface_destroyed);
}

static void compositor_create_region(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	create_inert(c, &wl_region_interface, wl_resource_get_version(r), id, NULL, NULL);
}

static const struct wl_compositor_interface compositor_impl = {
	.create_surface = compositor_create_surface,
	.create_region = compositor_create_region,
};

static void bind_compositor(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &wl_compositor_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &compositor_impl, data, NULL);
}

/* ---- wl_output ---- */

static void bind_output(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct pk_wl *wl = data;
	struct wl_resource *r = create_inert(c, &wl_output_interface, version, id, NULL, NULL);
	if (!r)
		return;
	struct pk_fb *fb = pk_display_back(wl->disp);
	wl_output_send_geometry(r, 0, 0, wl->w_mm, wl->h_mm, WL_OUTPUT_SUBPIXEL_UNKNOWN, "pekskal", "panel",
				WL_OUTPUT_TRANSFORM_NORMAL);
	wl_output_send_mode(r, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, fb->w, fb->h, 60000);
	if (version >= WL_OUTPUT_SCALE_SINCE_VERSION)
		wl_output_send_scale(r, 1);
	if (version >= WL_OUTPUT_DONE_SINCE_VERSION)
		wl_output_send_done(r);
}

/* ---- wl_seat ---- */

static void seat_get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	/* Ingen pekare, men objektet måste finnas. */
	create_inert(c, &wl_pointer_interface, wl_resource_get_version(r), id, NULL, NULL);
}

static void seat_get_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct pk_wl *wl = wl_resource_get_user_data(r);
	struct wl_resource *k = create_inert(c, &wl_keyboard_interface, wl_resource_get_version(r), id,
					     unlink_res, wl);
	if (!k)
		return;
	wl_list_insert(&wl->keyboards, wl_resource_get_link(k));
	wl_keyboard_send_keymap(k, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, wl->keymap_fd, wl->keymap_len);
	if (wl_resource_get_version(k) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
		wl_keyboard_send_repeat_info(k, 0, 0); /* ingen upprepning i version 1 */
	if (wl->top)
		send_enter(wl, k);
}

static void seat_get_touch(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct pk_wl *wl = wl_resource_get_user_data(r);
	struct wl_resource *t = create_inert(c, &wl_touch_interface, wl_resource_get_version(r), id,
					     unlink_res, wl);
	if (t)
		wl_list_insert(&wl->touches, wl_resource_get_link(t));
}

static const struct wl_seat_interface seat_impl = {
	.get_pointer = seat_get_pointer,
	.get_keyboard = seat_get_keyboard,
	.get_touch = seat_get_touch,
	.release = destroy_res,
};

static void bind_seat(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &wl_seat_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &seat_impl, data, NULL);
	wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_TOUCH);
	if (version >= WL_SEAT_NAME_SINCE_VERSION)
		wl_seat_send_name(r, "seat0");
}

/* ---- xdg_shell ---- */

static void toplevel_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (!s)
		return;
	s->top = NULL;
	s->configured = false;
	if (s->wl->top == s)
		drop_top(s->wl, true);
}

static void xdg_surface_get_toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s && s->top) {
		wl_resource_post_error(r, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "har redan en roll");
		return;
	}
	/* Alla önskemål (titel, storlek, fullskärm …) ignoreras: storleken är appytans. */
	struct wl_resource *t = create_inert(c, &xdg_toplevel_interface, wl_resource_get_version(r), id,
					     toplevel_destroyed, s);
	if (!t || !s)
		return;
	s->top = t;
	s->configured = false;
	if (wl_resource_get_version(t) >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION) {
		struct wl_array caps;
		wl_array_init(&caps);
		xdg_toplevel_send_wm_capabilities(t, &caps);
		wl_array_release(&caps);
	}
	/* Senaste toplevel vinner appytan. */
	set_top(s->wl, s);
}

static void xdg_surface_get_popup(struct wl_client *c, struct wl_resource *r, uint32_t id,
				  struct wl_resource *parent, struct wl_resource *positioner)
{
	(void)parent;
	(void)positioner;
	/* Inga popuper i version 1: stäng den direkt. */
	struct wl_resource *p = create_inert(c, &xdg_popup_interface, wl_resource_get_version(r), id, NULL, NULL);
	if (p)
		xdg_popup_send_popup_done(p);
}

static void xdg_surface_set_window_geometry(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y,
					    int32_t w, int32_t h)
{
	(void)c;
	(void)r;
	(void)x;
	(void)y;
	(void)w;
	(void)h;
}

static void xdg_surface_ack_configure(struct wl_client *c, struct wl_resource *r, uint32_t serial)
{
	(void)c;
	(void)r;
	(void)serial;
}

static const struct xdg_surface_interface xdg_surface_impl = {
	.destroy = destroy_res,
	.get_toplevel = xdg_surface_get_toplevel,
	.get_popup = xdg_surface_get_popup,
	.set_window_geometry = xdg_surface_set_window_geometry,
	.ack_configure = xdg_surface_ack_configure,
};

static void xdg_surface_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s)
		s->xdg = NULL;
}

static void wm_create_positioner(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	create_inert(c, &xdg_positioner_interface, wl_resource_get_version(r), id, NULL, NULL);
}

static void wm_get_xdg_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surface)
{
	struct surf *s = wl_resource_get_user_data(surface);
	if (s->xdg) {
		wl_resource_post_error(r, XDG_WM_BASE_ERROR_ROLE, "ytan har redan en xdg_surface");
		return;
	}
	struct wl_resource *x = wl_resource_create(c, &xdg_surface_interface, wl_resource_get_version(r), id);
	if (!x) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(x, &xdg_surface_impl, s, xdg_surface_destroyed);
	s->xdg = x;
}

static void wm_pong(struct wl_client *c, struct wl_resource *r, uint32_t serial)
{
	(void)c;
	(void)r;
	(void)serial;
}

static const struct xdg_wm_base_interface wm_base_impl = {
	.destroy = destroy_res,
	.create_positioner = wm_create_positioner,
	.get_xdg_surface = wm_get_xdg_surface,
	.pong = wm_pong,
};

static void bind_wm_base(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &xdg_wm_base_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &wm_base_impl, data, NULL);
}

/* ---- klienter ---- */

static void on_client_destroy(struct wl_listener *l, void *data)
{
	(void)data;
	struct pk_wl *wl = wl_container_of(l, wl, client_destroy);
	wl_list_remove(&l->link);
	wl->client = NULL;
}

static void on_client_created(struct wl_listener *l, void *data)
{
	struct pk_wl *wl = wl_container_of(l, wl, client_created);
	struct wl_client *c = data;
	if (wl->client) {
		wl_client_post_implementation_error(c, "pekskal tar bara en klient åt gången");
		return;
	}
	wl->client = c;
	wl->client_destroy.notify = on_client_destroy;
	wl_client_add_destroy_listener(c, &wl->client_destroy);
}

/* En bortvisad klient ska inte ens se några globaler. */
static bool global_filter(const struct wl_client *c, const struct wl_global *g, void *data)
{
	(void)g;
	struct pk_wl *wl = data;
	return c == wl->client;
}

static int make_keymap(struct pk_wl *wl)
{
	char *s = pk_keymap_string(&wl->keymap_len);
	if (!s)
		return -1;
	int fd = memfd_create("pekskal-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	size_t off = 0;
	while (fd >= 0 && off < wl->keymap_len) {
		ssize_t n = write(fd, s + off, wl->keymap_len - off);
		if (n <= 0) {
			close(fd);
			fd = -1;
		} else {
			off += n;
		}
	}
	free(s);
	if (fd < 0)
		return -1;
	/* Samma fd till alla tangentbord: förseglad så att ingen kan ändra den. */
	fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
	wl->keymap_fd = fd;
	return 0;
}

struct pk_wl *pk_wl_create(struct pk_comp *comp, struct pk_display *disp, int w_mm, int h_mm)
{
	struct pk_wl *wl = calloc(1, sizeof(*wl));
	if (!wl)
		return NULL;
	wl->comp = comp;
	wl->disp = disp;
	wl->w_mm = w_mm;
	wl->h_mm = h_mm;
	wl->keymap_fd = -1;
	wl_list_init(&wl->keyboards);
	wl_list_init(&wl->touches);
	wl_list_init(&wl->frames_next);
	wl_list_init(&wl->frames_later);
	if (make_keymap(wl)) {
		fprintf(stderr, "pekskal: kunde inte skapa tangentbordskartan\n");
		goto fail;
	}
	wl->dpy = wl_display_create();
	if (!wl->dpy)
		goto fail;
	wl->el = wl_display_get_event_loop(wl->dpy);
	if (wl_display_init_shm(wl->dpy) ||
	    !wl_global_create(wl->dpy, &wl_compositor_interface, COMPOSITOR_VERSION, wl, bind_compositor) ||
	    !wl_global_create(wl->dpy, &wl_output_interface, OUTPUT_VERSION, wl, bind_output) ||
	    !wl_global_create(wl->dpy, &wl_seat_interface, SEAT_VERSION, wl, bind_seat) ||
	    !wl_global_create(wl->dpy, &xdg_wm_base_interface, WM_BASE_VERSION, wl, bind_wm_base))
		goto fail;
	wl->client_created.notify = on_client_created;
	wl_display_add_client_created_listener(wl->dpy, &wl->client_created);
	wl_display_set_global_filter(wl->dpy, global_filter, wl);
	return wl;
fail:
	pk_wl_destroy(wl);
	return NULL;
}

void pk_wl_destroy(struct pk_wl *wl)
{
	if (!wl)
		return;
	if (wl->dpy) {
		wl_display_destroy_clients(wl->dpy);
		wl_display_destroy(wl->dpy);
	}
	if (wl->keymap_fd >= 0)
		close(wl->keymap_fd);
	free(wl);
}

int pk_wl_listen(struct pk_wl *wl, const char *socket)
{
	const char *name = socket;
	if (socket ? wl_display_add_socket(wl->dpy, socket) : !(name = wl_display_add_socket_auto(wl->dpy)))
		return -1;
	snprintf(wl->socket, sizeof(wl->socket), "%s", name);
	return 0;
}

int pk_wl_add_client_fd(struct pk_wl *wl, int fd)
{
	if (!wl_client_create(wl->dpy, fd)) {
		close(fd);
		return -1;
	}
	return 0;
}

const char *pk_wl_socket(const struct pk_wl *wl) { return wl->socket; }
int pk_wl_fd(const struct pk_wl *wl) { return wl_event_loop_get_fd(wl->el); }
bool pk_wl_mapped(const struct pk_wl *wl) { return wl->top && wl->top->mapped; }

void pk_wl_set_map_cb(struct pk_wl *wl, pk_wl_map_cb cb, void *data)
{
	wl->map_cb = cb;
	wl->map_data = data;
}

void pk_wl_set_commit_cb(struct pk_wl *wl, pk_wl_commit_cb cb, void *data)
{
	wl->commit_cb = cb;
	wl->commit_data = data;
}

void pk_wl_dispatch(struct pk_wl *wl)
{
	wl_event_loop_dispatch(wl->el, 0);
}

void pk_wl_flush(struct pk_wl *wl)
{
	wl_display_flush_clients(wl->dpy);
}

void pk_wl_flip_done(struct pk_wl *wl, uint64_t t_us)
{
	struct wl_resource *cb, *tmp;
	wl_resource_for_each_safe(cb, tmp, &wl->frames_next)
	{
		wl_callback_send_done(cb, (uint32_t)(t_us / 1000));
		wl_resource_destroy(cb);
	}
	wl_list_insert_list(&wl->frames_next, &wl->frames_later);
	wl_list_init(&wl->frames_later);
}

void pk_wl_configure(struct pk_wl *wl)
{
	if (wl->top && wl->top->configured)
		send_configure(wl, wl->top);
}

bool pk_wl_touch(struct pk_wl *wl, const struct pk_touch_event *ev)
{
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return false;
	struct surf *s = wl->top;
	const struct pk_surface *app = &wl->comp->surf[PK_SURF_APP], *kbd = &wl->comp->surf[PK_SURF_KBD];
	if (ev->type == PK_TOUCH_DOWN) {
		struct pk_rect pt = { ev->x, ev->y, 1, 1 };
		if (!s || !s->mapped || !app->visible || !pk_rect_contains(app->rect, pt) ||
		    (kbd->visible && pk_rect_contains(kbd->rect, pt)))
			return false;
		wl->owned[ev->slot] = true;
	} else if (!wl->owned[ev->slot]) {
		return false;
	}
	uint32_t t = (uint32_t)(ev->t_us / 1000);
	wl_fixed_t x = wl_fixed_from_int(ev->x - app->rect.x), y = wl_fixed_from_int(ev->y - app->rect.y);
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->touches)
	{
		switch (ev->type) {
		case PK_TOUCH_DOWN:
			wl_touch_send_down(r, wl_display_next_serial(wl->dpy), t, s->res, ev->slot, x, y);
			break;
		case PK_TOUCH_MOTION: wl_touch_send_motion(r, t, ev->slot, x, y); break;
		case PK_TOUCH_UP: wl_touch_send_up(r, wl_display_next_serial(wl->dpy), t, ev->slot); break;
		}
		wl_touch_send_frame(r);
	}
	if (ev->type == PK_TOUCH_UP)
		wl->owned[ev->slot] = false;
	return true;
}

int pk_wl_send_keysym(struct pk_wl *wl, uint32_t keysym)
{
	uint32_t code, mods;
	if (!wl->top || !pk_keymap_lookup(keysym, &code, &mods))
		return -1;
	uint32_t t = now_ms();
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->keyboards)
	{
		if (mods)
			wl_keyboard_send_modifiers(r, wl_display_next_serial(wl->dpy), mods, 0, 0, 0);
		wl_keyboard_send_key(r, wl_display_next_serial(wl->dpy), t, code, WL_KEYBOARD_KEY_STATE_PRESSED);
		wl_keyboard_send_key(r, wl_display_next_serial(wl->dpy), t, code, WL_KEYBOARD_KEY_STATE_RELEASED);
		if (mods)
			wl_keyboard_send_modifiers(r, wl_display_next_serial(wl->dpy), 0, 0, 0, 0);
	}
	return 0;
}

int pk_wl_send_utf8(struct pk_wl *wl, const char *utf8)
{
	int ret = wl->top ? 0 : -1;
	for (uint32_t cp; wl->top && (cp = pk_utf8_next(&utf8));)
		if (pk_wl_send_keysym(wl, pk_keysym_from_cp(cp)))
			ret = -1;
	return ret;
}
