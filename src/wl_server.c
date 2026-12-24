#include "wl_server.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <unistd.h>

#include <linux/input-event-codes.h>
#include <wayland-server.h>

#include "timelog.h"
#include "wl_dmabuf.h"
#include "wl_keymap.h"
#include "xdg-activation-v1-server-protocol.h"
#include "xdg-decoration-unstable-v1-server-protocol.h"
#include "xdg-shell-server-protocol.h"
#include "text-input-unstable-v3-server-protocol.h"
#include "viewporter-server-protocol.h"

#define COMPOSITOR_VERSION 4
#define OUTPUT_VERSION 3
#define SEAT_VERSION 5
#define WM_BASE_VERSION 5
#define DDM_VERSION 3

/*
 * En klient. Dess toplevels ligger i toplevels, senast aktiv först; den aktiva (top) är den som
 * visas när klienten är den visade (wl->shown). Bara den visade klienten ritas i appytan och får
 * tangenter och pek.
 */
struct cl {
	struct pk_wl *wl;
	struct wl_client *client;
	struct wl_listener destroy;
	struct wl_list link;     /* i wl->clients */
	struct wl_list surfaces; /* struct surf.clink */
	struct surf *top;
	struct wl_list toplevels; /* struct surf.link */
	bool mapped;              /* senast rapporterat till map_cb */
	int cfg_w, cfg_h;         /* senaste configure-storlek, 0 = ingen skickad */
	int out_w, out_h;         /* senaste wl_output-mode till klienten, 0 = inget skickat */
	uint8_t mouse;            /* enum pk_mouse (pk_wl_set_mouse): ingen wl_touch, pek blir mus */
	int lift_mm;              /* PK_MOUSE_HOVER: pekaren så här högt ovanför fingret */
	int gain;                 /* PK_MOUSE_PAD: faktorn i tiondelar */
	int scale;                /* klientens koordinater gånger scale är appytans (pk_wl_set_scale) */
	bool dying;               /* rivs: skicka inget, städa bara */
	char title[PK_WL_TITLE_MAX], app_id[PK_WL_TITLE_MAX]; /* senaste från någon toplevel, "" = ingen */
	uint32_t ping;            /* serien i en xdg_wm_base.ping utan pong, 0 = ingen (pk_wl_ping) */
};

/*
 * En wl_surface. Den visade klientens ytor har en egen kopia av sin senaste bild (px), och
 * appytan ritas ihop ur den aktiva toplevelns träd: undre underytor, ytan själv, övre underytor.
 * En dold klients ytor behåller kopian från när de visades, så att en klient som står still syns
 * direkt igen. Committar den medan den är dold släpps kopian, och bara en referens till den senaste
 * bufferten (held) sparas och kopieras när klienten visas igen. Kopian släpps när ytan försvinner.
 */
struct surf {
	struct pk_wl *wl;
	struct cl *cl;
	struct wl_list clink; /* i cl->surfaces */
	struct wl_resource *res, *xdg, *top, *popup, *sub, *deco;
	struct wl_list link; /* i cl->toplevels medan top finns, annars tom */
	/* Underyta: förälder, plats i dess listor, position (ny position gäller från förälderns commit). */
	struct surf *parent;
	struct wl_list below, above; /* barnen, nedifrån och upp */
	struct wl_list sublink;      /* i förälderns below eller above */
	int x, y, pend_x, pend_y;
	bool pend_pos;
	/* Väntande tillstånd till nästa commit. */
	bool attached; /* attach har kommit (buffer kan vara NULL) */
	struct wl_resource *buffer;
	struct wl_listener buffer_destroy;
	struct pk_damage damage; /* i buffertkoordinater (skala 1, ingen transform) */
	/* wp_viewport: källan i bufferten (w = 0: hela) och målet, ytans storlek (w = 0: källans).
	 * Väntande tills commit. */
	struct wl_resource *viewport;
	struct pk_rect vp_src, pend_vp_src;
	int vp_w, vp_h, pend_vp_w, pend_vp_h;
	bool pend_vp;
	struct wl_list frames;   /* wl_callback */
	/* Aktuellt. */
	bool configured;
	bool fullscreen; /* xdg_toplevel.set_fullscreen (och inte unset_fullscreen sedan) */
	bool has_content; /* har en bild (en buffert har committats och inte tagits bort med NULL) */
	struct pk_fb px;  /* ytans bild, XRGB; px.px NULL = ingen (dold klient som committat sedan) */
	/* Det av px som visas (viewportens källa, annars hela) och ytans storlek, som det skalas till
	 * (viewportens mål, annars källans). Allt utom px själv räknas i ytans koordinater. */
	struct pk_rect src;
	struct pk_fb view;
	int w, h;
	struct wl_resource *held; /* dold klient: senaste bufferten, inte släppt */
	struct wl_listener held_destroy;
};

struct pk_wl {
	struct wl_display *dpy;
	struct wl_event_loop *el;
	struct pk_comp *comp;
	struct pk_display *disp;
	int w_mm, h_mm;
	char socket[64];
	struct wl_listener client_created;
	struct wl_list clients; /* struct cl.link */
	struct cl *shown;       /* den som ritas i appytan, NULL = ingen */
	struct wl_list keyboards, touches, pointers, outputs, seats; /* alla klienters */
	struct wl_list text_inputs; /* struct ti.link */
	struct wl_list wm_bases;    /* xdg_wm_base, alla klienters (pk_wl_ping) */
	/* Frame-callbacks: next skickas vid nästa flip, later vid flippen därefter. */
	struct wl_list frames_next, frames_later;
	/* Blir det ingen flip skickas next ändå, högst en gång per FRAME_MS. */
	struct wl_event_source *frame_timer;
	bool timer_armed;
	uint64_t last_frame_us;
	/* Dolda klienters callbacks: högst en gång per HIDDEN_FRAME_MS. */
	struct wl_list frames_hidden;
	struct wl_event_source *hidden_timer;
	bool hidden_armed;
	bool asleep; /* skärmen är av: alla callbacks som för dolda */
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned i den visade klienten */
	/* Klient utan wl_touch men med wl_pointer: ett finger i taget blir pekaren på ptr_surf (NULL
	 * om ytan försvunnit under trycket). -1 = inget. I PK_MOUSE_HOVER är ptr_surf kvar när
	 * fingret lyfts: pekaren står kvar där (enter utan leave). */
	int ptr_slot;
	struct surf *ptr_surf;
	bool ptr_left; /* vänster knapp nere hos klienten */
	/* Musläge (enum pk_mouse, som när fingret gick ned): var och när fingret gick ned (skärm),
	 * har det rört sig, har högerklicket gått; ptr_lift: lift_mm i bildpunkter. ptr_gain:
	 * PK_MOUSE_PAD:s faktor, ptr_hx, ptr_hy: där pekaren stod när fingret gick ned (dit ett tryck
	 * klickar), ptr_placed: pekaren har ett läge att stå kvar på. */
	uint8_t ptr_mode;
	bool ptr_moved, ptr_right, ptr_placed;
	int ptr_x0, ptr_y0, ptr_lift, ptr_gain;
	uint64_t ptr_t0;
	wl_fixed_t ptr_hx, ptr_hy;
	/* PK_MOUSE_HOVER med ett finger: var och när det senast rörde sig PK_WL_TAP_SLOP_MM (där det
	 * gick ned från början), och längsta avståndet från där det gick ned i kvadrat. */
	int ptr_ax, ptr_ay;
	uint64_t ptr_at;
	int64_t ptr_far2;
	/* Ett klick som pågår (click_step): steg 0 inget, 1 motion skickad, 2 knappen nere; knappen;
	 * pekaren har flyttats under tiden; leave väntar på klicket. */
	uint8_t click_stage;
	uint32_t click_btn;
	bool click_moved, click_leave;
	struct wl_event_source *click_timer;
	FILE *mouse_log; /* pk_wl_set_mouse_log */
	/* PK_MOUSE_HOVER med två fingrar: det andra (-1 = inget) och var det gick ned, att det har
	 * varit två i den här gesten, och att den är slut (ett av dem har lyfts). ptr_sx, ptr_sy: var
	 * det första fingret är nu (skärm), ptr_st: när det kom dit. */
	int ptr_slot2, ptr_x2, ptr_y2, ptr_sx, ptr_sy;
	uint64_t ptr_st;
	bool ptr_two, ptr_done;
	wl_fixed_t ptr_x, ptr_y; /* pekarens senaste läge hos klienten */
	struct wl_event_source *long_timer;
	int keymap_fd;
	size_t keymap_len;
	pk_wl_map_cb map_cb;
	void *map_data;
	pk_wl_commit_cb commit_cb;
	void *commit_data;
	pk_wl_client_cb client_cb;
	void *client_data;
	pk_wl_title_cb title_cb;
	void *title_data;
	pk_wl_activate_cb activate_cb;
	void *activate_data;
	pk_wl_text_cb text_cb;
	void *text_data;
	/* Utdelade aktiveringstoken, äldst skrivs över först. */
	struct token {
		char s[PK_WL_TOKEN_LEN + 1]; /* "" = ledig */
		bool trusted;
		uint64_t t_us;
		int ms;          /* giltig så länge */
		struct cl *only; /* startnyckel: bara den här klienten får använda den; NULL = alla */
	} tokens[8];
	int next_token;
	struct pk_dmabuf_ctx *dmabuf; /* NULL = ingen zwp_linux_dmabuf_v1 */
	/* Toplevel vars bild appytan visar direkt (pk_surface_set_src), NULL = appytans egen bild. */
	struct surf *direct;
};

#define FRAME_MS 16
#define HIDDEN_FRAME_MS 1000

static int on_frame_timer(void *data);
static int on_hidden_timer(void *data);
static int on_long_timer(void *data);
static int on_click_timer(void *data);

static uint32_t now_ms(void)
{
	return (uint32_t)(pk_now_us() / 1000);
}

static struct cl *cl_of(struct wl_client *c)
{
	return c ? wl_client_get_user_data(c) : NULL;
}

/* Resursen hör till en klient som håller på att rivas: skicka inget, städa bara. */
static bool dying(struct wl_resource *r)
{
	struct cl *cl = cl_of(wl_resource_get_client(r));
	return !cl || cl->dying;
}

/* Resursen (tangentbord, pek) hör till den visade klienten. */
static bool of_shown(struct pk_wl *wl, struct wl_resource *r)
{
	return wl->shown && wl_resource_get_client(r) == wl->shown->client;
}

