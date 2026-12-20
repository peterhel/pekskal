#include "wl_client.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <wayland-client.h>

#include "linux-dmabuf-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

struct tc {
	struct tc_state *st;
	struct wl_display *dpy;
	struct wl_registry *reg;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct xdg_wm_base *wm;
	struct wl_seat *seat;
	struct wl_output *out;
	struct wl_touch *touch;
	struct wl_pointer *ptr;
	struct wl_keyboard *kbd;
	int flags;
	struct {
		struct wl_surface *surf;
		struct xdg_surface *xsurf;
		struct xdg_toplevel *top;
	} win[TC_WINDOWS];
	int cur;
	struct wl_subcompositor *subcomp;
	struct wl_data_device_manager *ddm;
	struct zxdg_decoration_manager_v1 *decoman;
	struct xdg_activation_v1 *activation;
	struct wl_surface *sub_surf, *sub2_surf;
	struct wl_subsurface *sub, *sub2;
	struct wl_surface *psurf;
	struct xdg_surface *pxsurf;
	struct xdg_popup *popup;
	struct wl_buffer *last; /* senast ritade bufferten, NULL när den släppts */
	struct zwp_linux_dmabuf_v1 *dmabuf;
	struct tc_dmabuf pending; /* create: ritas när created kommer */
	struct zwp_text_input_manager_v3 *text_manager;
	struct zwp_text_input_v3 *text;
	struct wp_viewporter *viewporter;
	struct wp_viewport *viewport[TC_WINDOWS];
	/* tc_ring_*: buffertar som återanvänds, upptagna från attach tills release. */
	struct ring {
		struct tc *c;
		struct wl_buffer *b;
		uint32_t *px;
		bool busy;
	} ring[TC_RING];
	int ring_w, ring_h, ring_n;
};

static void nop() {}

/* ---- touch ---- */

static void touch_add(struct tc *c, int type, int id, wl_fixed_t x, wl_fixed_t y)
{
	struct tc_state *st = c->st;
	if (st->ntouch == TC_MAX_EV)
		return;
	st->touch[st->ntouch].type = type;
	st->touch[st->ntouch].id = id;
	st->touch[st->ntouch].x = wl_fixed_to_double(x);
	st->touch[st->ntouch].y = wl_fixed_to_double(y);
	st->ntouch++;
}

static void touch_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, struct wl_surface *s,
		       int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)t, (void)serial, (void)time, (void)s;
	touch_add(d, TC_DOWN, id, x, y);
}

static void touch_up(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id)
{
	(void)t, (void)serial, (void)time;
	touch_add(d, TC_UP, id, 0, 0);
}

static void touch_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	(void)t, (void)time;
	touch_add(d, TC_MOTION, id, x, y);
}

static void touch_frame(void *d, struct wl_touch *t)
{
	(void)t;
	touch_add(d, TC_FRAME, -1, 0, 0);
}

static void touch_cancel(void *d, struct wl_touch *t)
{
	(void)t;
	touch_add(d, TC_CANCEL, -1, 0, 0);
}

static const struct wl_touch_listener touch_listener = {
	.down = touch_down,
	.up = touch_up,
	.motion = touch_motion,
	.frame = touch_frame,
	.cancel = touch_cancel,
	.shape = nop,
	.orientation = nop,
};

/* ---- tangentbord ---- */

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
	(void)k;
	struct tc *c = d;
	c->st->keymap_size = size;
	char *m = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0)
							     : MAP_FAILED;
	if (m != MAP_FAILED) {
		c->st->keymap_ok = m[size - 1] == 0 && strstr(m, "xkb_keymap") && strstr(m, "aring") &&
				   strstr(m, "adiaeresis") && strstr(m, "odiaeresis");
		munmap(m, size);
	}
	close(fd);
}

static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys)
{
	(void)k, (void)serial, (void)s, (void)keys;
	struct tc *c = d;
	c->st->enters++;
}

static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
	(void)k, (void)serial, (void)s;
	((struct tc *)d)->st->leaves++;
}

static void kbd_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	(void)k, (void)serial, (void)time;
	struct tc_state *st = ((struct tc *)d)->st;
	if (st->nkey == TC_MAX_EV)
		return;
	st->key[st->nkey].key = key;
	st->key[st->nkey].pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
	st->key[st->nkey].mods = st->mods;
	st->nkey++;
}

