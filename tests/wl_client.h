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

enum { TC_DOWN, TC_MOTION, TC_UP, TC_FRAME, TC_CANCEL };

/* Det klienten har sett. */
struct tc_state {
	bool globals; /* compositor, shm, wm_base, seat, output bundna */
	int configures;
	int cfg_w, cfg_h;
	int frames_done;
	int releases;
	int out_w_mm, out_h_mm, mode_w, mode_h;
	int keymap_size;
	bool keymap_ok; /* kunde mappas och innehåller åäö */
	int enters;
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
};

struct tc;

/* Anslut och be om registret. Fortsätt med tc_pump-loop i testet tills st.globals. */
struct tc *tc_connect(const char *socket, struct tc_state *st);
/* Samma, på en redan ansluten fd (socketpair). */
struct tc *tc_connect_fd(int fd, struct tc_state *st);
void tc_disconnect(struct tc *c);
/* Skicka det köade. */
void tc_flush(struct tc *c);
/* Läs och kör det som kommit, utan att vänta. -1 om anslutningen är död. */
int tc_read(struct tc *c);
/* Protokollfel/errno från libwayland-client, 0 om inget. */
int tc_error(struct tc *c);
/* wl_surface + xdg_surface + xdg_toplevel, commit utan buffert. */
void tc_make_toplevel(struct tc *c);
/* Ny shm-buffert w x h fylld med argb; damage (x, y, dw, dh), frame-callback, commit. */
void tc_draw(struct tc *c, int w, int h, uint32_t argb, int x, int y, int dw, int dh);

#endif
