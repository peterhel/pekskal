/*
 * Liten Wayland-testklient (libwayland-client) för test_wl. Egen fil eftersom server- och
 * klienthuvudena krockar. Allt är icke-blockerande: testet pumpar klient och server i tur och
 * ordning i samma tråd.
 */
#ifndef PK_TEST_WL_CLIENT_H
#define PK_TEST_WL_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#define TC_MAX_EV 32
#define TC_WINDOWS 4
#define TC_RING 3

/* tc_connect_fd_flags */
#define TC_NO_TOUCH 1 /* be inte om wl_touch */
#define TC_DMABUF_V3 2 /* bind zwp_linux_dmabuf_v1 version 3 (annars 4) */
#define TC_POINTER 4   /* be om wl_pointer; dess händelser hamnar i touch[] som TC_P_* */

/* TC_P_BUTTON: id = 1 nedtryckt, 0 släppt för BTN_LEFT; 3 och 2 för BTN_RIGHT; andra knappar -1. */
enum { TC_DOWN, TC_MOTION, TC_UP, TC_FRAME, TC_CANCEL, TC_P_ENTER, TC_P_LEAVE, TC_P_MOTION, TC_P_BUTTON, TC_P_FRAME };

/* Det klienten har sett. */
struct tc_state {
	bool globals; /* compositor, shm, wm_base, seat, output bundna */
	uint32_t seat_caps;
	bool subcompositor, data_device_manager, decoration_manager; /* foot kräver de två första */
	int deco_mode; /* senaste zxdg_toplevel_decoration_v1.configure, 0 = ingen */
	bool activation; /* xdg_activation_v1 bunden */
	char token[64];  /* senaste xdg_activation_token_v1.done */
	int tokens;      /* antal done */
	int configures;
	int cfg_w, cfg_h;
	bool activated; /* senaste toplevel-configure hade ACTIVATED */
	bool fullscreen, maximized; /* … FULLSCREEN, MAXIMIZED */
	int closes;     /* xdg_toplevel.close */
	int frames_done;
	int releases;
	int out_w_mm, out_h_mm, mode_w, mode_h, out_done;
	int keymap_size;
	bool keymap_ok; /* kunde mappas och innehåller åäö */
	int enters, leaves;
	int popup_configures, popup_done;
	bool popup_done_first; /* popup_done kom före popupens configure (fel) */
	struct {
		int type, id;
		double x, y;
	} touch[TC_MAX_EV];
	int ntouch;
	struct {
		uint32_t key, pressed, mods; /* mods = depressed vid tillfället */
	} key[TC_MAX_EV];
	int nkey;
	uint32_t mods;
	/* zwp_linux_dmabuf_v1 */
	int dmabuf_version;   /* bunden version, 0 = ingen global */
	int dmabuf_modifiers; /* version 3: modifier-händelser med LINEAR */
	int fb_done;          /* feedback.done */
	int fb_formats;       /* index i senaste tranchen */
	int fb_table_linear;  /* par i format-tabellen med LINEAR */
	bool fb_table_xrgb;   /* XRGB8888 finns i tabellen */
	uint64_t fb_main_dev;
	int dmabuf_created, dmabuf_failed;
	/* zwp_text_input_v3 */
	bool text_manager;            /* zwp_text_input_manager_v3 bunden */
	int text_enters, text_leaves; /* textfältets enter och leave */
	bool viewporter;              /* wp_viewporter bunden */
};

/* En dmabuf-buffert ur en memfd. Nollor ger standard: XRGB8888, LINEAR, stride w*4, offset 0,
 * fd precis stor nog, plan 0, create_immed av, hela bufferten skadad. */
struct tc_dmabuf {
	int w, h;
	uint32_t argb;   /* pixlarnas värde i minnet */
	uint32_t format; /* 0 = XRGB8888 */
	uint64_t modifier;
	int stride, offset;
	long size;       /* fd:ns storlek, 0 = offset + stride * h */
	int plane;       /* index för första add */
	int extra_plane; /* 0 = inget, annars ett andra add med index extra_plane - 1 */
	uint32_t flags;
	bool immed;      /* create_immed, annars create och attach när created kommer */
	bool sub;        /* på underytan i stället för fönstret */
	int dx, dy, dw, dh; /* skadat, dw = 0: hela */
};

struct tc;