/* Den toplevel som syns i appytan, NULL = ingen. */
static struct surf *shown_top(struct pk_wl *wl)
{
	return wl->shown ? wl->shown->top : NULL;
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

/* ---- buffertar och komposition ---- */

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

/* Den sparade bufferten (dold klient) släpps: tillbaka till klienten om send. */
static void drop_held(struct surf *s, bool send)
{
	if (!s->held)
		return;
	wl_list_remove(&s->held_destroy.link);
	if (send && !dying(s->held))
		wl_buffer_send_release(s->held);
	s->held = NULL;
}

static void on_held_destroy(struct wl_listener *l, void *data)
{
	(void)data;
	struct surf *s = wl_container_of(l, s, held_destroy);
	wl_list_remove(&s->held_destroy.link);
	s->held = NULL;
}

static void hold(struct surf *s, struct wl_resource *b)
{
	if (s->held == b) /* samma buffert igen: den är fortfarande vår, ingen release */
		return;
	drop_held(s, true);
	s->held = b;
	s->held_destroy.notify = on_held_destroy;
	wl_resource_add_destroy_listener(b, &s->held_destroy);
}

/*
 * Ytbilder med egen mmap: free() skulle låta glibc höja mmap-tröskeln efter första frigjorda
 * bilden, och nästa bild hamnar i heapen och lämnas inte tillbaka när appen döljs.
 */
static size_t px_bytes(int w, int h)
{
	return (size_t)w * h * sizeof(uint32_t);
}

static uint32_t *px_alloc(int w, int h)
{
	void *p = mmap(NULL, px_bytes(w, h), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

static void recompose_all(struct pk_wl *wl);

/* Visad del och ytans storlek ur bilden och viewporten. Utan bild (eller med en källa utanför
 * den) har ytan ingen storlek. */
static void update_view(struct surf *s)
{
	struct pk_rect all = { 0, 0, s->px.w, s->px.h };
	s->src = s->vp_src.w > 0 ? pk_rect_intersect(s->vp_src, all) : all;
	if (!s->px.px || pk_rect_empty(s->src)) {
		s->src = (struct pk_rect){ 0, 0, 0, 0 };
		s->view = (struct pk_fb){ 0 };
		s->w = s->h = 0;
		return;
	}
	s->view = (struct pk_fb){ pk_fb_at(&s->px, s->src.x, s->src.y), s->src.w, s->src.h, s->px.stride };
	s->w = s->vp_w > 0 ? s->vp_w : s->src.w;
	s->h = s->vp_w > 0 ? s->vp_h : s->src.h;
}

/* En rektangel i bufferten (skadan) i ytans koordinater: det som visar någon av dess punkter. */
static struct pk_rect buf_to_surf(const struct surf *s, struct pk_rect r)
{
	r = pk_rect_intersect(r, s->src);
	if (pk_rect_empty(r))
		return (struct pk_rect){ 0, 0, 0, 0 };
	r.x -= s->src.x;
	r.y -= s->src.y;
	if (s->w == s->src.w && s->h == s->src.h)
		return r;
	/* Närmaste granne (pk_fb_blit_turn_scaled): en punkt till på varje sida räcker. */
	int64_t x0 = (int64_t)r.x * s->w / s->src.w - 1, x1 = ((int64_t)(r.x + r.w) * s->w + s->src.w - 1) / s->src.w + 1;
	int64_t y0 = (int64_t)r.y * s->h / s->src.h - 1, y1 = ((int64_t)(r.y + r.h) * s->h + s->src.h - 1) / s->src.h + 1;
	struct pk_rect o = { (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0) };
	return pk_rect_intersect(o, (struct pk_rect){ 0, 0, s->w, s->h });
}

static void free_px(struct surf *s)
{
	if (s->px.px)
		munmap(s->px.px, px_bytes(s->px.w, s->px.h));
	s->px = (struct pk_fb){ 0 };
	update_view(s);
	/* Appytan visade bilden direkt: rita den ur trädet i stället. */
	if (s->wl->direct == s)
		recompose_all(s->wl);
}

static struct surf *root_of(struct surf *s)
{
	while (s->parent)
		s = s->parent;
	return s;
}

/* Ytans läge i rotens koordinater, som är appytans. */
static void abs_pos(const struct surf *s, int *x, int *y)
{
	*x = *y = 0;
	for (; s->parent; s = s->parent) {
		*x += s->x;
		*y += s->y;
	}
}

/* Hör ytan till det som visas i appytan? */
static bool shown(struct pk_wl *wl, struct surf *s)
{
	return shown_top(wl) && root_of(s) == shown_top(wl);
}

static struct pk_rect grow(struct pk_rect a, struct pk_rect b)
{
	return pk_rect_empty(a) ? b : pk_rect_empty(b) ? a : pk_rect_union(a, b);
}

/* Allt ytan och dess underytor täcker, med ytan i (ox, oy). */
static struct pk_rect tree_extent(const struct surf *s, int ox, int oy)
{
	/* En yta utan bild är avkartad, och då är hela dess träd det. */
	if (!s->has_content)
		return (struct pk_rect){ 0, 0, 0, 0 };
	struct pk_rect r = { ox, oy, s->w, s->h };
	const struct surf *c;
	wl_list_for_each(c, &s->below, sublink)
		r = grow(r, tree_extent(c, ox + c->x, oy + c->y));
	wl_list_for_each(c, &s->above, sublink)
		r = grow(r, tree_extent(c, ox + c->x, oy + c->y));
	return r;
}

static struct pk_rect extent(const struct surf *s)
{
	int x, y;
	abs_pos(s, &x, &y);
	return tree_extent(s, x, y);
}

/* s med (ox, oy) i klientens koordinater, n gånger större i dst; clip i dst. */
static void draw_tree(struct pk_fb *dst, struct surf *s, int ox, int oy, struct pk_rect clip, int n)
{
	if (!s->has_content) /* avkartad: barnen syns inte heller */
		return;
	struct surf *c;
	wl_list_for_each(c, &s->below, sublink)
		draw_tree(dst, c, ox + c->x, oy + c->y, clip, n);
	struct pk_rect d = { ox * n, oy * n, s->w * n, s->h * n }, r = pk_rect_intersect(d, clip);
	if (!pk_rect_empty(r))
		pk_fb_blit_turn_scaled(dst, r.x, r.y, &s->view, d.w, d.h, (struct pk_rect){ r.x - d.x, r.y - d.y, r.w, r.h }, 0);
	wl_list_for_each(c, &s->above, sublink)
		draw_tree(dst, c, ox + c->x, oy + c->y, clip, n);
}

/* Är appytan bara t:s bild (ingen underyta, samma storlek gånger klientens skala n)? Då visas den
 * direkt, utan kopia; är bilden mindre (viewport, skala) skalas den upp när skärmen målas. */
static bool can_direct(const struct surf *t, const struct pk_fb *fb, int n)
{
	return t && t->has_content && t->view.px && t->w * n == fb->w && t->h * n == fb->h &&
	       wl_list_empty(&t->below) && wl_list_empty(&t->above);
}

/* Den visade klientens skala. */
static int shown_scale(const struct pk_wl *wl)
{
	return wl->shown ? wl->shown->scale : 1;
}

/*
 * Rita om r (appytans koordinater) ur den aktiva toplevelns träd; där inget finns blir det svart.
 * Är trädet bara toplevelns bild visas den direkt i appytan och bara skadan anmäls; appytans egen
 * bild ritas då inte, och hela ritas om när den behövs igen.
 */
static void recompose_app(struct pk_wl *wl, struct pk_rect r)
{
	struct pk_fb *fb = pk_surface_fb(wl->comp, PK_SURF_APP);
	int n = shown_scale(wl);
	struct surf *t = shown_top(wl), *d = can_direct(t, fb, n) ? t : NULL;
	if (wl->direct && !d)
		r = (struct pk_rect){ 0, 0, fb->w, fb->h };
	wl->direct = d;
	pk_surface_set_src(wl->comp, PK_SURF_APP, d ? &d->view : NULL);
	r = pk_rect_intersect(r, (struct pk_rect){ 0, 0, fb->w, fb->h });
	if (pk_rect_empty(r))
		return;
	if (d) {
		pk_surface_damage(wl->comp, PK_SURF_APP, r);
		return;
	}
	/* Täcker roten hela r behövs ingen svart botten. */
	if (!t || !t->has_content || !pk_rect_contains((struct pk_rect){ 0, 0, t->w * n, t->h * n }, r))
		pk_fb_fill(fb, r, 0);
	if (t)
		draw_tree(fb, t, 0, 0, r, n);
	pk_surface_damage(wl->comp, PK_SURF_APP, r);
}

/* Samma med r i den visade klientens koordinater. */
static void recompose(struct pk_wl *wl, struct pk_rect r)
{
	int n = shown_scale(wl);
	recompose_app(wl, (struct pk_rect){ r.x * n, r.y * n, r.w * n, r.h * n });
}

static void recompose_all(struct pk_wl *wl)
{
	struct pk_fb *fb = pk_surface_fb(wl->comp, PK_SURF_APP);
	recompose_app(wl, (struct pk_rect){ 0, 0, fb->w, fb->h });
}

/* En buffert vi kan läsa: dmabuf (kontrollerad redan vid import) eller wl_shm med rimlig
 * stride. Annars protokollfel och false. */
static bool readable(struct surf *s, struct wl_resource *buffer)
{
	if (pk_dmabuf_from(buffer))
		return true;
	struct wl_shm_buffer *shm = wl_shm_buffer_get(buffer);
	if (!shm) {
		wl_client_post_implementation_error(wl_resource_get_client(buffer),
						    "pekskal tar bara wl_shm- och dmabuf-buffertar");
		return false;
	}
	int bw = wl_shm_buffer_get_width(shm);
	int32_t stride = wl_shm_buffer_get_stride(shm);
	if (stride % 4 || stride / 4 < bw) {
		wl_resource_post_error(s->res, WL_SURFACE_ERROR_INVALID_SIZE, "stride %d för bredd %d", stride, bw);
		return false;
	}
	return true;
}

/*
 * Kopiera de skadade delarna av klientens buffert till ytans egen bild. d får det ändrade i
 * buffertens koordinater (allt om storleken ändrats eller ytan saknade bild). false vid protokollfel.
 */
static bool take_buffer(struct surf *s, struct wl_resource *buffer, struct pk_damage *d)
{
	if (!readable(s, buffer))
		return false;
	struct pk_dmabuf *dma = pk_dmabuf_from(buffer);
	struct wl_shm_buffer *shm = dma ? NULL : wl_shm_buffer_get(buffer);
	int bw, bh;
	if (dma) {
		pk_dmabuf_size(dma, &bw, &bh);
	} else {
		bw = wl_shm_buffer_get_width(shm);
		bh = wl_shm_buffer_get_height(shm);
	}
	struct pk_rect all = { 0, 0, bw, bh };
	*d = s->damage;
	if (!s->px.px || s->px.w != bw || s->px.h != bh) {
		uint32_t *px = bw > 0 && bh > 0 ? px_alloc(bw, bh) : NULL;
		if (!px) {
			wl_client_post_no_memory(wl_resource_get_client(buffer));
			return false;
		}
		free_px(s);
		s->px = (struct pk_fb){ px, bw, bh, bw };
		d->n = 0;
	} else if (!s->has_content) {
		d->n = 0;
	}
	if (!d->n)
		pk_damage_add(d, all);
	for (int i = 0; i < d->n; i++)
		d->r[i] = pk_rect_intersect(d->r[i], all);
	update_view(s);
	if (dma) {
		pk_dmabuf_copy(dma, &s->px, d->r, d->n);
		return true;
	}
	/* wl_shm annonserar bara ARGB8888/XRGB8888; alfa ignoreras, allt ritas som XRGB. */
	wl_shm_buffer_begin_access(shm);
	struct pk_fb src = { wl_shm_buffer_get_data(shm), bw, bh, wl_shm_buffer_get_stride(shm) / 4 };
	for (int i = 0; i < d->n; i++)
		if (!pk_rect_empty(d->r[i]))
			pk_fb_blit(&s->px, d->r[i].x, d->r[i].y, &src, d->r[i]);
	wl_shm_buffer_end_access(shm);
	return true;
}

/* ---- fokus, karta, configure ---- */

static void send_enter(struct pk_wl *wl, struct wl_resource *kbd)
{
	struct wl_array keys;
	wl_array_init(&keys);
	wl_keyboard_send_enter(kbd, wl_display_next_serial(wl->dpy), shown_top(wl)->res, &keys);
	wl_keyboard_send_modifiers(kbd, wl_display_next_serial(wl->dpy), 0, 0, 0, 0);
	wl_array_release(&keys);
}

/* Tangentbordsfokus till den visade klientens aktiva toplevel (enter) eller från den (leave). */
static void text_focus(struct pk_wl *wl, struct surf *t, bool enter);

static void focus(struct pk_wl *wl, bool enter)
{
	struct surf *t = shown_top(wl);
	if (!t)
		return;
	text_focus(wl, t, enter);
	if (dying(t->res))
		return;
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->keyboards) {
		if (!of_shown(wl, r))
			continue;
		if (enter)
			send_enter(wl, r);
		else
			wl_keyboard_send_leave(r, wl_display_next_serial(wl->dpy), t->res);
	}
}

/* Klientens storlek: appytans för den visade; en dold behåller den den senast fick (appytans om den
 * aldrig fått någon), så att den inte görs om varje gång skärmen vrids eller en annan app visas. */
static void cl_size(struct pk_wl *wl, const struct cl *cl, int *w, int *h)
{
	const struct pk_surface *app = &wl->comp->surf[PK_SURF_APP];
	if (cl != wl->shown && cl->cfg_w > 0) {
		*w = cl->cfg_w;
		*h = cl->cfg_h;
	} else {
		*w = app->fb.w / cl->scale;
		*h = app->fb.h / cl->scale;
	}
}

/* Storleken är appytans i klientens läge; ACTIVATED bara för den visade klienten. */
static void send_configure(struct pk_wl *wl, struct surf *s)
{
	if (!s->top || !s->xdg)
		return;
	int w, h;
	cl_size(wl, s->cl, &w, &h);
	s->cl->cfg_w = w;
	s->cl->cfg_h = h;
	if (wl_resource_get_version(s->top) >= XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION)
		xdg_toplevel_send_configure_bounds(s->top, w, h);
	/* Maximerad (eller helskärm, om klienten bett om det): klienten ska ta exakt den här
	 * storleken och strunta i skuggor. */
	struct wl_array states;
	wl_array_init(&states);
	bool active = s->cl == wl->shown;
	uint32_t *st = wl_array_add(&states, (active ? 2 : 1) * sizeof(*st));
	if (st) {
		st[0] = s->fullscreen ? XDG_TOPLEVEL_STATE_FULLSCREEN : XDG_TOPLEVEL_STATE_MAXIMIZED;
		if (active)
			st[1] = XDG_TOPLEVEL_STATE_ACTIVATED;
	}
	xdg_toplevel_send_configure(s->top, w, h, &states);
	wl_array_release(&states);
	xdg_surface_send_configure(s->xdg, wl_display_next_serial(wl->dpy));
}

/*
 * wl_output som klienten ser den: en skärm lika stor som dess appyta (1280x800 för en klient på
 * en liggande skärm), med millimetrarna i samma proportion. SDL tar mode som helskärmens storlek.
 */
static void send_output(struct pk_wl *wl, struct wl_resource *r, int w, int h)
{
	const struct pk_fb *fb = pk_display_back(wl->disp);
	bool rot = w > h && fb->w < fb->h; /* klientens bredd är skärmens höjd */
	int sw = rot ? fb->h : fb->w, sh = rot ? fb->w : fb->h;
	int mw = rot ? wl->h_mm : wl->w_mm, mh = rot ? wl->w_mm : wl->h_mm;
	/* Med skala n täcker klientens bildpunkter n x n av skärmens: samma millimetrar. */
	struct cl *cl = cl_of(wl_resource_get_client(r));
	int n = cl ? cl->scale : 1;
	wl_output_send_geometry(r, 0, 0, sw > 0 ? mw * w * n / sw : 0, sh > 0 ? mh * h * n / sh : 0,
				WL_OUTPUT_SUBPIXEL_UNKNOWN, "pekskal", "panel", WL_OUTPUT_TRANSFORM_NORMAL);
	wl_output_send_mode(r, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, w, h, 60000);
	if (wl_resource_get_version(r) >= WL_OUTPUT_SCALE_SINCE_VERSION)
		wl_output_send_scale(r, 1);
	if (wl_resource_get_version(r) >= WL_OUTPUT_DONE_SINCE_VERSION)
		wl_output_send_done(r);
}

/* Klientens wl_output igen om dess appyta bytt storlek (skärmen vriden, ny appyta). */
static void update_outputs(struct cl *cl)
{
	int w, h;
	cl_size(cl->wl, cl, &w, &h);
	if (cl->dying || (w == cl->out_w && h == cl->out_h))
		return;
	cl->out_w = w;
	cl->out_h = h;
	struct wl_resource *r;
	wl_resource_for_each(r, &cl->wl->outputs)
		if (wl_resource_get_client(r) == cl->client)
			send_output(cl->wl, r, w, h);
}

/* Alla klientens konfigurerade toplevels (efter byte av storlek eller visad klient), och dess
 * wl_output om storleken ändrats. */
static void configure_all(struct cl *cl)
{
	struct surf *s;
	if (cl->dying)
		return;
	update_outputs(cl);
	wl_list_for_each(s, &cl->toplevels, link)
		if (s->configured)
			send_configure(cl->wl, s);
}

static bool cl_mapped(const struct cl *cl)
{
	return cl && !cl->dying && cl->top && cl->top->has_content;
}

/* Säg till skalet när "klienten har ett fönster att visa" ändras. */
static void update_mapped(struct cl *cl)
{
	bool mapped = cl_mapped(cl);
	if (cl->dying || mapped == cl->mapped)
		return;
	cl->mapped = mapped;
	if (cl->wl->map_cb)
		cl->wl->map_cb(cl->wl->map_data, cl->client, mapped);
}

/*
 * En pekarhändelse till den visade klienten, var och en följd av frame: enter (i (x, y)), motion
 * (till (x, y)), knapp (button, pressed) eller leave. Enter och leave runt varje tryck: ingen
 * pekare som svävar, inget fokus att hålla reda på.
 */
enum ptr_ev { P_ENTER, P_MOTION, P_BUTTON, P_LEAVE };

static void send_pointer(struct pk_wl *wl, enum ptr_ev what, uint32_t t, uint32_t button, bool pressed)
{
	struct surf *s = wl->ptr_surf;
	struct wl_resource *r;
	if (!s)
		return;
	if (what == P_BUTTON && button == BTN_LEFT)
		wl->ptr_left = pressed;
	wl_resource_for_each(r, &wl->pointers) {
		if (!of_shown(wl, r) || dying(r))
			continue;
		switch (what) {
		case P_ENTER: wl_pointer_send_enter(r, wl_display_next_serial(wl->dpy), s->res, wl->ptr_x, wl->ptr_y); break;
		case P_MOTION: wl_pointer_send_motion(r, t, wl->ptr_x, wl->ptr_y); break;
		case P_BUTTON:
			wl_pointer_send_button(r, wl_display_next_serial(wl->dpy), t, button,
					       pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
			break;
		case P_LEAVE: wl_pointer_send_leave(r, wl_display_next_serial(wl->dpy), s->res); break;
		}
		if (wl_resource_get_version(r) >= WL_POINTER_FRAME_SINCE_VERSION)
			wl_pointer_send_frame(r);
	}
}

/*
 * Ett klick i musläge går i steg med click_timer: motion till pekarens läge (click), knappen ned
 * PK_WL_CLICK_GAP_MS senare och upp PK_WL_CLICK_HOLD_MS efter det. Under tiden står pekaren
 * still hos klienten (ptr_move sparar bara läget), och en leave efter klicket väntar
 * (click_leave). finish_click gör resten av klicket direkt.
 */
static void click_step(struct pk_wl *wl, bool now)
{
	uint32_t t = now_ms();
	if (wl->click_stage == 1) {
		send_pointer(wl, P_BUTTON, t, wl->click_btn, true);
		wl->click_stage = 2;
		if (!now) {
			wl_event_source_timer_update(wl->click_timer, PK_WL_CLICK_HOLD_MS);
			return;
		}
	}
	if (wl->click_stage == 2) {
		send_pointer(wl, P_BUTTON, t, wl->click_btn, false);
		wl->click_stage = 0;
		wl->click_btn = 0;
		wl_event_source_timer_update(wl->click_timer, 0);
		if (wl->click_moved)
			send_pointer(wl, P_MOTION, t, 0, false);
		wl->click_moved = false;
	}
}

static void ptr_leave(struct pk_wl *wl, uint32_t t);

static void finish_click(struct pk_wl *wl)
{
	click_step(wl, true);
	if (wl->click_leave)
		ptr_leave(wl, now_ms());
}

static int on_click_timer(void *data)
{
	struct pk_wl *wl = data;
	click_step(wl, false);
	if (!wl->click_stage && wl->click_leave)
		ptr_leave(wl, now_ms());
	return 0;
}

/* Ett klick (knappen button) där pekaren är, i steg (click_step). */
static void click(struct pk_wl *wl, uint32_t t, uint32_t button)
{
	finish_click(wl);
	if (!wl->ptr_surf)
		return;
	send_pointer(wl, P_MOTION, t, 0, false);
	wl->click_btn = button;
	wl->click_stage = 1;
	wl_event_source_timer_update(wl->click_timer, PK_WL_CLICK_GAP_MS);
}

/* Pekaren lämnar ytan den står på (om någon), med ett klick som pågår gjort klart först. */
static void ptr_leave(struct pk_wl *wl, uint32_t t)
{
	wl->click_leave = false;
	click_step(wl, true);
	send_pointer(wl, P_LEAVE, t, 0, false);
	wl->ptr_surf = NULL;
}

/* Trycket som är pekaren tar slut: vänster knapp upp om den är nere, leave (utom när pekaren
 * står kvar, stay; pågår ett klick lämnar pekaren när det är klart). */
static void end_pointer(struct pk_wl *wl, uint32_t t, bool stay)
{
	if (wl->ptr_left && !wl->click_stage) /* ett klick släpper sin knapp själv */
		send_pointer(wl, P_BUTTON, t, BTN_LEFT, false);
	if (!stay && wl->click_stage)
		wl->click_leave = true;
	else if (!stay)
		ptr_leave(wl, t);
	wl->ptr_slot = -1;
	wl_event_source_timer_update(wl->long_timer, 0);
}

static void cancel_touches(struct pk_wl *wl)
{
	/* Pekarens fingrar: ingen wl_touch.cancel för dem, och pekaren lämnar (också en som stod kvar). */
	if (wl->ptr_slot2 >= 0) {
		wl->owned[wl->ptr_slot2] = false;
		wl->ptr_slot2 = -1;
	}
	if (wl->ptr_slot >= 0) {
		wl->owned[wl->ptr_slot] = false;
		end_pointer(wl, now_ms(), false);
	}
	if (wl->ptr_surf)
		ptr_leave(wl, now_ms()); /* också efter ett klick som pågår */
	bool any = false;
	for (int i = 0; i < PK_TOUCH_SLOTS; i++) {
		any |= wl->owned[i];
		wl->owned[i] = false;
	}
	struct wl_resource *r;
	if (any)
		wl_resource_for_each(r, &wl->touches)
			if (of_shown(wl, r) && !dying(r))
				wl_touch_send_cancel(r);
}

/* Gör s (eller ingen) aktiv i sin klient. Är klienten den visade: leave till den gamla (om
 * cl->top fortfarande pekar på den), enter till den nya, och rita appytan ur dess träd. */
static void activate(struct cl *cl, struct surf *s)
{
	struct pk_wl *wl = cl->wl;
	bool vis = cl == wl->shown;
	if (cl->top != s) {
		if (vis) {
			focus(wl, false);
			cancel_touches(wl);
		}
		cl->top = s;
		if (s) {
			wl_list_remove(&s->link);
			wl_list_insert(&cl->toplevels, &s->link);
		}
		if (vis) {
			focus(wl, true);
			recompose_all(wl);
		}
	}
	update_mapped(cl);
}

/* Den som ska lyftas när den aktiva försvinner: senast aktiva med en bild, annars senaste. */
static struct surf *next_top(struct cl *cl, struct surf *except)
{
	struct surf *s, *any = NULL;
	wl_list_for_each(s, &cl->toplevels, link) {
		if (s == except)
			continue;
		if (s->has_content)
			return s;
		if (!any)
			any = s;
	}
	return any;
}

/* s slutar vara toplevel (rollen eller ytan förstörs). alive: ytan lever och kan få leave. */
static void remove_toplevel(struct surf *s, bool alive)
{
	struct cl *cl = s->cl;
	wl_list_remove(&s->link);
	wl_list_init(&s->link);
	s->has_content = false;
	if (cl->top != s)
		return;
	if (!alive || cl->dying)
		cl->top = NULL; /* ingen leave till en yta som försvinner */
	activate(cl, cl->dying ? NULL : next_top(cl, NULL));
	if (!cl->top && cl == cl->wl->shown)
		recompose_all(cl->wl);
}

/* Underytan lämnar sin förälder; det den täckte ritas om. */
static void detach_sub(struct pk_wl *wl, struct surf *s)
{
	if (!s->parent)
		return;
	bool vis = shown(wl, s);
	struct pk_rect r = extent(s);
	wl_list_remove(&s->sublink);
	wl_list_init(&s->sublink);
	s->parent = NULL;
	if (vis)
		recompose(wl, r);
}

/* Nya positioner för s barn gäller från s commit. */
static void apply_positions(struct pk_wl *wl, struct surf *s)
{
	struct wl_list *lists[2] = { &s->below, &s->above };
	for (int i = 0; i < 2; i++) {
		struct surf *c;
		wl_list_for_each(c, lists[i], sublink) {
			if (!c->pend_pos)
				continue;
			c->pend_pos = false;
			struct pk_rect before = extent(c);
			c->x = c->pend_x;
			c->y = c->pend_y;
			if (shown(wl, c)) {
				recompose(wl, before);
				recompose(wl, extent(c));
			}
		}
	}
}

/* ---- wl_surface ---- */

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

static void surface_damage_buffer(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w,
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

/* wl_surface.damage är i ytans koordinater: samma som bufferten utan viewport, annars räknas hela
 * bufferten som skadad. */
static void surface_damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w,
			   int32_t h)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s->viewport && w > 0 && h > 0)
		x = y = 0, w = h = INT32_MAX;
	surface_damage_buffer(c, r, x, y, w, h);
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

/* En ny bild (b) eller ingen (b == NULL) på ytan s. before och resized: det trädet täckte före
 * commit, och om viewporten ändrats i den. */
static void commit_buffer(struct pk_wl *wl, struct surf *s, struct wl_resource *b, struct pk_rect before, bool resized)
{
	uint64_t t0 = pk_now_us();
	struct cl *cl = s->cl;
	bool had = s->has_content;
	int old_w = s->w, old_h = s->h;
	struct pk_damage d = { .n = 0 };
	if (!b) {
		s->has_content = false;
		drop_held(s, true);
	} else if (cl != wl->shown) {
		/* Dold klient: ingen kopia, bara bufferten sparas tills klienten visas. */
		if (readable(s, b)) {
			s->has_content = true;
			free_px(s);
			hold(s, b);
		} else {
			wl_buffer_send_release(b);
		}
	} else {
		if (take_buffer(s, b, &d))
			s->has_content = true;
		/* Pixlarna är kopierade: klienten får bufferten tillbaka direkt. */
		wl_buffer_send_release(b);
	}

	if (s->top && !b && s == cl->top && had) {
		/* Dold (Qt döljer dialoger så): lyft nästa. */
		activate(cl, next_top(cl, s));
	} else if (s->top && b && s != cl->top && !had && s->has_content) {
		/* En ny (eller dold) toplevel blir aktiv vid sin första bild, inte förr. */
		activate(cl, s);
	} else if (shown(wl, s)) {
		if (!b || !had || resized || old_w != s->w || old_h != s->h) {
			recompose(wl, before);
			recompose(wl, extent(s));
		} else {
			int x, y;
			abs_pos(s, &x, &y);
			for (int i = 0; i < d.n; i++) {
				struct pk_rect r = buf_to_surf(s, d.r[i]);
				recompose(wl, (struct pk_rect){ r.x + x, r.y + y, r.w, r.h });
			}
		}
	}
	update_mapped(cl);
	if (b && s->has_content && shown(wl, s) && wl->commit_cb) {
		uint64_t t1 = pk_now_us();
		wl->commit_cb(wl->commit_data, t1, t1 - t0);
	}
}

static void surface_commit(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	struct surf *s = wl_resource_get_user_data(r);
	struct pk_wl *wl = s->wl;

	/* Det som committas nu kommer med i den flip som begärs härnäst. Är en flip redan på
	 * väg syns det först i flippen efter den. En dold klient, eller vilken som helst medan
	 * skärmen är av, får vänta på hidden_timer. */
	struct wl_list *dst = s->cl != wl->shown || wl->asleep ? &wl->frames_hidden
			      : pk_display_flip_pending(wl->disp) ? &wl->frames_later
								  : &wl->frames_next;
	wl_list_insert_list(dst->prev, &s->frames);
	wl_list_init(&s->frames);

	if (!s->configured && s->xdg && (s->top || s->popup)) {
		/* Första commit utan buffert: svara med configure. */
		s->configured = true;
		if (s->top) {
			send_configure(wl, s);
		} else {
			/* Inga popuper i version 1: en configure enligt protokollet, sedan stängd. */
			xdg_popup_send_configure(s->popup, 0, 0, 1, 1);
			xdg_surface_send_configure(s->xdg, wl_display_next_serial(wl->dpy));
			xdg_popup_send_popup_done(s->popup);
		}
	}
	apply_positions(wl, s);
	/* Viewporten gäller från den här commit, med eller utan ny buffert. */
	struct pk_rect before = extent(s);
	bool resized = s->pend_vp;
	if (s->pend_vp) {
		s->pend_vp = false;
		s->vp_src = s->pend_vp_src;
		s->vp_w = s->pend_vp_w;
		s->vp_h = s->pend_vp_h;
		update_view(s);
	}
	if (s->attached) {
		struct wl_resource *b = s->buffer;
		clear_buffer(s);
		s->attached = false;
		if (s->top || s->sub)
			commit_buffer(wl, s, b, before, resized);
		else if (b)
			wl_buffer_send_release(b); /* ingen roll som visas (popup, markör …) */
	} else if (resized && s->has_content && shown(wl, s)) {
		recompose(wl, before);
		recompose(wl, extent(s));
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
	.damage_buffer = surface_damage_buffer,
};

/* Barnen till en yta som försvinner blir föräldralösa och visas inte. */
static void orphan_children(struct surf *s)
{
	struct wl_list *lists[2] = { &s->below, &s->above };
	for (int i = 0; i < 2; i++) {
		struct surf *c, *tmp;
		wl_list_for_each_safe(c, tmp, lists[i], sublink) {
			wl_list_remove(&c->sublink);
			wl_list_init(&c->sublink);
			c->parent = NULL;
		}
	}
}

static void surface_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	struct pk_wl *wl = s->wl;
	if (wl->ptr_surf == s)
		wl->ptr_surf = NULL; /* ingen leave till en yta som försvinner */
	/* Som underyta: det den och dess barn täckte ritas om när de är borta. */
	bool vis = s->parent && shown(wl, s);
	struct pk_rect covered = vis ? extent(s) : (struct pk_rect){ 0, 0, 0, 0 };
	orphan_children(s);
	if (s->sub) {
		wl_resource_set_user_data(s->sub, NULL);
		detach_sub(wl, s);
	}
	if (vis)
		recompose(wl, covered);
	if (s->top) {
		wl_resource_set_user_data(s->top, NULL);
		s->top = NULL;
		remove_toplevel(s, false);
	}
	if (s->xdg)
		wl_resource_set_user_data(s->xdg, NULL);
	if (s->popup)
		wl_resource_set_user_data(s->popup, NULL);
	if (s->deco)
		wl_resource_set_user_data(s->deco, NULL);
	if (s->viewport)
		wl_resource_set_user_data(s->viewport, NULL);
	clear_buffer(s);
	drop_held(s, true);
	wl_list_remove(&s->clink);
	/* Ej committade callbacks skickas aldrig: förstör dem. Rivs klienten gör libwayland det. */
	struct wl_resource *cb, *tmp;
	wl_resource_for_each_safe(cb, tmp, &s->frames)
	{
		if (dying(cb)) {
			unlink_res(cb);
			wl_list_init(wl_resource_get_link(cb));
		} else {
			wl_resource_destroy(cb);
		}
	}
	free_px(s);
	free(s);
}

/* ---- wl_compositor ---- */

static void compositor_create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct surf *s = cl_of(c) ? calloc(1, sizeof(*s)) : NULL;
	struct wl_resource *res = s ? wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id)
				    : NULL;
	if (!res) {
		free(s);
		wl_client_post_no_memory(c);
		return;
	}
	s->wl = wl_resource_get_user_data(r);
	s->cl = cl_of(c);
	wl_list_insert(&s->cl->surfaces, &s->clink);
	s->res = res;
	wl_list_init(&s->frames);
	wl_list_init(&s->link);
	wl_list_init(&s->below);
	wl_list_init(&s->above);
	wl_list_init(&s->sublink);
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

/* ---- wp_viewporter ---- */

/*
 * En klient får skicka en mindre (eller större) buffert än ytan: målet (set_destination) är ytans
 * storlek, och bilden skalas till den med närmaste granne när den ritas (en app i helskärm: när
 * skärmen målas, i samma pass som vridningen). Källan (set_source) avrundas nedåt till hela
 * bildpunkter och klipps mot bufferten. wp_fractional_scale_v1 annonseras inte.
 */
static struct surf *vp_surf(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (!s)
		wl_resource_post_error(r, WP_VIEWPORT_ERROR_NO_SURFACE, "ytan finns inte längre");
	return s;
}

static void viewport_set_source(struct wl_client *c, struct wl_resource *r, wl_fixed_t x, wl_fixed_t y, wl_fixed_t w,
				wl_fixed_t h)
{
	(void)c;
	struct surf *s = vp_surf(r);
	if (!s)
		return;
	bool unset = x == wl_fixed_from_int(-1) && y == x && w == x && h == x;
	if (!unset && (x < 0 || y < 0 || w <= 0 || h <= 0)) {
		wl_resource_post_error(r, WP_VIEWPORT_ERROR_BAD_VALUE, "källa %d,%d %dx%d", wl_fixed_to_int(x),
				       wl_fixed_to_int(y), wl_fixed_to_int(w), wl_fixed_to_int(h));
		return;
	}
	/* Under en bildpunkt bred: minst en. */
	s->pend_vp_src = unset ? (struct pk_rect){ 0, 0, 0, 0 }
			       : (struct pk_rect){ wl_fixed_to_int(x), wl_fixed_to_int(y), wl_fixed_to_int(w) > 0 ? wl_fixed_to_int(w) : 1,
						   wl_fixed_to_int(h) > 0 ? wl_fixed_to_int(h) : 1 };
	s->pend_vp = true;
}

static void viewport_set_destination(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h)
{
	(void)c;
	struct surf *s = vp_surf(r);
	if (!s)
		return;
	bool unset = w == -1 && h == -1;
	if (!unset && (w <= 0 || h <= 0 || w > 1 << 15 || h > 1 << 15)) {
		wl_resource_post_error(r, WP_VIEWPORT_ERROR_BAD_VALUE, "mål %dx%d", w, h);
		return;
	}
	s->pend_vp_w = unset ? 0 : w;
	s->pend_vp_h = unset ? 0 : h;
	s->pend_vp = true;
}

static const struct wp_viewport_interface viewport_impl = {
	.destroy = destroy_res,
	.set_source = viewport_set_source,
	.set_destination = viewport_set_destination,
};

/* Viewporten borta: ytan blir som utan, från nästa commit. */
static void viewport_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (!s)
		return;
	s->viewport = NULL;
	s->pend_vp_src = (struct pk_rect){ 0, 0, 0, 0 };
	s->pend_vp_w = s->pend_vp_h = 0;
	s->pend_vp = true;
}