static void kbd_modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat,
			  uint32_t lock, uint32_t group)
{
	(void)k, (void)serial, (void)lat, (void)lock, (void)group;
	((struct tc *)d)->st->mods = dep;
}

static const struct wl_keyboard_listener kbd_listener = {
	.keymap = kbd_keymap,
	.enter = kbd_enter,
	.leave = kbd_leave,
	.key = kbd_key,
	.modifiers = kbd_modifiers,
	.repeat_info = nop,
};

/* ---- pointer ---- */

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x,
		      wl_fixed_t y)
{
	(void)p, (void)serial, (void)s;
	touch_add(d, TC_P_ENTER, -1, x, y);
}

static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
	(void)p, (void)serial, (void)s;
	touch_add(d, TC_P_LEAVE, -1, 0, 0);
}

static void ptr_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	(void)p, (void)time;
	touch_add(d, TC_P_MOTION, -1, x, y);
}

static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button,
		       uint32_t state)
{
	(void)p, (void)serial, (void)time;
	/* BTN_LEFT: 0/1, BTN_RIGHT: 2/3 */
	touch_add(d, TC_P_BUTTON, button == 0x110 ? (int)state : button == 0x111 ? 2 + (int)state : -1, 0, 0);
}

static void ptr_frame(void *d, struct wl_pointer *p)
{
	(void)p;
	touch_add(d, TC_P_FRAME, -1, 0, 0);
}

static const struct wl_pointer_listener ptr_listener = {
	.enter = ptr_enter,
	.leave = ptr_leave,
	.motion = ptr_motion,
	.button = ptr_button,
	.axis = nop,
	.frame = ptr_frame,
	.axis_source = nop,
	.axis_stop = nop,
	.axis_discrete = nop,
};

/* ---- seat, output, xdg ---- */

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps)
{
	struct tc *c = d;
	c->st->seat_caps = caps;
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !c->ptr && (c->flags & TC_POINTER)) {
		c->ptr = wl_seat_get_pointer(seat);
		wl_pointer_add_listener(c->ptr, &ptr_listener, c);
	}
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !c->touch && !(c->flags & TC_NO_TOUCH)) {
		c->touch = wl_seat_get_touch(seat);
		wl_touch_add_listener(c->touch, &touch_listener, c);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !c->kbd) {
		c->kbd = wl_seat_get_keyboard(seat);
		wl_keyboard_add_listener(c->kbd, &kbd_listener, c);
	}
}

static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = nop };

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t w_mm, int32_t h_mm,
			 int32_t subpixel, const char *make, const char *model, int32_t transform)
{
	(void)o, (void)x, (void)y, (void)subpixel, (void)make, (void)model, (void)transform;
	struct tc *c = d;
	c->st->out_w_mm = w_mm;
	c->st->out_h_mm = h_mm;
}

static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh)
{
	(void)o, (void)flags, (void)refresh;
	struct tc *c = d;
	c->st->mode_w = w;
	c->st->mode_h = h;
}

static void out_done(void *d, struct wl_output *o)
{
	(void)o;
	((struct tc *)d)->st->out_done++;
}