/* Anslut och be om registret. Fortsätt med tc_pump-loop i testet tills st.globals. */
struct tc *tc_connect(const char *socket, struct tc_state *st);
/* Samma, på en redan ansluten fd (socketpair). */
struct tc *tc_connect_fd(int fd, struct tc_state *st);
struct tc *tc_connect_fd_flags(int fd, struct tc_state *st, int flags);
void tc_disconnect(struct tc *c);
/* Skicka det köade. */
void tc_flush(struct tc *c);
/* Läs och kör det som kommit, utan att vänta. -1 om anslutningen är död. */
int tc_read(struct tc *c);
/* Protokollfel/errno från libwayland-client, 0 om inget. */
int tc_error(struct tc *c);
/* Fönstret (0..TC_WINDOWS-1) som följande anrop gäller; 0 från början. */
void tc_select(struct tc *c, int win);
/* wl_surface + xdg_surface + xdg_toplevel med titeln "test", commit utan buffert. */
void tc_make_toplevel(struct tc *c);
/* xdg_toplevel.set_title / set_app_id på fönstret. */
void tc_set_title(struct tc *c, const char *title);
void tc_set_app_id(struct tc *c, const char *app_id);
/* Ny shm-buffert w x h fylld med argb; damage (x, y, dw, dh), frame-callback, commit. */
void tc_draw(struct tc *c, int w, int h, uint32_t argb, int x, int y, int dw, int dh);
/* Samma buffert som senaste tc_draw igen (den får inte ha släppts), commit. */
void tc_recommit(struct tc *c);
/* xdg_toplevel.set_fullscreen (på klientens wl_output) eller unset_fullscreen. */
void tc_fullscreen(struct tc *c, bool on);
/* frame-callback och commit utan ny buffert. */
void tc_frame_commit(struct tc *c);
/* frame-callback utan commit. */
void tc_frame_request(struct tc *c);
/* attach(NULL) + commit: fönstret döljs (så gör Qt med dialoger). */
void tc_attach_null(struct tc *c);
/* Förstör toplevel, xdg_surface och wl_surface. */
void tc_destroy_window(struct tc *c);
/* Förstör bara xdg_surface (protokollfel: toplevel lever). */
void tc_destroy_xdg_surface_only(struct tc *c);
/* En popup på en egen yta med fönstret som förälder, commit utan buffert. */
void tc_make_popup(struct tc *c);
/* Commit på fönstret utan något nytt (t.ex. för att en underytas position ska gälla). */
void tc_commit(struct tc *c);
/* Be om server-side dekoration för fönstret (set_mode = skicka också set_mode). */
void tc_decorate(struct tc *c);
void tc_decorate_mode(struct tc *c, bool set_mode);
/* xdg_activation_v1: be om en token (med serienummer, app_id och fönstret som yta; twice = commit
 * två gånger, protokollfel); den hamnar i st.token. activate med token för fönstret. */
void tc_get_token(struct tc *c, bool twice);
void tc_activate(struct tc *c, const char *token);
/* zwp_text_input_v3 för sätet (ett per klient). enable med content_type purpose (och en
 * markörruta) + commit; disable + commit. */
void tc_text_input(struct tc *c);
void tc_text_enable(struct tc *c, uint32_t purpose);
void tc_text_disable(struct tc *c);
/* Urklipp som foot gör vid start: data_device för sätet, en källa, set_selection. */
void tc_use_clipboard(struct tc *c);
/* En underyta till fönstret (en per test). Positionen gäller från fönstrets nästa commit. */
void tc_sub_create(struct tc *c);
void tc_sub_position(struct tc *c, int x, int y);
void tc_sub_draw(struct tc *c, int w, int h, uint32_t argb);
/* Samma men bara (x, y, dw, dh) skadat. */
void tc_sub_draw_part(struct tc *c, int w, int h, uint32_t argb, int x, int y, int dw, int dh);
void tc_sub_place(struct tc *c, bool above_parent);
void tc_sub_destroy(struct tc *c);
/* attach(NULL) + commit på underytan. */
void tc_sub_attach_null(struct tc *c);
/* En underyta till underytan (barnbarn till fönstret) på (x, y), med en bild w x h. */
void tc_sub2_create(struct tc *c, int x, int y, int w, int h, uint32_t argb);
/* xdg_wm_base.get_xdg_surface på underytan (protokollfel). */
void tc_sub_get_xdg_surface(struct tc *c);
/* get_default_feedback (surface = false) eller get_surface_feedback för fönstret. */
void tc_dmabuf_feedback(struct tc *c, bool surface);
/* Ny dmabuf-buffert enligt d, attach + damage + frame + commit (när den finns). */
void tc_dmabuf_draw(struct tc *c, const struct tc_dmabuf *d);
/* En ring om TC_RING dmabuf-buffertar w x h (XRGB8888, create_immed) som återanvänds, som en
 * EGL-klients swapchain. -1 vid fel. */
int tc_ring_create(struct tc *c, int w, int h);
/* Pixlarna i nästa lediga buffert (stride w), NULL om alla väntar på release. */
uint32_t *tc_ring_next(struct tc *c);
/* Den buffert tc_ring_next gav: attach, damage_buffer (dx, dy, dw, dh), frame, commit. Den är
 * upptagen tills release. */
void tc_ring_commit(struct tc *c, int dx, int dy, int dw, int dh);
/* Antal buffertar i ringen som servern inte släppt. */
int tc_ring_busy(struct tc *c);
/* wp_viewport för fönstret (skapas första gången): källa (sx, sy, sw, sh; -1 = ingen) och mål
 * (dw x dh; -1 = inget). Gäller från nästa commit. */
void tc_viewport(struct tc *c, double sx, double sy, double sw, double sh, int dw, int dh);
void tc_viewport_destroy(struct tc *c);
/* Två viewports för fönstret (protokollfel). */
void tc_viewport_twice(struct tc *c);
/* Ny shm-buffert w x h där (i, j) är TC_PATTERN(base, i, j); skadat (x, y, dw, dh) med
 * damage_buffer, eller wl_surface.damage (ytans koordinater) om surface_damage; frame, commit. */
#define TC_PATTERN(base, i, j) (((base) + ((uint32_t)(j) << 12 | (uint32_t)(i))) & 0xffffff)
void tc_draw_pattern(struct tc *c, int w, int h, uint32_t base, int x, int y, int dw, int dh, bool surface_damage);
/* Protokollfelets kod och gränssnitt (NULL om inget). */
uint32_t tc_protocol_error(struct tc *c, const char **iface);

#endif