static void viewporter_get_viewport(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surface)
{
	struct surf *s = wl_resource_get_user_data(surface);
	if (s->viewport) {
		wl_resource_post_error(r, WP_VIEWPORTER_ERROR_VIEWPORT_EXISTS, "ytan har redan en viewport");
		return;
	}
	struct wl_resource *v = wl_resource_create(c, &wp_viewport_interface, 1, id);
	if (!v) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(v, &viewport_impl, s, viewport_destroyed);
	s->viewport = v;
}

static const struct wp_viewporter_interface viewporter_impl = {
	.destroy = destroy_res,
	.get_viewport = viewporter_get_viewport,
};

static void bind_viewporter(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &wp_viewporter_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &viewporter_impl, data, NULL);
}

/* ---- wl_subcompositor ---- */

static void subsurface_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (!s)
		return;
	s->sub = NULL;
	detach_sub(s->wl, s);
	s->has_content = false;
}

static void subsurface_set_position(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y)
{
	(void)c;
	struct surf *s = wl_resource_get_user_data(r);
	if (!s)
		return;
	/* Klampat, så att positionssummorna aldrig flödar över (appytan är mycket mindre). */
	s->pend_x = x < -(1 << 15) ? -(1 << 15) : x > 1 << 15 ? 1 << 15 : x;
	s->pend_y = y < -(1 << 15) ? -(1 << 15) : y > 1 << 15 ? 1 << 15 : y;
	s->pend_pos = true;
}