static const struct wl_output_listener out_listener = {
	.geometry = out_geometry,
	.mode = out_mode,
	.done = out_done,
	.scale = nop,
	.name = nop,
	.description = nop,
};

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t serial)
{
	(void)d;
	xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

static void xsurf_configure(void *d, struct xdg_surface *x, uint32_t serial)
{
	struct tc *c = d;
	c->st->configures++;
	xdg_surface_ack_configure(x, serial);
}

static const struct xdg_surface_listener xsurf_listener = { .configure = xsurf_configure };

static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{
	(void)t;
	struct tc *c = d;
	c->st->cfg_w = w;
	c->st->cfg_h = h;
	c->st->activated = c->st->fullscreen = c->st->maximized = false;
	uint32_t *st;
	wl_array_for_each(st, states) {
		if (*st == XDG_TOPLEVEL_STATE_ACTIVATED)
			c->st->activated = true;
		if (*st == XDG_TOPLEVEL_STATE_FULLSCREEN)
			c->st->fullscreen = true;
		if (*st == XDG_TOPLEVEL_STATE_MAXIMIZED)
			c->st->maximized = true;
	}
}

static void top_close(void *d, struct xdg_toplevel *t)
{
	(void)t;
	((struct tc *)d)->st->closes++;
}

static const struct xdg_toplevel_listener top_listener = {
	.configure = top_configure,
	.close = top_close,
	.configure_bounds = nop,
	.wm_capabilities = nop,
};

/* ---- dmabuf ---- */

static void dmabuf_modifier(void *d, struct zwp_linux_dmabuf_v1 *dm, uint32_t format, uint32_t hi, uint32_t lo)
{
	(void)dm, (void)format;
	if (((uint64_t)hi << 32 | lo) == DRM_FORMAT_MOD_LINEAR)
		((struct tc *)d)->st->dmabuf_modifiers++;
}

static const struct zwp_linux_dmabuf_v1_listener dmabuf_listener = { .format = nop, .modifier = dmabuf_modifier };

static void fb_done(void *d, struct zwp_linux_dmabuf_feedback_v1 *fb)
{
	((struct tc *)d)->st->fb_done++;
	zwp_linux_dmabuf_feedback_v1_destroy(fb);
}

static void fb_table(void *d, struct zwp_linux_dmabuf_feedback_v1 *fb, int32_t fd, uint32_t size)
{
	(void)fb;
	struct tc_state *st = ((struct tc *)d)->st;
	const struct {
		uint32_t format, pad;
		uint64_t modifier;
	} *t = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	st->fb_table_linear = 0;
	st->fb_table_xrgb = false;
	if (t != MAP_FAILED) {
		for (uint32_t i = 0; i < size / sizeof(*t); i++) {
			st->fb_table_linear += t[i].modifier == DRM_FORMAT_MOD_LINEAR;
			st->fb_table_xrgb |= t[i].format == DRM_FORMAT_XRGB8888;
		}
		munmap((void *)t, size);
	}
	close(fd);
}

static void fb_main_device(void *d, struct zwp_linux_dmabuf_feedback_v1 *fb, struct wl_array *dev)
{
	(void)fb;
	dev_t v;
	if (dev->size == sizeof(v)) {
		memcpy(&v, dev->data, sizeof(v));
		((struct tc *)d)->st->fb_main_dev = v;
	}
}

static void fb_tranche_formats(void *d, struct zwp_linux_dmabuf_feedback_v1 *fb, struct wl_array *idx)
{
	(void)fb;
	((struct tc *)d)->st->fb_formats = idx->size / sizeof(uint16_t);
}

static const struct zwp_linux_dmabuf_feedback_v1_listener fb_listener = {
	.done = fb_done,
	.format_table = fb_table,
	.main_device = fb_main_device,
	.tranche_done = nop,
	.tranche_target_device = nop,
	.tranche_formats = fb_tranche_formats,
	.tranche_flags = nop,
};

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	struct tc *c = d;
	if (!strcmp(iface, wl_compositor_interface.name)) {
		c->comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	} else if (!strcmp(iface, wl_shm_interface.name)) {
		c->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		c->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 5);
		xdg_wm_base_add_listener(c->wm, &wm_listener, c);
	} else if (!strcmp(iface, wl_seat_interface.name)) {
		c->seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
		wl_seat_add_listener(c->seat, &seat_listener, c);
	} else if (!strcmp(iface, wl_subcompositor_interface.name)) {
		c->subcomp = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
		c->st->subcompositor = true;
	} else if (!strcmp(iface, wl_data_device_manager_interface.name)) {
		c->ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, 3);
		c->st->data_device_manager = version >= 3;
	} else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
		c->activation = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
		c->st->activation = true;
	} else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name)) {
		c->decoman = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
		c->st->decoration_manager = true;
	} else if (!strcmp(iface, zwp_linux_dmabuf_v1_interface.name)) {
		int v = c->flags & TC_DMABUF_V3 ? 3 : 4;
		c->st->dmabuf_version = (int)version < v ? (int)version : v;
		c->dmabuf = wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, c->st->dmabuf_version);
		zwp_linux_dmabuf_v1_add_listener(c->dmabuf, &dmabuf_listener, c);
	} else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name)) {
		c->text_manager = wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
		c->st->text_manager = true;
	} else if (!strcmp(iface, wp_viewporter_interface.name)) {
		c->viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
		c->st->viewporter = true;
	} else if (!strcmp(iface, wl_output_interface.name)) {
		c->out = wl_registry_bind(r, name, &wl_output_interface, 3);
		wl_output_add_listener(c->out, &out_listener, c);
	}
	c->st->globals = c->comp && c->shm && c->wm && c->seat && c->out;
}

