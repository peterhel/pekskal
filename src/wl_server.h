/*
 * Wayland-server i samma process, för en enda klient i appytan (PK_SURF_APP).
 * wl_compositor, wl_shm (ARGB8888/XRGB8888), wl_output, xdg_wm_base med en toplevel som alltid
 * får appytans storlek, wl_seat med wl_touch och wl_keyboard. Klient nummer två får ett
 * protokollfel och kopplas bort.
 *
 * Koppling i main: pk_wl_fd i loopen med pk_wl_dispatch, pk_wl_flush i prepare (efter flip),
 * pk_wl_flip_done från flip-callbacken, pk_wl_touch först i touch-callbacken.
 */
#ifndef PK_WL_SERVER_H
#define PK_WL_SERVER_H

#include <stdbool.h>
#include <stdint.h>

#include "display.h"
#include "surface.h"
#include "touch.h"

struct pk_wl;
struct wl_client;

/* mapped: klientens toplevel har fått (true) eller tappat (false) sitt innehåll. */
typedef void (*pk_wl_map_cb)(void *data, bool mapped);
/* Klientens fönster fick en ny bild i appytan (t_us = CLOCK_MONOTONIC). */
typedef void (*pk_wl_commit_cb)(void *data, uint64_t t_us);

/*
 * Starta servern. Appytan i comp ska vara allokerad; dess storlek blir toplevelns.
 * w_mm x h_mm skickas i wl_output. NULL vid fel.
 */
struct pk_wl *pk_wl_create(struct pk_comp *comp, struct pk_display *disp, int w_mm, int h_mm);
void pk_wl_destroy(struct pk_wl *wl);

/* Lyssna på socket i XDG_RUNTIME_DIR; NULL = första lediga wayland-N. -1 vid fel. */
int pk_wl_listen(struct pk_wl *wl, const char *socket);
/*
 * Som skalet startar: utan begärd socket (NULL) och utan XDG_RUNTIME_DIR (root under systemd
 * eller sudo) lyssnar servern inte alls och klienter kommer bara via app-rutans WAYLAND_SOCKET.
 * 0 = lyssnar, 1 = ingen socket, -1 = fel (begärd socket eller runtime-katalog som inte gick).
 */
int pk_wl_listen_default(struct pk_wl *wl, const char *socket);
/* Socketnamnet (värdet för WAYLAND_DISPLAY), "" innan pk_wl_listen. */
const char *pk_wl_socket(const struct pk_wl *wl);
/* Ta in en klient på en redan ansluten fd (socketpair, WAYLAND_SOCKET). Servern äger fd:n.
 * NULL vid fel. Finns redan en klient får den nya ett protokollfel och kopplas bort. */
struct wl_client *pk_wl_add_client_fd(struct pk_wl *wl, int fd);
void pk_wl_set_map_cb(struct pk_wl *wl, pk_wl_map_cb cb, void *data);
void pk_wl_set_commit_cb(struct pk_wl *wl, pk_wl_commit_cb cb, void *data);
/* Är en klient ansluten (med eller utan fönster)? */
bool pk_wl_has_client(const struct pk_wl *wl);
/* En timer i wayland-loopen (som pk_wl_fd väcker): cb körs när den löper ut. */
struct wl_event_source;
struct wl_event_source *pk_wl_add_timer(struct pk_wl *wl, int (*cb)(void *data), void *data);
/* Har klienten ett fönster med innehåll i appytan? */
bool pk_wl_mapped(const struct pk_wl *wl);

/* fd att polla; pk_wl_dispatch när den är läsbar. Blockerar aldrig. */
int pk_wl_fd(const struct pk_wl *wl);
void pk_wl_dispatch(struct pk_wl *wl);
/* Skicka det som köats till klienten. Anropas före poll. */
void pk_wl_flush(struct pk_wl *wl);
/* En flip landade: frame-callbacks för det som nu syns skickas. */
void pk_wl_flip_done(struct pk_wl *wl, uint64_t t_us);
/* Appytan har bytt storlek (pk_surface_alloc): skicka en ny configure. */
void pk_wl_configure(struct pk_wl *wl);

/*
 * Pek i skärmkoordinater. true = händelsen gick till klienten och skalet ska låta bli den.
 * DOWN tas bara om appytan syns, punkten ligger i den och inte under en synlig
 * tangentbordsyta; MOTION/UP följer det finger som togs.
 */
bool pk_wl_touch(struct pk_wl *wl, const struct pk_touch_event *ev);

/*
 * Tangenttryck (press + release, med shift/AltGr runt om) till klienten med fokus.
 * 0 om allt gick fram; -1 om ingen klient har fokus eller något tecken saknas i kartan
 * (de som finns skickas ändå).
 */
int pk_wl_send_utf8(struct pk_wl *wl, const char *utf8);
int pk_wl_send_keysym(struct pk_wl *wl, uint32_t keysym);

#endif