/* Ordningen byts direkt (inte först vid förälderns commit, en förenkling i version 1). */
static void restack(struct wl_resource *r, struct wl_resource *sibling, bool above)
{
	struct surf *s = wl_resource_get_user_data(r), *t = wl_resource_get_user_data(sibling);
	if (!s || !s->parent)
		return;
	struct surf *p = s->parent;
	if (t != p && (t == s || t->parent != p)) {
		wl_resource_post_error(r, WL_SUBSURFACE_ERROR_BAD_SURFACE, "varken syskon eller förälder");
		return;
	}
	wl_list_remove(&s->sublink);
	if (t == p && above)
		wl_list_insert(&p->above, &s->sublink); /* direkt ovanför föräldern */
	else if (t == p)
		wl_list_insert(p->below.prev, &s->sublink); /* direkt under föräldern */
	else if (above)
		wl_list_insert(&t->sublink, &s->sublink);
	else
		wl_list_insert(t->sublink.prev, &s->sublink);
	if (shown(s->wl, s))
		recompose(s->wl, extent(s));
}

static void subsurface_place_above(struct wl_client *c, struct wl_resource *r, struct wl_resource *sibling)
{
	(void)c;
	restack(r, sibling, true);
}

static void subsurface_place_below(struct wl_client *c, struct wl_resource *r, struct wl_resource *sibling)
{
	(void)c;
	restack(r, sibling, false);
}

/* Synkade underytor behandlas som osynkade i version 1: varje commit syns direkt. */
static void subsurface_set_sync(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	(void)r;
}

static const struct wl_subsurface_interface subsurface_impl = {
	.destroy = destroy_res,
	.set_position = subsurface_set_position,
	.place_above = subsurface_place_above,
	.place_below = subsurface_place_below,
	.set_sync = subsurface_set_sync,
	.set_desync = subsurface_set_sync,
};

static void subcompositor_get_subsurface(struct wl_client *c, struct wl_resource *r, uint32_t id,
					 struct wl_resource *surface, struct wl_resource *parent)
{
	struct surf *s = wl_resource_get_user_data(surface), *p = wl_resource_get_user_data(parent);
	if (s == p || s->sub || s->top || s->xdg) {
		wl_resource_post_error(r, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE, "ytan har redan en roll");
		return;
	}
	for (struct surf *q = p; q; q = q->parent) {
		if (q == s) {
			wl_resource_post_error(r, WL_SUBCOMPOSITOR_ERROR_BAD_PARENT, "föräldern är ett barn till ytan");
			return;
		}
	}
	struct wl_resource *res = wl_resource_create(c, &wl_subsurface_interface, wl_resource_get_version(r), id);
	if (!res) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(res, &subsurface_impl, s, subsurface_destroyed);
	s->sub = res;
	s->parent = p;
	s->x = s->y = 0;
	s->pend_pos = false;
	wl_list_insert(p->above.prev, &s->sublink); /* överst */
	if (s->has_content && shown(s->wl, s))
		recompose(s->wl, extent(s));
}

static const struct wl_subcompositor_interface subcompositor_impl = {
	.destroy = destroy_res,
	.get_subsurface = subcompositor_get_subsurface,
};

static void bind_subcompositor(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &wl_subcompositor_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &subcompositor_impl, data, NULL);
}

/* ---- wl_data_device_manager ---- */

/* Urklipp och dra-och-släpp finns inte i version 1, men foot (m.fl.) startar inte utan
 * managern. Källor och enheter tar emot allt och skickar aldrig något. */
static void ddm_create_data_source(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	create_inert(c, &wl_data_source_interface, wl_resource_get_version(r), id, NULL, NULL);
}

static void ddm_get_data_device(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat)
{
	(void)seat;
	create_inert(c, &wl_data_device_interface, wl_resource_get_version(r), id, NULL, NULL);
}

static const struct wl_data_device_manager_interface ddm_impl = {
	.create_data_source = ddm_create_data_source,
	.get_data_device = ddm_get_data_device,
};

static void bind_ddm(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &wl_data_device_manager_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &ddm_impl, data, NULL);
}

/* ---- zxdg_decoration_manager_v1 ---- */

/* Alltid server-side: vi ritar ingen dekoration alls, så klienten ska inte heller rita någon. */
static void deco_configure(struct wl_resource *r)
{
	zxdg_toplevel_decoration_v1_send_configure(r, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	struct surf *s = wl_resource_get_user_data(r);
	if (s && s->configured)
		send_configure(s->wl, s); /* läget gäller från nästa xdg_surface.configure */
}

static void deco_set_mode(struct wl_client *c, struct wl_resource *r, uint32_t mode)
{
	(void)c;
	(void)mode;
	deco_configure(r);
}

static void deco_unset_mode(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	deco_configure(r);
}

static const struct zxdg_toplevel_decoration_v1_interface deco_impl = {
	.destroy = destroy_res,
	.set_mode = deco_set_mode,
	.unset_mode = deco_unset_mode,
};

static void deco_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s)
		s->deco = NULL;
}