static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = nop };

/* ---- buffertar ---- */

static void buf_release(void *d, struct wl_buffer *b)
{
	struct tc *c = d;
	c->st->releases++;
	if (c->last == b)
		c->last = NULL;
	wl_buffer_destroy(b);
}

static const struct wl_buffer_listener buf_listener = { .release = buf_release };

static void frame_done(void *d, struct wl_callback *cb, uint32_t t)
{
	(void)t;
	struct tc *c = d;
	c->st->frames_done++;
	wl_callback_destroy(cb);
}

static const struct wl_callback_listener frame_listener = { .done = frame_done };

void tc_recommit(struct tc *c)
{
	struct wl_surface *surf = c->win[c->cur].surf;
	if (!c->last)
		abort();
	wl_surface_attach(surf, c->last, 0, 0);
	wl_surface_damage_buffer(surf, 0, 0, 1, 1);
	wl_surface_commit(surf);
}

void tc_draw(struct tc *c, int w, int h, uint32_t argb, int x, int y, int dw, int dh)
{
	int stride = w * 4, size = stride * h;
	int fd = memfd_create("tc-buf", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size))
		abort();
	uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (px == MAP_FAILED)
		abort();
	for (int i = 0; i < w * h; i++)
		px[i] = argb;
	munmap(px, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(c->shm, fd, size);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(b, &buf_listener, c);
	c->last = b;
	struct wl_surface *surf = c->win[c->cur].surf;
	wl_surface_attach(surf, b, 0, 0);
	wl_surface_damage_buffer(surf, x, y, dw, dh);
	wl_callback_add_listener(wl_surface_frame(surf), &frame_listener, c);
	wl_surface_commit(surf);
}

void tc_select(struct tc *c, int win)
{
	c->cur = win;
}

void tc_make_toplevel(struct tc *c)
{
	struct wl_surface *surf = c->win[c->cur].surf = wl_compositor_create_surface(c->comp);
	struct xdg_surface *xsurf = c->win[c->cur].xsurf = xdg_wm_base_get_xdg_surface(c->wm, surf);
	xdg_surface_add_listener(xsurf, &xsurf_listener, c);
	struct xdg_toplevel *top = c->win[c->cur].top = xdg_surface_get_toplevel(xsurf);
	xdg_toplevel_add_listener(top, &top_listener, c);
	xdg_toplevel_set_title(top, "test");
	if (c->cur)
		xdg_toplevel_set_parent(top, c->win[0].top);
	wl_surface_commit(surf);
}

void tc_set_title(struct tc *c, const char *title)
{
	xdg_toplevel_set_title(c->win[c->cur].top, title);
}

void tc_set_app_id(struct tc *c, const char *app_id)
{
	xdg_toplevel_set_app_id(c->win[c->cur].top, app_id);
}

void tc_fullscreen(struct tc *c, bool on)
{
	if (on)
		xdg_toplevel_set_fullscreen(c->win[c->cur].top, c->out);
	else
		xdg_toplevel_unset_fullscreen(c->win[c->cur].top);
}

void tc_frame_request(struct tc *c)
{
	wl_callback_add_listener(wl_surface_frame(c->win[c->cur].surf), &frame_listener, c);
}

void tc_frame_commit(struct tc *c)
{
	tc_frame_request(c);
	wl_surface_commit(c->win[c->cur].surf);
}

void tc_attach_null(struct tc *c)
{
	wl_surface_attach(c->win[c->cur].surf, NULL, 0, 0);
	wl_surface_commit(c->win[c->cur].surf);
}

void tc_destroy_window(struct tc *c)
{
	xdg_toplevel_destroy(c->win[c->cur].top);
	xdg_surface_destroy(c->win[c->cur].xsurf);
	wl_surface_destroy(c->win[c->cur].surf);
	memset(&c->win[c->cur], 0, sizeof(c->win[c->cur]));
}

void tc_destroy_xdg_surface_only(struct tc *c)
{
	xdg_surface_destroy(c->win[c->cur].xsurf);
	c->win[c->cur].xsurf = NULL;
}