static void decoman_get_toplevel_decoration(struct wl_client *c, struct wl_resource *r, uint32_t id,
					    struct wl_resource *toplevel)
{
	struct surf *s = wl_resource_get_user_data(toplevel);
	if (s && s->deco) {
		wl_resource_post_error(r, ZXDG_TOPLEVEL_DECORATION_V1_ERROR_ALREADY_CONSTRUCTED, "har redan en");
		return;
	}
	struct wl_resource *d =
		wl_resource_create(c, &zxdg_toplevel_decoration_v1_interface, wl_resource_get_version(r), id);
	if (!d) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(d, &deco_impl, s, deco_destroyed);
	if (s)
		s->deco = d;
	deco_configure(d); /* följs av xdg_surface.configure om fönstret redan är konfigurerat */
}

static const struct zxdg_decoration_manager_v1_interface decoman_impl = {
	.destroy = destroy_res,
	.get_toplevel_decoration = decoman_get_toplevel_decoration,
};

static void bind_decoman(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &zxdg_decoration_manager_v1_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &decoman_impl, data, NULL);
}

/* ---- xdg_activation_v1 ---- */

/*
 * En token är betrodd om klienten som bad om den var den visade och skärmen var på: användaren
 * håller på med den appen, som lämnar över till en annan. Serienummer, yta och app_id i begäran
 * spelar ingen roll. En dold app (t.ex. en telefon i bakgrunden) får också en token, men den är
 * inte betrodd.
 */
/* En ny token i listan (den äldsta skrivs över), med texten ifylld. */
static struct token *new_token(struct pk_wl *wl)
{
	struct token *t = &wl->tokens[wl->next_token];
	wl->next_token = (wl->next_token + 1) % (int)(sizeof(wl->tokens) / sizeof(wl->tokens[0]));
	unsigned char rnd[PK_WL_TOKEN_LEN / 2];
	if (getrandom(rnd, sizeof(rnd), GRND_NONBLOCK) != (ssize_t)sizeof(rnd)) {
		/* Ingen slump (tidigt i starten): tiden och platsen räcker för att skilja dem åt. */
		uint64_t v = pk_now_us() ^ ((uint64_t)wl->next_token << 56);
		for (size_t i = 0; i < sizeof(rnd); i++)
			rnd[i] = (unsigned char)(v >> (8 * (i % 8))) ^ (unsigned char)i;
	}
	for (size_t i = 0; i < sizeof(rnd); i++)
		snprintf(t->s + 2 * i, 3, "%02x", rnd[i]);
	t->t_us = pk_now_us();
	t->ms = PK_WL_TOKEN_MS;
	t->only = NULL;
	return t;
}

/*
 * En token är betrodd om klienten som bad om den var den visade och skärmen var på: användaren
 * håller på med den appen, som lämnar över till en annan. Serienummer, yta och app_id i begäran
 * spelar ingen roll. En dold app (t.ex. en telefon i bakgrunden) får också en token, men den är
 * inte betrodd.
 */
static void token_commit(struct wl_client *c, struct wl_resource *r)
{
	struct pk_wl *wl = wl_resource_get_user_data(r);
	if (!wl) {
		wl_resource_post_error(r, XDG_ACTIVATION_TOKEN_V1_ERROR_ALREADY_USED, "redan committad");
		return;
	}
	wl_resource_set_user_data(r, NULL);
	struct token *t = new_token(wl);
	struct cl *cl = cl_of(c);
	t->trusted = cl && cl == wl->shown && !wl->asleep;
	xdg_activation_token_v1_send_done(r, t->s);
}

int pk_wl_launch_token(struct pk_wl *wl, struct wl_client *c, char out[PK_WL_TOKEN_LEN + 1])
{
	struct cl *cl = cl_of(c);
	if (!cl)
		return -1;
	struct token *t = new_token(wl);
	t->trusted = true;
	t->ms = PK_WL_LAUNCH_TOKEN_MS;
	t->only = cl;
	memcpy(out, t->s, PK_WL_TOKEN_LEN + 1);
	return 0;
}

static void token_set_serial(struct wl_client *c, struct wl_resource *r, uint32_t serial, struct wl_resource *seat)
{
	(void)c, (void)r, (void)serial, (void)seat;
}

static void token_set_app_id(struct wl_client *c, struct wl_resource *r, const char *app_id)
{
	(void)c, (void)r, (void)app_id;
}

static void token_set_surface(struct wl_client *c, struct wl_resource *r, struct wl_resource *surface)
{
	(void)c, (void)r, (void)surface;
}

static const struct xdg_activation_token_v1_interface token_impl = {
	.set_serial = token_set_serial,
	.set_app_id = token_set_app_id,
	.set_surface = token_set_surface,
	.commit = token_commit,
	.destroy = destroy_res,
};

static void activation_get_token(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct wl_resource *t = wl_resource_create(c, &xdg_activation_token_v1_interface, 1, id);
	if (!t) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(t, &token_impl, wl_resource_get_user_data(r), NULL);
}

/* Tokenen tas ur listan (en gång). true om den fanns, var betrodd och inte för gammal; *launch
 * om det var cl:s startnyckel. En startnyckel som en annan klient visar upp är inte giltig och
 * står kvar. */
static bool take_token(struct pk_wl *wl, const char *s, const struct cl *cl, bool *launch)
{
	*launch = false;
	uint64_t now = pk_now_us();
	for (size_t i = 0; i < sizeof(wl->tokens) / sizeof(wl->tokens[0]); i++) {
		struct token *t = &wl->tokens[i];
		if (t->s[0] && !strcmp(t->s, s)) {
			if (t->only && t->only != cl)
				return false;
			t->s[0] = '\0';
			*launch = t->only != NULL;
			return t->trusted && now - t->t_us <= (uint64_t)t->ms * 1000;
		}
	}
	return false;
}

static void activation_activate(struct wl_client *c, struct wl_resource *r, const char *token,
				struct wl_resource *surface)
{
	struct pk_wl *wl = wl_resource_get_user_data(r);
	struct surf *s = wl_resource_get_user_data(surface);
	bool launch, trusted = take_token(wl, token, cl_of(c), &launch);
	if (!s || !s->cl || s->cl->dying || !wl->activate_cb)
		return;
	/* Skalet visar klienten (eller den syns redan): ytan blir dess aktiva toplevel. */
	if (wl->activate_cb(wl->activate_data, s->cl->client, trusted, launch && trusted) && s->top && s->cl->top != s)
		activate(s->cl, s);
}

static const struct xdg_activation_v1_interface activation_impl = {
	.destroy = destroy_res,
	.get_activation_token = activation_get_token,
	.activate = activation_activate,
};

static void bind_activation(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &xdg_activation_v1_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &activation_impl, data, NULL);
}

/* ---- zwp_text_input_v3 ---- */

/*
 * Ett textfält per klient och säte. Bara den visade klientens har enter (följer tangentbordets
 * fokus); enable och disable gäller från commit och går till text_cb medan den har det. Inga
 * preedit- eller commit_string-händelser: tangenterna går via wl_keyboard.
 */
enum { TI_NONE, TI_ENABLE, TI_DISABLE };

struct ti {
	struct pk_wl *wl;
	struct wl_resource *res;
	struct wl_list link; /* i wl->text_inputs */
	bool entered;        /* har fått enter och inte leave */
	int pend;            /* TI_*: senaste enable eller disable sedan commit */
	uint32_t pend_purpose;
};

/* enter (t = den visade toplevel) eller leave till den visade klientens textfält. */
static void text_focus(struct pk_wl *wl, struct surf *t, bool enter)
{
	struct ti *ti;
	wl_list_for_each(ti, &wl->text_inputs, link) {
		if (!of_shown(wl, ti->res) || ti->entered == enter)
			continue;
		ti->entered = enter;
		ti->pend = TI_NONE;
		if (dying(ti->res) || dying(t->res))
			continue;
		if (enter)
			zwp_text_input_v3_send_enter(ti->res, t->res);
		else
			zwp_text_input_v3_send_leave(ti->res, t->res);
	}
}

static void ti_enable(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	struct ti *ti = wl_resource_get_user_data(r);
	ti->pend = TI_ENABLE;
	ti->pend_purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL; /* enable nollställer */
}

static void ti_disable(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	struct ti *ti = wl_resource_get_user_data(r);
	ti->pend = TI_DISABLE;
}

static void ti_set_content_type(struct wl_client *c, struct wl_resource *r, uint32_t hint, uint32_t purpose)
{
	(void)c, (void)hint;
	struct ti *ti = wl_resource_get_user_data(r);
	ti->pend_purpose = purpose;
}

static void ti_commit(struct wl_client *c, struct wl_resource *r)
{
	struct ti *ti = wl_resource_get_user_data(r);
	struct pk_wl *wl = ti->wl;
	int p = ti->pend;
	ti->pend = TI_NONE;
	if (p == TI_NONE || !ti->entered || !wl->text_cb)
		return;
	wl->text_cb(wl->text_data, c, p == TI_ENABLE ? PK_WL_TEXT_ON : PK_WL_TEXT_OFF, ti->pend_purpose);
}

static void ti_set_surrounding_text(struct wl_client *c, struct wl_resource *r, const char *text, int32_t cursor,
				    int32_t anchor)
{
	(void)c, (void)r, (void)text, (void)cursor, (void)anchor;
}

static void ti_set_text_change_cause(struct wl_client *c, struct wl_resource *r, uint32_t cause)
{
	(void)c, (void)r, (void)cause;
}

static void ti_set_cursor_rectangle(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w,
				    int32_t h)
{
	(void)c, (void)r, (void)x, (void)y, (void)w, (void)h;
}

static const struct zwp_text_input_v3_interface ti_impl = {
	.destroy = destroy_res,
	.enable = ti_enable,
	.disable = ti_disable,
	.set_surrounding_text = ti_set_surrounding_text,
	.set_text_change_cause = ti_set_text_change_cause,
	.set_content_type = ti_set_content_type,
	.set_cursor_rectangle = ti_set_cursor_rectangle,
	.commit = ti_commit,
};

static void ti_destroy(struct wl_resource *r)
{
	struct ti *ti = wl_resource_get_user_data(r);
	wl_list_remove(&ti->link);
	free(ti);
}

static void text_manager_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat)
{
	(void)seat;
	struct pk_wl *wl = wl_resource_get_user_data(r);
	struct ti *ti = calloc(1, sizeof(*ti));
	struct wl_resource *t = ti ? wl_resource_create(c, &zwp_text_input_v3_interface, 1, id) : NULL;
	if (!t) {
		free(ti);
		wl_client_post_no_memory(c);
		return;
	}
	ti->wl = wl;
	ti->res = t;
	wl_list_insert(&wl->text_inputs, &ti->link);
	wl_resource_set_implementation(t, &ti_impl, ti, ti_destroy);
	if (wl->text_cb)
		wl->text_cb(wl->text_data, c, PK_WL_TEXT_NEW, 0);
	struct surf *top = shown_top(wl);
	if (of_shown(wl, t) && top && !dying(top->res)) {
		ti->entered = true;
		zwp_text_input_v3_send_enter(t, top->res);
	}
}

static const struct zwp_text_input_manager_v3_interface text_manager_impl = {
	.destroy = destroy_res,
	.get_text_input = text_manager_get,
};

static void bind_text_manager(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &zwp_text_input_manager_v3_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &text_manager_impl, data, NULL);
}

/* ---- wl_output ---- */

static void bind_output(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct pk_wl *wl = data;
	struct cl *cl = cl_of(c);
	struct wl_resource *r = create_inert(c, &wl_output_interface, version, id, unlink_res, wl);
	if (!r || !cl)
		return;
	wl_list_insert(&wl->outputs, wl_resource_get_link(r));
	cl_size(wl, cl, &cl->out_w, &cl->out_h);
	send_output(wl, r, cl->out_w, cl->out_h);
}

/* ---- wl_seat ---- */

static void seat_get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	/* Ingen riktig pekare: set_cursor ignoreras, händelser bara från pek (send_pointer). */
	struct pk_wl *wl = wl_resource_get_user_data(r);
	struct wl_resource *p = create_inert(c, &wl_pointer_interface, wl_resource_get_version(r), id,
					     unlink_res, wl);
	if (p)
		wl_list_insert(&wl->pointers, wl_resource_get_link(p));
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
	if (of_shown(wl, k) && shown_top(wl))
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

static uint32_t seat_caps(const struct cl *cl)
{
	/* Pekaren finns för toolkits som kräver den; den rör sig bara när någon trycker. Musläge:
	 * ingen wl_touch, så att appen tar pek som mus. */
	return WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD |
	       (cl && cl->mouse ? 0 : WL_SEAT_CAPABILITY_TOUCH);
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
	struct pk_wl *wl = data;
	wl_resource_set_implementation(r, &seat_impl, data, unlink_res);
	wl_list_insert(&wl->seats, wl_resource_get_link(r));
	wl_seat_send_capabilities(r, seat_caps(cl_of(c)));
	if (version >= WL_SEAT_NAME_SINCE_VERSION)
		wl_seat_send_name(r, "seat0");
}

/* ---- xdg_shell ---- */

/* Titel eller app_id (dst) satt till v: sparas i klienten och går till title_cb om den ändrats. */
static void set_name(struct surf *s, char *dst, const char *v)
{
	char buf[PK_WL_TITLE_MAX];
	snprintf(buf, sizeof(buf), "%s", v ? v : "");
	if (!strcmp(dst, buf))
		return;
	memcpy(dst, buf, sizeof(buf));
	if (s->wl->title_cb)
		s->wl->title_cb(s->wl->title_data, s->cl->client, s->cl->title, s->cl->app_id);
}

/* Toplevelns önskemål ignoreras (storleken är appytans), utom helskärm: den blir ett tillstånd i
 * configure i stället för MAXIMIZED (SDL slår annars av helskärmen igen), och titel och app_id,
 * som skalet får (pk_wl_set_title_cb). */
static int toplevel_dispatch(const void *impl, void *target, uint32_t opcode, const struct wl_message *msg,
			     union wl_argument *args)
{
	struct surf *s = wl_resource_get_user_data(target);
	if (s && !strcmp(msg->name, "set_title")) {
		set_name(s, s->cl->title, args[0].s);
		return 0;
	}
	if (s && !strcmp(msg->name, "set_app_id")) {
		set_name(s, s->cl->app_id, args[0].s);
		return 0;
	}
	bool set = !strcmp(msg->name, "set_fullscreen");
	if (!s || (!set && strcmp(msg->name, "unset_fullscreen")))
		return inert_dispatch(impl, target, opcode, msg, args);
	/* Svaret är en configure även utan ändring: klienten väntar på den. */
	s->fullscreen = set;
	if (s->configured)
		send_configure(s->wl, s);
	return 0;
}

static void toplevel_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (!s)
		return;
	s->top = NULL;
	s->configured = false;
	remove_toplevel(s, true);
}

static void xdg_surface_get_toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s && (s->top || s->popup)) {
		wl_resource_post_error(r, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "har redan en roll");
		return;
	}
	struct wl_resource *t = wl_resource_create(c, &xdg_toplevel_interface, wl_resource_get_version(r), id);
	if (!t) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_dispatcher(t, toplevel_dispatch, NULL, s, toplevel_destroyed);
	if (!s)
		return;
	s->top = t;
	s->configured = false;
	s->fullscreen = false;
	s->has_content = false;
	wl_list_insert(&s->cl->toplevels, &s->link);
	if (wl_resource_get_version(t) >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION) {
		struct wl_array caps;
		wl_array_init(&caps);
		xdg_toplevel_send_wm_capabilities(t, &caps);
		wl_array_release(&caps);
	}
	/* Visas inget annat får den fokus direkt; annars först vid sin första bild. */
	if (!cl_mapped(s->cl))
		activate(s->cl, s);
}

static void popup_destroyed(struct wl_resource *r)
{
	struct surf *s = wl_resource_get_user_data(r);
	if (s)
		s->popup = NULL;
}

static void xdg_surface_get_popup(struct wl_client *c, struct wl_resource *r, uint32_t id,
				  struct wl_resource *parent, struct wl_resource *positioner)
{
	(void)parent;
	(void)positioner;
	struct surf *s = wl_resource_get_user_data(r);
	if (s && (s->top || s->popup)) {
		wl_resource_post_error(r, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "har redan en roll");
		return;
	}
	/* Visas aldrig: får configure på sin första commit och stängs då (surface_commit). */
	struct wl_resource *p = create_inert(c, &xdg_popup_interface, wl_resource_get_version(r), id,
					     popup_destroyed, s);
	if (p && s) {
		s->popup = p;
		s->configured = false;
	}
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

/* xdg_surface får inte förstöras före sin toplevel/popup. */
static void xdg_surface_destroy(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	struct surf *s = wl_resource_get_user_data(r);
	if (s && (s->top || s->popup)) {
		wl_resource_post_error(r, XDG_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT,
				       "xdg_surface förstörd före sin toplevel/popup");
		return;
	}
	wl_resource_destroy(r);
}

static const struct xdg_surface_interface xdg_surface_impl = {
	.destroy = xdg_surface_destroy,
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
	if (s->xdg || s->sub) {
		wl_resource_post_error(r, XDG_WM_BASE_ERROR_ROLE, "ytan har redan en roll");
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
	(void)r;
	struct cl *cl = cl_of(c);
	if (cl && cl->ping == serial)
		cl->ping = 0;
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
	wl_resource_set_implementation(r, &wm_base_impl, data, unlink_res);
	wl_list_insert(&((struct pk_wl *)data)->wm_bases, wl_resource_get_link(r));
}

/* ---- klienter ---- */

/*
 * Klienten rivs (före dess resurser): den syns inte längre och får inget mer. Skalet får veta
 * att den avkartats och gått; struct cl lever tills resurserna är borta (free_cl).
 */
static void on_client_destroy(struct wl_listener *l, void *data)
{
	(void)data;
	struct cl *cl = wl_container_of(l, cl, destroy);
	struct pk_wl *wl = cl->wl;
	wl_list_remove(&cl->link);
	cl->dying = true;
	for (size_t i = 0; i < sizeof(wl->tokens) / sizeof(wl->tokens[0]); i++)
		if (wl->tokens[i].only == cl)
			wl->tokens[i] = (struct token){ .s = "" }; /* startnyckeln gick med klienten */
	if (cl->mapped && wl->map_cb)
		wl->map_cb(wl->map_data, cl->client, false);
	cl->mapped = false;
	if (wl->client_cb)
		wl->client_cb(wl->client_data, cl->client, false);
	if (wl->shown == cl) {
		for (int i = 0; i < PK_TOUCH_SLOTS; i++)
			wl->owned[i] = false;
		wl->ptr_slot = wl->ptr_slot2 = -1;
		wl->ptr_surf = NULL;
		wl->ptr_left = false;
		wl->click_stage = 0;
		wl->click_btn = 0;
		wl->click_moved = wl->click_leave = false;
		wl_event_source_timer_update(wl->long_timer, 0);
		wl_event_source_timer_update(wl->click_timer, 0);
		wl->shown = NULL;
		recompose_all(wl);
	}
}

static void free_cl(void *data)
{
	free(data);
}

static void on_client_created(struct wl_listener *l, void *data)
{
	struct pk_wl *wl = wl_container_of(l, wl, client_created);
	struct wl_client *c = data;
	struct cl *cl = calloc(1, sizeof(*cl));
	if (!cl) {
		wl_client_post_no_memory(c);
		return;
	}
	cl->wl = wl;
	cl->client = c;
	cl->scale = 1;
	wl_list_init(&cl->surfaces);
	wl_list_init(&cl->toplevels);
	wl_list_insert(wl->clients.prev, &cl->link);
	wl_client_set_user_data(c, cl, free_cl);
	cl->destroy.notify = on_client_destroy;
	wl_client_add_destroy_listener(c, &cl->destroy);
	if (wl->client_cb)
		wl->client_cb(wl->client_data, c, true);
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
	wl->ptr_slot = wl->ptr_slot2 = -1;
	wl_list_init(&wl->keyboards);
	wl_list_init(&wl->touches);
	wl_list_init(&wl->pointers);
	wl_list_init(&wl->wm_bases);
	wl_list_init(&wl->outputs);
	wl_list_init(&wl->seats);
	wl_list_init(&wl->text_inputs);
	wl_list_init(&wl->frames_next);
	wl_list_init(&wl->frames_later);
	wl_list_init(&wl->clients);
	wl_list_init(&wl->frames_hidden);
	if (make_keymap(wl)) {
		fprintf(stderr, "pekskal: kunde inte skapa tangentbordskartan\n");
		goto fail;
	}
	wl->dpy = wl_display_create();
	if (!wl->dpy)
		goto fail;
	wl->el = wl_display_get_event_loop(wl->dpy);
	wl->frame_timer = wl_event_loop_add_timer(wl->el, on_frame_timer, wl);
	wl->hidden_timer = wl_event_loop_add_timer(wl->el, on_hidden_timer, wl);
	wl->long_timer = wl_event_loop_add_timer(wl->el, on_long_timer, wl);
	wl->click_timer = wl_event_loop_add_timer(wl->el, on_click_timer, wl);
	if (!wl->frame_timer || !wl->hidden_timer || !wl->long_timer || !wl->click_timer || wl_display_init_shm(wl->dpy) ||
	    !wl_global_create(wl->dpy, &wl_compositor_interface, COMPOSITOR_VERSION, wl, bind_compositor) ||
	    !wl_global_create(wl->dpy, &wl_output_interface, OUTPUT_VERSION, wl, bind_output) ||
	    !wl_global_create(wl->dpy, &wl_seat_interface, SEAT_VERSION, wl, bind_seat) ||
	    !wl_global_create(wl->dpy, &xdg_wm_base_interface, WM_BASE_VERSION, wl, bind_wm_base) ||
	    !wl_global_create(wl->dpy, &wl_subcompositor_interface, 1, wl, bind_subcompositor) ||
	    !wl_global_create(wl->dpy, &wl_data_device_manager_interface, DDM_VERSION, wl, bind_ddm) ||
	    !wl_global_create(wl->dpy, &zxdg_decoration_manager_v1_interface, 1, wl, bind_decoman) ||
	    !wl_global_create(wl->dpy, &xdg_activation_v1_interface, 1, wl, bind_activation) ||
	    !wl_global_create(wl->dpy, &zwp_text_input_manager_v3_interface, 1, wl, bind_text_manager) ||
	    !wl_global_create(wl->dpy, &wp_viewporter_interface, 1, wl, bind_viewporter))
		goto fail;
	wl->client_created.notify = on_client_created;
	wl_display_add_client_created_listener(wl->dpy, &wl->client_created);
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
		if (wl->frame_timer)
			wl_event_source_remove(wl->frame_timer);
		if (wl->hidden_timer)
			wl_event_source_remove(wl->hidden_timer);
		if (wl->long_timer)
			wl_event_source_remove(wl->long_timer);
		if (wl->click_timer)
			wl_event_source_remove(wl->click_timer);
		wl_display_destroy(wl->dpy);
	}
	pk_dmabuf_destroy(wl->dmabuf);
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

int pk_wl_listen_default(struct pk_wl *wl, const char *socket)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");
	if (!socket && (!dir || !*dir))
		return 1;
	return pk_wl_listen(wl, socket);
}

struct wl_client *pk_wl_add_client_fd(struct pk_wl *wl, int fd)
{
	struct wl_client *c = wl_client_create(wl->dpy, fd);
	if (!c)
		close(fd);
	return c;
}

struct pk_dmabuf_ctx *pk_wl_enable_dmabuf(struct pk_wl *wl, dev_t dev)
{
	if (!wl->dmabuf)
		wl->dmabuf = pk_dmabuf_create(wl->dpy, dev);
	return wl->dmabuf;
}

const char *pk_wl_socket(const struct pk_wl *wl) { return wl->socket; }
int pk_wl_fd(const struct pk_wl *wl) { return wl_event_loop_get_fd(wl->el); }
bool pk_wl_has_client(const struct pk_wl *wl) { return !wl_list_empty(&wl->clients); }

struct wl_event_source *pk_wl_add_timer(struct pk_wl *wl, int (*cb)(void *data), void *data)
{
	return wl_event_loop_add_timer(wl->el, cb, data);
}

bool pk_wl_mapped(const struct pk_wl *wl) { return cl_mapped(wl->shown); }
bool pk_wl_client_mapped(const struct pk_wl *wl, struct wl_client *c)
{
	(void)wl;
	return cl_mapped(cl_of(c));
}
struct wl_client *pk_wl_shown(const struct pk_wl *wl) { return wl->shown ? wl->shown->client : NULL; }

/* Den visade klientens strypta callbacks till nästa flip (den visas, eller skärmen tänds). */
static void unhide_frames(struct pk_wl *wl)
{
	struct wl_resource *cb, *tmp;
	wl_resource_for_each_safe(cb, tmp, &wl->frames_hidden) {
		if (wl_resource_get_client(cb) != wl->shown->client)
			continue;
		unlink_res(cb);
		wl_list_insert(wl->frames_next.prev, wl_resource_get_link(cb));
	}
}

/* Skärmen är av: det som väntade på en flip stryps som för en dold klient. */
static void hide_frames(struct pk_wl *wl)
{
	wl_list_insert_list(wl->frames_hidden.prev, &wl->frames_next);
	wl_list_init(&wl->frames_next);
	wl_list_insert_list(wl->frames_hidden.prev, &wl->frames_later);
	wl_list_init(&wl->frames_later);
}

void pk_wl_show(struct pk_wl *wl, struct wl_client *c)
{
	struct cl *n = cl_of(c), *o = wl->shown;
	if (n && n->dying)
		n = NULL;
	if (n == o)
		return;
	struct surf *s;
	if (o) {
		/* Den gamla: leave, inga fingrar kvar, inte längre ACTIVATED. Bilden står kvar. */
		focus(wl, false);
		cancel_touches(wl);
		wl->shown = NULL;
		configure_all(o);
	}
	wl->shown = n;
	if (n) {
		/* Det den committat medan den var dold kopieras nu; annars syns bilden från förra gången. */
		wl_list_for_each(s, &n->surfaces, clink) {
			struct wl_resource *b = s->held;
			struct pk_damage d;
			if (b && !take_buffer(s, b, &d))
				s->has_content = false;
			drop_held(s, true);
		}
		configure_all(n);
		focus(wl, true);
		if (!wl->asleep)
			unhide_frames(wl);
	}
	recompose_all(wl);
}

void pk_wl_set_asleep(struct pk_wl *wl, bool asleep)
{
	if (wl->asleep == asleep)
		return;
	wl->asleep = asleep;
	if (asleep)
		hide_frames(wl);
	else if (wl->shown)
		unhide_frames(wl);
}

int pk_wl_close(struct pk_wl *wl, struct wl_client *c)
{
	(void)wl;
	struct cl *cl = cl_of(c);
	int n = 0;
	struct surf *s;
	if (cl && !cl->dying) {
		wl_list_for_each(s, &cl->toplevels, link) {
			xdg_toplevel_send_close(s->top);
			n++;
		}
	}
	return n;
}

int pk_wl_ping(struct pk_wl *wl, struct wl_client *c)
{
	struct cl *cl = cl_of(c);
	if (!cl || cl->dying)
		return 0;
	uint32_t serial = wl_display_next_serial(wl->dpy);
	int n = 0;
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->wm_bases) {
		if (wl_resource_get_client(r) == c) {
			xdg_wm_base_send_ping(r, serial);
			n++;
		}
	}
	if (n)
		cl->ping = serial;
	return n;
}