static void popup_configure(void *d, struct xdg_popup *p, int32_t x, int32_t y, int32_t w, int32_t h)
{
	(void)p, (void)x, (void)y, (void)w, (void)h;
	((struct tc *)d)->st->popup_configures++;
}

static void popup_done(void *d, struct xdg_popup *p)
{
	(void)p;
	struct tc_state *st = ((struct tc *)d)->st;
	if (!st->popup_configures)
		st->popup_done_first = true;
	st->popup_done++;
}

static const struct xdg_popup_listener popup_listener = {
	.configure = popup_configure,
	.popup_done = popup_done,
	.repositioned = nop,
};

void tc_make_popup(struct tc *c)
{
	struct xdg_positioner *pos = xdg_wm_base_create_positioner(c->wm);
	xdg_positioner_set_size(pos, 100, 50);
	xdg_positioner_set_anchor_rect(pos, 0, 0, 10, 10);
	c->psurf = wl_compositor_create_surface(c->comp);
	c->pxsurf = xdg_wm_base_get_xdg_surface(c->wm, c->psurf);
	xdg_surface_add_listener(c->pxsurf, &xsurf_listener, c);
	c->popup = xdg_surface_get_popup(c->pxsurf, c->win[c->cur].xsurf, pos);
	xdg_popup_add_listener(c->popup, &popup_listener, c);
	xdg_positioner_destroy(pos);
	wl_surface_commit(c->psurf);
}

static struct tc *setup(struct wl_display *dpy, struct tc_state *st, int flags)
{
	struct tc *c = calloc(1, sizeof(*c));
	c->flags = flags;
	memset(st, 0, sizeof(*st));
	c->st = st;
	c->dpy = dpy;
	if (!c->dpy) {
		free(c);
		return NULL;
	}
	c->reg = wl_display_get_registry(c->dpy);
	wl_registry_add_listener(c->reg, &reg_listener, c);
	return c;
}

void tc_commit(struct tc *c)
{
	wl_surface_commit(c->win[c->cur].surf);
}

static void deco_configure(void *d, struct zxdg_toplevel_decoration_v1 *deco, uint32_t mode)
{
	(void)deco;
	((struct tc *)d)->st->deco_mode = mode;
}

static const struct zxdg_toplevel_decoration_v1_listener deco_listener = { .configure = deco_configure };

void tc_decorate_mode(struct tc *c, bool set_mode)
{
	struct zxdg_toplevel_decoration_v1 *deco =
		zxdg_decoration_manager_v1_get_toplevel_decoration(c->decoman, c->win[c->cur].top);
	zxdg_toplevel_decoration_v1_add_listener(deco, &deco_listener, c);
	if (set_mode)
		zxdg_toplevel_decoration_v1_set_mode(deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

void tc_decorate(struct tc *c)
{
	tc_decorate_mode(c, true);
}

static void token_done(void *d, struct xdg_activation_token_v1 *t, const char *token)
{
	struct tc *c = d;
	snprintf(c->st->token, sizeof(c->st->token), "%s", token);
	c->st->tokens++;
	xdg_activation_token_v1_destroy(t);
}

static const struct xdg_activation_token_v1_listener token_listener = { .done = token_done };

void tc_get_token(struct tc *c, bool twice)
{
	struct xdg_activation_token_v1 *t = xdg_activation_v1_get_activation_token(c->activation);
	xdg_activation_token_v1_add_listener(t, &token_listener, c);
	xdg_activation_token_v1_set_serial(t, 1, c->seat);
	xdg_activation_token_v1_set_app_id(t, "test");
	if (c->win[c->cur].surf)
		xdg_activation_token_v1_set_surface(t, c->win[c->cur].surf);
	xdg_activation_token_v1_commit(t);
	if (twice)
		xdg_activation_token_v1_commit(t);
}

void tc_activate(struct tc *c, const char *token)
{
	xdg_activation_v1_activate(c->activation, token, c->win[c->cur].surf);
}

static void text_enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s)
{
	(void)t, (void)s;
	((struct tc *)d)->st->text_enters++;
}

static void text_leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s)
{
	(void)t, (void)s;
	((struct tc *)d)->st->text_leaves++;
}

static const struct zwp_text_input_v3_listener text_listener = {
	.enter = text_enter,
	.leave = text_leave,
	.preedit_string = nop,
	.commit_string = nop,
	.delete_surrounding_text = nop,
	.done = nop,
};