bool pk_wl_ping_pending(const struct pk_wl *wl, struct wl_client *c)
{
	(void)wl;
	const struct cl *cl = cl_of(c);
	return cl && cl->ping;
}

void pk_wl_set_client_cb(struct pk_wl *wl, pk_wl_client_cb cb, void *data)
{
	wl->client_cb = cb;
	wl->client_data = data;
}

void pk_wl_set_activate_cb(struct pk_wl *wl, pk_wl_activate_cb cb, void *data)
{
	wl->activate_cb = cb;
	wl->activate_data = data;
}

void pk_wl_set_text_cb(struct pk_wl *wl, pk_wl_text_cb cb, void *data)
{
	wl->text_cb = cb;
	wl->text_data = data;
}

void pk_wl_set_title_cb(struct pk_wl *wl, pk_wl_title_cb cb, void *data)
{
	wl->title_cb = cb;
	wl->title_data = data;
}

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
	/* Väntar callbacks på en flip som inte kommer (inget skadat, t.ex. en commit utan buffert
	 * eller en dold app): skicka dem ändå, men inte tätare än FRAME_MS så att en klient som
	 * animerar i bakgrunden inte snurrar. Är skärmen av stryps de som för dolda. */
	if (wl->asleep)
		hide_frames(wl);
	if (!wl_list_empty(&wl->frames_next) && !wl->timer_armed && !pk_display_flip_pending(wl->disp) &&
	    !pk_comp_has_damage(wl->comp)) {
		int64_t ms = FRAME_MS - (int64_t)(pk_now_us() - wl->last_frame_us) / 1000;
		wl_event_source_timer_update(wl->frame_timer, ms < 1 ? 1 : ms > FRAME_MS ? FRAME_MS : (int)ms);
		wl->timer_armed = true;
	}
	if (!wl_list_empty(&wl->frames_hidden) && !wl->hidden_armed) {
		wl_event_source_timer_update(wl->hidden_timer, HIDDEN_FRAME_MS);
		wl->hidden_armed = true;
	}
	wl_display_flush_clients(wl->dpy);
}

static void send_list(struct wl_list *l, uint64_t t_us)
{
	struct wl_resource *cb, *tmp;
	wl_resource_for_each_safe(cb, tmp, l)
	{
		wl_callback_send_done(cb, (uint32_t)(t_us / 1000));
		wl_resource_destroy(cb);
	}
}

static void send_frames(struct pk_wl *wl, uint64_t t_us)
{
	send_list(&wl->frames_next, t_us);
	wl->last_frame_us = t_us;
}

static int on_hidden_timer(void *data)
{
	struct pk_wl *wl = data;
	wl->hidden_armed = false;
	send_list(&wl->frames_hidden, pk_now_us());
	return 0;
}

static int on_frame_timer(void *data)
{
	struct pk_wl *wl = data;
	wl->timer_armed = false;
	/* Blev det en flip ändå tar den hand om dem. */
	if (!pk_display_flip_pending(wl->disp) && !pk_comp_has_damage(wl->comp))
		send_frames(wl, pk_now_us());
	return 0;
}

void pk_wl_painted(struct pk_wl *wl, uint64_t t_us)
{
	send_frames(wl, t_us);
}

void pk_wl_flip_done(struct pk_wl *wl, uint64_t t_us)
{
	send_frames(wl, t_us);
	wl_list_insert_list(&wl->frames_next, &wl->frames_later);
	wl_list_init(&wl->frames_later);
}

void pk_wl_configure(struct pk_wl *wl)
{
	/* Appytan är ny och tom: rita den ur trädet. Fingrar i den gamla gäller inte längre. */
	cancel_touches(wl);
	recompose_all(wl);
	struct cl *cl;
	wl_list_for_each(cl, &wl->clients, link)
		configure_all(cl);
}

void pk_wl_set_mouse(struct pk_wl *wl, struct wl_client *c, enum pk_mouse mode, int arg)
{
	struct cl *cl = cl_of(c);
	int lift_mm = mode == PK_MOUSE_HOVER ? arg : 0, gain = 0;
	if (mode == PK_MOUSE_PAD)
		gain = arg <= 0 ? PK_WL_PAD_GAIN : arg > PK_WL_PAD_GAIN_MAX ? PK_WL_PAD_GAIN_MAX : arg;
	if (!cl || cl->dying || (cl->mouse == mode && cl->lift_mm == lift_mm && cl->gain == gain))
		return;
	cl->mouse = mode;
	cl->lift_mm = lift_mm;
	cl->gain = gain;
	if (cl == wl->shown)
		cancel_touches(wl);
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->seats)
		if (wl_resource_get_client(r) == c)
			wl_seat_send_capabilities(r, seat_caps(cl));
}

void pk_wl_set_scale(struct pk_wl *wl, struct wl_client *c, int n)
{
	struct cl *cl = cl_of(c);
	n = n < 1 ? 1 : n > PK_WL_SCALE_MAX ? PK_WL_SCALE_MAX : n;
	if (!cl || cl->dying || cl->scale == n)
		return;
	cl->scale = n;
	cl->cfg_w = cl->cfg_h = 0; /* en dold klient får också den nya storleken */
	if (cl == wl->shown) {
		cancel_touches(wl);
		recompose_all(wl);
	}
	configure_all(cl);
}

void pk_wl_set_mouse_log(struct pk_wl *wl, FILE *f)
{
	wl->mouse_log = f;
}

/* Har den visade klienten något i listan (wl->touches, wl->pointers)? */
static bool shown_has(struct pk_wl *wl, struct wl_list *l)
{
	struct wl_resource *r;
	wl_resource_for_each(r, l)
		if (of_shown(wl, r))
			return true;
	return false;
}

static void ptr_move(struct pk_wl *wl, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	wl->ptr_x = x;
	wl->ptr_y = y;
	if (wl->click_stage) {
		wl->click_moved = true; /* klicket står still, motion hit när det är klart */
		return;
	}
	send_pointer(wl, P_MOTION, t, 0, false);
}

/* mm i bildpunkter på skärmen (pekhändelsernas och appytans). */
static int mm_px(struct pk_wl *wl, int mm)
{
	const struct pk_fb *fb = pk_display_back(wl->disp);
	return wl->w_mm > 0 ? mm * fb->w / wl->w_mm : 0;
}

/* Har ett finger rört sig (dx, dy) mm millimeter? */
static bool past_mm(struct pk_wl *wl, int dx, int dy, int mm)
{
	int64_t slop = mm_px(wl, mm);
	return (int64_t)dx * dx + (int64_t)dy * dy >= slop * slop;
}

static bool past_slop(struct pk_wl *wl, int dx, int dy)
{
	return past_mm(wl, dx, dy, PK_WL_SLOP_MM);
}

/* Avståndet d2 (bildpunkter i kvadrat) i mm. */
static double px2_mm(struct pk_wl *wl, int64_t d2)
{
	int w = pk_display_back(wl->disp)->w;
	return w > 0 ? sqrt((double)d2) * wl->w_mm / w : 0;
}

/* En gest i musläge är avgjord: en rad i loggen (pk_wl_set_mouse_log) med fingrets tid, hur
 * långt det kom från där det gick ned (ett finger) och hur länge det sedan stått still (ett
 * finger i PK_MOUSE_HOVER), och beslutet. */
static void mouse_log(struct pk_wl *wl, const struct pk_touch_event *ev, const char *what)
{
	if (!wl->mouse_log)
		return;
	int64_t dx = ev->x - wl->ptr_x0, dy = ev->y - wl->ptr_y0;
	static const char *const name[] = { [PK_MOUSE_HOVER] = "hover", [PK_MOUSE_DRAG] = "drag", [PK_MOUSE_PAD] = "styr" };
	fprintf(wl->mouse_log, "mus %s: %llu ms", name[wl->ptr_mode],
		(unsigned long long)(ev->t_us - wl->ptr_t0) / 1000);
	if (!wl->ptr_two)
		fprintf(wl->mouse_log, ", %.1f mm (längst %.1f mm)", px2_mm(wl, dx * dx + dy * dy), px2_mm(wl, wl->ptr_far2));
	if (wl->ptr_mode == PK_MOUSE_HOVER && !wl->ptr_two)
		fprintf(wl->mouse_log, ", still %llu ms", (unsigned long long)(ev->t_us - wl->ptr_at) / 1000);
	fprintf(wl->mouse_log, ": %s\n", what);
	fflush(wl->mouse_log);
}

/* Ett finger som är pekaren rörde sig till ev: längsta avståndet, och (PK_MOUSE_HOVER) var det
 * senast rörde sig PK_WL_TAP_SLOP_MM. */
static void ptr_track(struct pk_wl *wl, const struct pk_touch_event *ev)
{
	int64_t dx = ev->x - wl->ptr_x0, dy = ev->y - wl->ptr_y0;
	if (dx * dx + dy * dy > wl->ptr_far2)
		wl->ptr_far2 = dx * dx + dy * dy;
	if (past_mm(wl, ev->x - wl->ptr_ax, ev->y - wl->ptr_ay, PK_WL_TAP_SLOP_MM)) {
		wl->ptr_ax = ev->x;
		wl->ptr_ay = ev->y;
		wl->ptr_at = ev->t_us;
	}
}

/*
 * Fingret som blir pekaren gick ned på ytan s: enter där, och vänster knapp direkt utom i
 * musläge, där det avgörs av vad fingret gör sedan (mouse_ev, hover_ev). I PK_MOUSE_HOVER står
 * pekaren kanske redan på s (ingen enter då), och den flyttas dit med motion före allt annat.
 */
static void ptr_down(struct pk_wl *wl, struct surf *s, const struct pk_touch_event *ev, wl_fixed_t x, wl_fixed_t y)
{
	uint32_t t = (uint32_t)(ev->t_us / 1000);
	if (wl->ptr_surf && wl->ptr_surf != s)
		ptr_leave(wl, t); /* stod kvar på en annan yta */
	bool in = wl->ptr_surf == s;
	wl->ptr_surf = s;
	wl->ptr_x = wl->ptr_hx = x;
	wl->ptr_y = wl->ptr_hy = y;
	if (!in)
		send_pointer(wl, P_ENTER, t, 0, false);
	if (wl->ptr_mode == PK_MOUSE_OFF) {
		send_pointer(wl, P_BUTTON, t, BTN_LEFT, true);
		return;
	}
	if (wl->ptr_mode == PK_MOUSE_HOVER)
		send_pointer(wl, P_MOTION, t, 0, false);
	wl->ptr_moved = wl->ptr_right = wl->ptr_two = wl->ptr_done = false;
	wl->ptr_x0 = wl->ptr_sx = wl->ptr_ax = ev->x;
	wl->ptr_y0 = wl->ptr_sy = wl->ptr_ay = ev->y;
	wl->ptr_t0 = wl->ptr_at = wl->ptr_st = ev->t_us;
	wl->ptr_far2 = 0;
	wl_event_source_timer_update(wl->long_timer, PK_WL_LONG_PRESS_MS);
}

/* Långt tryck utan rörelse (och med ett finger): högerklick där pekaren är (en gång per tryck). */
static void long_press(struct pk_wl *wl, uint32_t t)
{
	if (wl->ptr_slot < 0 || !wl->ptr_mode || wl->ptr_moved || wl->ptr_right || wl->ptr_two)
		return;
	wl->ptr_right = true;
	wl_event_source_timer_update(wl->long_timer, 0);
	if (wl->ptr_mode == PK_MOUSE_PAD) {
		wl->ptr_x = wl->ptr_hx; /* inte där darret tog pekaren */
		wl->ptr_y = wl->ptr_hy;
	}
	click(wl, t, BTN_RIGHT);
}

static int on_long_timer(void *data)
{
	long_press(data, now_ms());
	return 0;
}

/*
 * PK_MOUSE_DRAG efter DOWN: rör sig fingret PK_WL_SLOP_MM blir det ett drag (vänster ned där
 * fingret gick ned, sedan pekaren efter fingret); ligger det still PK_WL_LONG_PRESS_MS blir det
 * ett högerklick; släpps det före båda blir det ett vänsterklick där det gick ned.
 */
static void mouse_ev(struct pk_wl *wl, const struct pk_touch_event *ev, wl_fixed_t x, wl_fixed_t y)
{
	uint32_t t = (uint32_t)(ev->t_us / 1000);
	if (!wl->ptr_moved && ev->t_us >= wl->ptr_t0 + PK_WL_LONG_PRESS_MS * 1000ull)
		long_press(wl, t); /* timern har inte hunnit (eller tiden i händelsen ligger före) */
	if (ev->type == PK_TOUCH_UP) {
		if (!wl->ptr_moved && !wl->ptr_right)
			click(wl, t, BTN_LEFT);
		mouse_log(wl, ev, wl->ptr_right ? "högerklick" : wl->ptr_moved ? "drag" : "klick");
		return;
	}
	ptr_track(wl, ev);
	if (!wl->ptr_moved) {
		if (!past_slop(wl, ev->x - wl->ptr_x0, ev->y - wl->ptr_y0))
			return; /* pekaren står kvar där fingret gick ned */
		wl->ptr_moved = true;
		wl_event_source_timer_update(wl->long_timer, 0);
		if (!wl->ptr_right)
			send_pointer(wl, P_BUTTON, t, BTN_LEFT, true);
	}
	ptr_move(wl, t, x, y);
}

/* PK_MOUSE_HOVER: ett andra finger gick ned medan det första ligger. Inget långt tryck längre;
 * rörelse räknas från var fingrarna är nu. */
static void two_down(struct pk_wl *wl, const struct pk_touch_event *ev)
{
	wl->ptr_slot2 = ev->slot;
	wl->ptr_x2 = ev->x;
	wl->ptr_y2 = ev->y;
	wl->ptr_x0 = wl->ptr_sx;
	wl->ptr_y0 = wl->ptr_sy;
	wl->ptr_two = true;
	wl->ptr_moved = false;
	wl_event_source_timer_update(wl->long_timer, 0);
}

/* PK_MOUSE_HOVER, ett finger lyftes (ev): vänsterklick om trycket var kort och fingret inte rört
 * sig, eller rört sig men sedan stått still PK_WL_STILL_MS. PK_MOUSE_PAD: bara det första, och
 * där pekaren stod när fingret gick ned. */
static void hover_up(struct pk_wl *wl, const struct pk_touch_event *ev, uint32_t t)
{
	const char *what = "svep";
	bool tap = false;
	if (wl->ptr_right)
		what = "högerklick";
	else if (ev->t_us >= wl->ptr_t0 + PK_WL_TAP_MS * 1000ull)
		what = wl->ptr_moved ? "svep" : "för långt för klick";
	else if (!wl->ptr_moved)
		what = "klick", tap = true;
	else if (wl->ptr_mode != PK_MOUSE_PAD && ev->t_us >= wl->ptr_at + PK_WL_STILL_MS * 1000ull)
		what = "svep, still sedan: klick", tap = true;
	if (tap && wl->ptr_mode == PK_MOUSE_PAD) {
		wl->ptr_x = wl->ptr_hx;
		wl->ptr_y = wl->ptr_hy;
	}
	if (tap)
		click(wl, t, BTN_LEFT);
	mouse_log(wl, ev, what);
}

static wl_fixed_t clamp_fixed(double v, int max)
{
	return v < 0 ? 0 : v > max ? wl_fixed_from_int(max) : wl_fixed_from_double(v);
}

/*
 * PK_MOUSE_PAD: det första fingret har rört sig från (ptr_sx, ptr_sy) till ev. Pekarens nya läge
 * (*x, *y): förflyttningen gånger faktorn och accelerationen efter fingrets fart, inom appytan.
 * Skärmens och appytans bildpunkter är lika stora (pk_surface_from_screen flyttar bara).
 */
static void pad_target(struct pk_wl *wl, const struct pk_touch_event *ev, wl_fixed_t *x, wl_fixed_t *y)
{
	const struct pk_surface *app = &wl->comp->surf[PK_SURF_APP];
	int n = shown_scale(wl), dx = ev->x - wl->ptr_sx, dy = ev->y - wl->ptr_sy;
	uint64_t dt = ev->t_us > wl->ptr_st ? ev->t_us - wl->ptr_st : 0;
	double v = dt ? px2_mm(wl, (int64_t)dx * dx + (int64_t)dy * dy) * 1e6 / dt : 0;
	double g = wl->ptr_gain / 10.0 * fmin(1 + v / PK_WL_PAD_ACCEL_MMS, PK_WL_PAD_ACCEL_MAX) / n;
	*x = clamp_fixed(wl_fixed_to_double(wl->ptr_x) + dx * g, app->rect.w / n - 1);
	*y = clamp_fixed(wl_fixed_to_double(wl->ptr_y) + dy * g, app->rect.h / n - 1);
}

/*
 * PK_MOUSE_HOVER och PK_MOUSE_PAD efter DOWN, för båda fingrarna (x, y: pekarens läge om det är
 * det första). Ett finger: pekaren följer det; kort tryck utan rörelse = vänsterklick, långt =
 * högerklick. Två: rör sig något PK_WL_SLOP_MM går vänster ned och pekaren följer det första;
 * lyfts ett av dem går vänster upp, eller blir det ett högerklick om inget rört sig. Sedan är
 * gesten slut. I PK_MOUSE_PAD följer pekaren det första fingret relativt (pad_target).
 */
static void hover_ev(struct pk_wl *wl, const struct pk_touch_event *ev, wl_fixed_t x, wl_fixed_t y)
{
	uint32_t t = (uint32_t)(ev->t_us / 1000);
	bool first = ev->slot == wl->ptr_slot;
	if (first) {
		if (wl->ptr_mode == PK_MOUSE_PAD && ev->type == PK_TOUCH_MOTION)
			pad_target(wl, ev, &x, &y);
		wl->ptr_sx = ev->x;
		wl->ptr_sy = ev->y;
		wl->ptr_st = ev->t_us;
	}
	if (wl->ptr_two) {
		if (wl->ptr_done)
			return;
		if (ev->type == PK_TOUCH_UP) {
			wl->ptr_done = true;
			if (wl->ptr_left)
				send_pointer(wl, P_BUTTON, t, BTN_LEFT, false);
			else if (!wl->ptr_moved)
				click(wl, t, BTN_RIGHT);
			mouse_log(wl, ev, wl->ptr_moved ? "två fingrar, drag" : "två fingrar, högerklick");
			return;
		}
		if (!wl->ptr_moved) {
			int dx = ev->x - (first ? wl->ptr_x0 : wl->ptr_x2), dy = ev->y - (first ? wl->ptr_y0 : wl->ptr_y2);
			if (!past_slop(wl, dx, dy))
				return;
			wl->ptr_moved = true;
			send_pointer(wl, P_BUTTON, t, BTN_LEFT, true);
		}
		if (first)
			ptr_move(wl, t, x, y);
		return;
	}
	if (!wl->ptr_moved && ev->t_us >= wl->ptr_t0 + PK_WL_LONG_PRESS_MS * 1000ull)
		long_press(wl, t); /* som i mouse_ev */
	if (ev->type == PK_TOUCH_UP) {
		hover_up(wl, ev, t);
		return;
	}
	ptr_track(wl, ev);
	if (!wl->ptr_moved && past_mm(wl, ev->x - wl->ptr_x0, ev->y - wl->ptr_y0, PK_WL_TAP_SLOP_MM)) {
		wl->ptr_moved = true;
		wl_event_source_timer_update(wl->long_timer, 0);
	}
	ptr_move(wl, t, x, y);
}

bool pk_wl_touch(struct pk_wl *wl, const struct pk_touch_event *ev)
{
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return false;
	if (ev->type == PK_TOUCH_DOWN)
		finish_click(wl); /* ett nytt finger: klicket före görs klart först */
	struct surf *s = shown_top(wl);
	const struct pk_surface *app = &wl->comp->surf[PK_SURF_APP], *kbd = &wl->comp->surf[PK_SURF_KBD];
	bool touch = wl->shown && !wl->shown->mouse && shown_has(wl, &wl->touches);
	if (ev->type == PK_TOUCH_DOWN) {
		struct pk_rect pt = { ev->x, ev->y, 1, 1 };
		if (!s || !s->has_content || !app->visible || !pk_rect_contains(app->rect, pt) ||
		    (kbd->visible && pk_rect_contains(kbd->rect, pt)))
			return false;
		/* Utan wl_touch kan klienten bara få trycket som pekare, ett finger i taget (två i
		 * PK_MOUSE_HOVER); går inte det heller är trycket skalets. */
		bool second = wl->ptr_slot >= 0 && wl->ptr_slot2 < 0 && !wl->ptr_two &&
			      (wl->ptr_mode == PK_MOUSE_HOVER || wl->ptr_mode == PK_MOUSE_PAD);
		if (!touch && (!shown_has(wl, &wl->pointers) || (wl->ptr_slot >= 0 && !second) ||
			       (wl->ptr_slot < 0 && wl->ptr_slot2 >= 0)))
			return false;
		wl->owned[ev->slot] = true;
		if (!touch && second) {
			two_down(wl, ev);
			return true;
		}
		if (!touch) {
			wl->ptr_slot = ev->slot;
			wl->ptr_left = false;
			wl->ptr_mode = wl->shown->mouse;
			wl->ptr_lift = wl->ptr_mode == PK_MOUSE_HOVER ? mm_px(wl, wl->shown->lift_mm) : 0;
			wl->ptr_gain = wl->shown->gain;
		}
	} else if (!wl->owned[ev->slot]) {
		return false;
	}
	uint32_t t = (uint32_t)(ev->t_us / 1000);
	int ax, ay, n = shown_scale(wl);
	pk_surface_from_screen(app, ev->x, ev->y, &ax, &ay);
	if (ev->slot == wl->ptr_slot)
		ay = ay > wl->ptr_lift ? ay - wl->ptr_lift : 0; /* '|mus=N': pekaren ovanför fingret */
	wl_fixed_t x = wl_fixed_from_int(ax) / n, y = wl_fixed_from_int(ay) / n;
	if (ev->slot == wl->ptr_slot && ev->type == PK_TOUCH_DOWN && wl->ptr_mode == PK_MOUSE_PAD) {
		/* Pekaren står kvar (inom appytan, som kan ha bytt storlek), första gången mitt i. */
		if (!wl->ptr_placed) {
			wl->ptr_x = wl_fixed_from_int(app->rect.w / n / 2);
			wl->ptr_y = wl_fixed_from_int(app->rect.h / n / 2);
			wl->ptr_placed = true;
		}
		x = clamp_fixed(wl_fixed_to_double(wl->ptr_x), app->rect.w / n - 1);
		y = clamp_fixed(wl_fixed_to_double(wl->ptr_y), app->rect.h / n - 1);
	}
	if (ev->slot == wl->ptr_slot2) {
		hover_ev(wl, ev, x, y);
		if (ev->type == PK_TOUCH_UP) {
			wl->owned[ev->slot] = false;
			wl->ptr_slot2 = -1;
		}
		return true;
	}
	if (ev->slot == wl->ptr_slot) {
		if (ev->type == PK_TOUCH_DOWN)
			ptr_down(wl, s, ev, x, y);
		else if (wl->ptr_mode == PK_MOUSE_HOVER || wl->ptr_mode == PK_MOUSE_PAD)
			hover_ev(wl, ev, x, y);
		else if (wl->ptr_mode == PK_MOUSE_DRAG)
			mouse_ev(wl, ev, x, y);
		else if (ev->type == PK_TOUCH_MOTION)
			ptr_move(wl, t, x, y);
		if (ev->type == PK_TOUCH_UP) {
			wl->owned[ev->slot] = false;
			end_pointer(wl, t, wl->ptr_mode == PK_MOUSE_HOVER || wl->ptr_mode == PK_MOUSE_PAD);
		}
		return true;
	}
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->touches)
	{
		if (!of_shown(wl, r))
			continue;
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

int pk_wl_send_key(struct pk_wl *wl, uint32_t keysym, uint32_t extra_mods)
{
	uint32_t code, mods;
	if (!shown_top(wl) || !pk_keymap_lookup(keysym, &code, &mods))
		return -1;
	mods |= extra_mods;
	uint32_t t = now_ms();
	struct wl_resource *r;
	wl_resource_for_each(r, &wl->keyboards)
	{
		if (!of_shown(wl, r))
			continue;
		/* Ctrl som en riktig Control_L-nedtryckning: SDL tar inte Ctrl ur modifiers ensamt. */
		if (extra_mods & PK_MOD_CTRL)
			wl_keyboard_send_key(r, wl_display_next_serial(wl->dpy), t, KEY_LEFTCTRL, WL_KEYBOARD_KEY_STATE_PRESSED);
		if (mods)
			wl_keyboard_send_modifiers(r, wl_display_next_serial(wl->dpy), mods, 0, 0, 0);
		wl_keyboard_send_key(r, wl_display_next_serial(wl->dpy), t, code, WL_KEYBOARD_KEY_STATE_PRESSED);
		wl_keyboard_send_key(r, wl_display_next_serial(wl->dpy), t, code, WL_KEYBOARD_KEY_STATE_RELEASED);
		if (extra_mods & PK_MOD_CTRL)
			wl_keyboard_send_key(r, wl_display_next_serial(wl->dpy), t, KEY_LEFTCTRL, WL_KEYBOARD_KEY_STATE_RELEASED);
		if (mods)
			wl_keyboard_send_modifiers(r, wl_display_next_serial(wl->dpy), 0, 0, 0, 0);
	}
	return 0;
}

int pk_wl_send_keysym(struct pk_wl *wl, uint32_t keysym)
{
	return pk_wl_send_key(wl, keysym, 0);
}

int pk_wl_send_utf8(struct pk_wl *wl, const char *utf8)
{
	int ret = shown_top(wl) ? 0 : -1;
	for (uint32_t cp; shown_top(wl) && (cp = pk_utf8_next(&utf8));)
		if (pk_wl_send_keysym(wl, pk_keysym_from_cp(cp)))
			ret = -1;
	return ret;
}