void tc_text_input(struct tc *c)
{
	c->text = zwp_text_input_manager_v3_get_text_input(c->text_manager, c->seat);
	zwp_text_input_v3_add_listener(c->text, &text_listener, c);
}

void tc_text_enable(struct tc *c, uint32_t purpose)
{
	zwp_text_input_v3_enable(c->text);
	zwp_text_input_v3_set_content_type(c->text, 0, purpose);
	zwp_text_input_v3_set_cursor_rectangle(c->text, 0, 0, 10, 10);
	zwp_text_input_v3_commit(c->text);
}

void tc_text_disable(struct tc *c)
{
	zwp_text_input_v3_disable(c->text);
	zwp_text_input_v3_commit(c->text);
}

void tc_use_clipboard(struct tc *c)
{
	struct wl_data_device *dev = wl_data_device_manager_get_data_device(c->ddm, c->seat);
	struct wl_data_source *src = wl_data_device_manager_create_data_source(c->ddm);
	wl_data_source_offer(src, "text/plain;charset=utf-8");
	wl_data_device_set_selection(dev, src, 0);
	wl_data_source_destroy(src);
	wl_data_device_release(dev);
}

void tc_sub_create(struct tc *c)
{
	c->sub_surf = wl_compositor_create_surface(c->comp);
	c->sub = wl_subcompositor_get_subsurface(c->subcomp, c->sub_surf, c->win[c->cur].surf);
	wl_subsurface_set_desync(c->sub);
}

void tc_sub_position(struct tc *c, int x, int y)
{
	wl_subsurface_set_position(c->sub, x, y);
}

void tc_sub_draw_part(struct tc *c, int w, int h, uint32_t argb, int x, int y, int dw, int dh)
{
	struct wl_surface *save = c->win[c->cur].surf;
	c->win[c->cur].surf = c->sub_surf;
	tc_draw(c, w, h, argb, x, y, dw, dh);
	c->win[c->cur].surf = save;
}

void tc_sub_draw(struct tc *c, int w, int h, uint32_t argb)
{
	tc_sub_draw_part(c, w, h, argb, 0, 0, w, h);
}

void tc_sub_place(struct tc *c, bool above_parent)
{
	if (above_parent)
		wl_subsurface_place_above(c->sub, c->win[c->cur].surf);
	else
		wl_subsurface_place_below(c->sub, c->win[c->cur].surf);
}

void tc_sub_attach_null(struct tc *c)
{
	wl_surface_attach(c->sub_surf, NULL, 0, 0);
	wl_surface_commit(c->sub_surf);
}

void tc_sub2_create(struct tc *c, int x, int y, int w, int h, uint32_t argb)
{
	c->sub2_surf = wl_compositor_create_surface(c->comp);
	c->sub2 = wl_subcompositor_get_subsurface(c->subcomp, c->sub2_surf, c->sub_surf);
	wl_subsurface_set_position(c->sub2, x, y);
	struct wl_surface *save = c->win[c->cur].surf;
	c->win[c->cur].surf = c->sub2_surf;
	tc_draw(c, w, h, argb, 0, 0, w, h);
	c->win[c->cur].surf = save;
}

void tc_sub_get_xdg_surface(struct tc *c)
{
	xdg_wm_base_get_xdg_surface(c->wm, c->sub_surf);
}

void tc_sub_destroy(struct tc *c)
{
	wl_subsurface_destroy(c->sub);
	wl_surface_destroy(c->sub_surf);
	c->sub = NULL;
	c->sub_surf = NULL;
}

struct tc *tc_connect(const char *socket, struct tc_state *st)
{
	return setup(wl_display_connect(socket), st, 0);
}

struct tc *tc_connect_fd(int fd, struct tc_state *st)
{
	return setup(wl_display_connect_to_fd(fd), st, 0);
}

struct tc *tc_connect_fd_flags(int fd, struct tc_state *st, int flags)
{
	return setup(wl_display_connect_to_fd(fd), st, flags);
}

void tc_disconnect(struct tc *c)
{
	wl_display_disconnect(c->dpy);
	free(c);
}

void tc_flush(struct tc *c)
{
	wl_display_flush(c->dpy);
}

int tc_read(struct tc *c)
{
	while (wl_display_prepare_read(c->dpy))
		if (wl_display_dispatch_pending(c->dpy) < 0)
			return -1;
	struct pollfd p = { wl_display_get_fd(c->dpy), POLLIN, 0 };
	if (poll(&p, 1, 0) > 0) {
		if (wl_display_read_events(c->dpy) < 0)
			return -1;
	} else {
		wl_display_cancel_read(c->dpy);
	}
	return wl_display_dispatch_pending(c->dpy) < 0 ? -1 : 0;
}

int tc_error(struct tc *c)
{
	return wl_display_get_error(c->dpy);
}

void tc_dmabuf_feedback(struct tc *c, bool surface)
{
	struct zwp_linux_dmabuf_feedback_v1 *fb =
		surface ? zwp_linux_dmabuf_v1_get_surface_feedback(c->dmabuf, c->win[c->cur].surf)
			: zwp_linux_dmabuf_v1_get_default_feedback(c->dmabuf);
	zwp_linux_dmabuf_feedback_v1_add_listener(fb, &fb_listener, c);
}

static void dmabuf_attach(struct tc *c, struct wl_buffer *b, const struct tc_dmabuf *d)
{
	wl_buffer_add_listener(b, &buf_listener, c);
	c->last = b;
	struct wl_surface *surf = d->sub ? c->sub_surf : c->win[c->cur].surf;
	wl_surface_attach(surf, b, 0, 0);
	if (d->dw)
		wl_surface_damage_buffer(surf, d->dx, d->dy, d->dw, d->dh);
	else
		wl_surface_damage_buffer(surf, 0, 0, d->w, d->h);
	wl_callback_add_listener(wl_surface_frame(surf), &frame_listener, c);
	wl_surface_commit(surf);
}

static void params_created(void *d, struct zwp_linux_buffer_params_v1 *p, struct wl_buffer *b)
{
	struct tc *c = d;
	c->st->dmabuf_created++;
	zwp_linux_buffer_params_v1_destroy(p);
	dmabuf_attach(c, b, &c->pending);
}

static void params_failed(void *d, struct zwp_linux_buffer_params_v1 *p)
{
	((struct tc *)d)->st->dmabuf_failed++;
	zwp_linux_buffer_params_v1_destroy(p);
}

static const struct zwp_linux_buffer_params_v1_listener params_listener = {
	.created = params_created,
	.failed = params_failed,
};

void tc_dmabuf_draw(struct tc *c, const struct tc_dmabuf *d)
{
	long stride = d->stride ? d->stride : (long)d->w * 4;
	long need = d->offset + stride * d->h, size = d->size ? d->size : need;
	int fd = memfd_create("tc-dmabuf", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size))
		abort();
	uint8_t *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED)
		abort();
	for (int y = 0; y < d->h; y++)
		for (int x = 0; x < d->w; x++)
			if (d->offset + y * stride + (x + 1) * 4 <= size)
				memcpy(m + d->offset + y * stride + x * 4, &d->argb, 4); /* stride kan vara udda */
	munmap(m, size);
	struct zwp_linux_buffer_params_v1 *p = zwp_linux_dmabuf_v1_create_params(c->dmabuf);
	zwp_linux_buffer_params_v1_add(p, fd, d->plane, d->offset, stride, d->modifier >> 32,
				       d->modifier & 0xffffffff);
	if (d->extra_plane)
		zwp_linux_buffer_params_v1_add(p, fd, d->extra_plane - 1, d->offset, stride, d->modifier >> 32,
					       d->modifier & 0xffffffff);
	close(fd);
	uint32_t format = d->format ? d->format : DRM_FORMAT_XRGB8888;
	if (d->immed) {
		struct wl_buffer *b = zwp_linux_buffer_params_v1_create_immed(p, d->w, d->h, format, d->flags);
		zwp_linux_buffer_params_v1_destroy(p);
		dmabuf_attach(c, b, d);
	} else {
		c->pending = *d;
		zwp_linux_buffer_params_v1_add_listener(p, &params_listener, c);
		zwp_linux_buffer_params_v1_create(p, d->w, d->h, format, d->flags);
	}
}

static void ring_release(void *d, struct wl_buffer *b)
{
	(void)b;
	struct ring *r = d;
	r->c->st->releases++;
	r->busy = false;
}

static const struct wl_buffer_listener ring_listener = { .release = ring_release };

int tc_ring_create(struct tc *c, int w, int h)
{
	size_t size = (size_t)w * h * 4;
	for (int i = 0; i < TC_RING; i++) {
		struct ring *r = &c->ring[i];
		int fd = memfd_create("tc-ring", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, size))
			return -1;
		r->px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (r->px == MAP_FAILED)
			return -1;
		struct zwp_linux_buffer_params_v1 *p = zwp_linux_dmabuf_v1_create_params(c->dmabuf);
		zwp_linux_buffer_params_v1_add(p, fd, 0, 0, w * 4, 0, 0);
		close(fd);
		r->b = zwp_linux_buffer_params_v1_create_immed(p, w, h, DRM_FORMAT_XRGB8888, 0);
		zwp_linux_buffer_params_v1_destroy(p);
		r->c = c;
		wl_buffer_add_listener(r->b, &ring_listener, r);
	}
	c->ring_w = w;
	c->ring_h = h;
	return 0;
}

uint32_t *tc_ring_next(struct tc *c)
{
	for (int k = 0; k < TC_RING; k++) {
		struct ring *r = &c->ring[(c->ring_n + k) % TC_RING];
		if (!r->busy) {
			c->ring_n = (int)(r - c->ring);
			return r->px;
		}
	}
	return NULL;
}

void tc_ring_commit(struct tc *c, int dx, int dy, int dw, int dh)
{
	struct ring *r = &c->ring[c->ring_n];
	struct wl_surface *surf = c->win[c->cur].surf;
	r->busy = true;
	c->ring_n = (c->ring_n + 1) % TC_RING;
	wl_surface_attach(surf, r->b, 0, 0);
	wl_surface_damage_buffer(surf, dx, dy, dw, dh);
	wl_callback_add_listener(wl_surface_frame(surf), &frame_listener, c);
	wl_surface_commit(surf);
}

int tc_ring_busy(struct tc *c)
{
	int n = 0;
	for (int i = 0; i < TC_RING; i++)
		n += c->ring[i].busy;
	return n;
}

uint32_t tc_protocol_error(struct tc *c, const char **iface)
{
	const struct wl_interface *i = NULL;
	uint32_t id;
	uint32_t code = wl_display_get_protocol_error(c->dpy, &i, &id);
	*iface = i ? i->name : NULL;
	return code;
}

void tc_viewport(struct tc *c, double sx, double sy, double sw, double sh, int dw, int dh)
{
	struct wp_viewport **v = &c->viewport[c->cur];
	if (!*v)
		*v = wp_viewporter_get_viewport(c->viewporter, c->win[c->cur].surf);
	wp_viewport_set_source(*v, wl_fixed_from_double(sx), wl_fixed_from_double(sy), wl_fixed_from_double(sw),
			       wl_fixed_from_double(sh));
	wp_viewport_set_destination(*v, dw, dh);
}

void tc_viewport_destroy(struct tc *c)
{
	if (c->viewport[c->cur])
		wp_viewport_destroy(c->viewport[c->cur]);
	c->viewport[c->cur] = NULL;
}

void tc_viewport_twice(struct tc *c)
{
	wp_viewporter_get_viewport(c->viewporter, c->win[c->cur].surf);
	wp_viewporter_get_viewport(c->viewporter, c->win[c->cur].surf);
}

void tc_draw_pattern(struct tc *c, int w, int h, uint32_t base, int x, int y, int dw, int dh, bool surface_damage)
{
	int stride = w * 4, size = stride * h;
	int fd = memfd_create("tc-pat", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size))
		abort();
	uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (px == MAP_FAILED)
		abort();
	for (int j = 0; j < h; j++)
		for (int i = 0; i < w; i++)
			px[j * w + i] = 0xff000000 | TC_PATTERN(base, i, j);
	munmap(px, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(c->shm, fd, size);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(b, &buf_listener, c);
	c->last = b;
	struct wl_surface *surf = c->win[c->cur].surf;
	wl_surface_attach(surf, b, 0, 0);
	if (surface_damage)
		wl_surface_damage(surf, x, y, dw, dh);
	else
		wl_surface_damage_buffer(surf, x, y, dw, dh);
	wl_callback_add_listener(wl_surface_frame(surf), &frame_listener, c);
	wl_surface_commit(surf);
}
