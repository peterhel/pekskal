/*
 * Wayland-server i samma process för appytan (PK_SURF_APP). wl_compositor, wl_shm
 * (ARGB8888/XRGB8888), wl_output, xdg_wm_base med toplevels som alltid får appytans storlek
 * (MAXIMIZED, eller FULLSCREEN efter set_fullscreen), zwp_text_input_v3 (pk_wl_set_text_cb),
 * wl_seat med wl_touch, wl_keyboard och wl_pointer (bara för klienter utan wl_touch: ett finger
 * blir vänster musknapp, med enter före och leave efter varje tryck; i musläge, pk_wl_set_mouse,
 * en pekare som svävar, klick, högerklick och drag), xdg_activation_v1 (pk_wl_set_activate_cb), wp_viewporter (en
 * mindre buffert skalas upp till ytans storlek, pk_wl_set_scale gör samma för en hel klient) och
 * zwp_linux_dmabuf_v1 om pk_wl_enable_dmabuf (wl_dmabuf.h).
 *
 * Servern vet inget om vridning: skärmen vrids i kompositorn (surface.h), och den visade klienten
 * får appytans storlek, liggande eller stående, och pek i appytans koordinater. En dold klient
 * behåller den storlek den senast fick tills den visas igen.
 *
 * Flera klienter samtidigt, men bara en visad (pk_wl_show): den ritas i appytan, har ACTIVATED
 * och tangentbordsfokus och får pek. De dolda får inga bilder kopierade (bara den senaste
 * bufferten sparas, osläppt, tills de visas igen) och sina frame-callbacks högst en gång per
 * sekund.
 *
 * Koppling i main: pk_wl_fd i loopen med pk_wl_dispatch, pk_wl_flush i prepare (efter flip),
 * pk_wl_painted efter målningen, pk_wl_flip_done från flip-callbacken, pk_wl_touch först i
 * touch-callbacken.
 */
#ifndef PK_WL_SERVER_H
#define PK_WL_SERVER_H

#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <sys/types.h>

#include "display.h"
#include "surface.h"
#include "touch.h"

/* Musläge: ett tryck som ligger still så här länge blir ett högerklick; ett som rör sig så här
 * långt har rört sig (ett drag, eller i PK_MOUSE_HOVER med två fingrar). PK_MOUSE_HOVER med ett
 * finger: ett tryck som släpps innan PK_WL_TAP_MS och inte rört sig PK_WL_TAP_SLOP_MM är ett
 * klick, och ett kort svep också om fingret stod still (inom PK_WL_TAP_SLOP_MM) de sista
 * PK_WL_STILL_MS. Ett klick i musläge (båda): motion, knappen ned PK_WL_CLICK_GAP_MS senare (en
 * bildruta) och upp PK_WL_CLICK_HOLD_MS efter det, så att en klient som läser knappens tillstånd
 * en gång per bildruta (Beneath a Steel Skys kontrollpanel) ser den nere. PK_WL_LIFT_MM:
 * '|mus=höjd'. PK_MOUSE_PAD: fingrets förflyttning gånger faktorn (tiondelar, PK_WL_PAD_GAIN utan
 * ':F', högst PK_WL_PAD_GAIN_MAX), och gånger 1 + v / PK_WL_PAD_ACCEL_MMS där v är fingrets fart
 * i mm/s, högst PK_WL_PAD_ACCEL_MAX gånger. */
#define PK_WL_LONG_PRESS_MS 500
#define PK_WL_SLOP_MM 3
#define PK_WL_TAP_MS 450
#define PK_WL_TAP_SLOP_MM 5
#define PK_WL_STILL_MS 150
#define PK_WL_CLICK_GAP_MS 16
#define PK_WL_CLICK_HOLD_MS 100
#define PK_WL_LIFT_MM 10
#define PK_WL_LIFT_MAX_MM 40
#define PK_WL_PAD_GAIN 10
#define PK_WL_PAD_GAIN_MAX 50
#define PK_WL_PAD_ACCEL_MMS 200
#define PK_WL_PAD_ACCEL_MAX 1 /* ingen acceleration: pekaren följer fingret 1:1 (Peter 2026-12-24) */

/* Musläge för en klient (pk_wl_set_mouse). */
enum pk_mouse {
	PK_MOUSE_OFF,
	PK_MOUSE_HOVER, /* '|mus': svep flyttar pekaren, tryck klickar */
	PK_MOUSE_DRAG,  /* '|mus=drag': svep drar med vänster knapp nere */
	PK_MOUSE_PAD,   /* '|mus=styr': styrplatta, svep flyttar pekaren relativt */
};

struct pk_wl;
struct wl_client;

/* mapped: klientens toplevel har fått (true) eller tappat (false) sitt innehåll. */
typedef void (*pk_wl_map_cb)(void *data, struct wl_client *c, bool mapped);
/* En klient anslöt (connected; via socketen eller pk_wl_add_client_fd, innan den returnerar)
 * eller gick. */
typedef void (*pk_wl_client_cb)(void *data, struct wl_client *c, bool connected);
/* Klienten satte titel eller app_id (xdg_toplevel.set_title/set_app_id, på någon av sina
 * toplevels; den senaste gäller). Båda som de är nu, "" = inte satt; högst PK_WL_TITLE_MAX - 1 byte. */
#define PK_WL_TITLE_MAX 128
typedef void (*pk_wl_title_cb)(void *data, struct wl_client *c, const char *title, const char *app_id);
/*
 * xdg_activation_v1: klienten c vill visa en av sina ytor (xdg_activation_v1.activate). trusted:
 * med en token som servern delat ut till den klient som då var visad, medan skärmen var på, för
 * högst PK_WL_TOKEN_MS sedan och inte använd förut, eller c:s egen startnyckel
 * (pk_wl_launch_token); annars (ingen sådan token, eller en som en dold klient bett om) false.
 * launch: tokenen var c:s startnyckel (då är trusted också sann). Skalet bestämmer; true = klienten visas (eller visades redan), och
 * är ytan en toplevel blir den klientens aktiva.
 */
#define PK_WL_TOKEN_MS 10000
#define PK_WL_LAUNCH_TOKEN_MS 60000
#define PK_WL_TOKEN_LEN 32
typedef bool (*pk_wl_activate_cb)(void *data, struct wl_client *c, bool trusted, bool launch);
/*
 * zwp_text_input_v3: klienten c har skapat ett textfält (NEW, purpose 0), eller ett textfält i den
 * visade klienten har fått fokus (ON, enable + commit; purpose = content_type, 0 = normal) eller
 * tappat det (OFF, disable + commit). Varje committad enable och disable räknas, också en som inte
 * ändrar något; en content_type utan enable räknas inte. Textfältet får enter och leave med
 * tangentbordets fokus; en dold klients enable och disable går inte vidare.
 */
enum pk_wl_text { PK_WL_TEXT_NEW, PK_WL_TEXT_ON, PK_WL_TEXT_OFF };
typedef void (*pk_wl_text_cb)(void *data, struct wl_client *c, enum pk_wl_text ev, uint32_t purpose);
/* Klientens fönster fick en ny bild i appytan (t_us = CLOCK_MONOTONIC, när den var kopierad;
 * cost_us = commitens tid i loopen, mest kopian). */
typedef void (*pk_wl_commit_cb)(void *data, uint64_t t_us, uint64_t cost_us);

/*
 * Starta servern. Appytan i comp ska vara allokerad; dess storlek blir toplevelns.
 * w_mm x h_mm är panelens storlek; varje klient får en wl_output lika stor som sin appyta (liggande
 * eller stående), med millimetrarna i samma proportion, och en ny när den ändras. NULL vid fel.
 */
struct pk_wl *pk_wl_create(struct pk_comp *comp, struct pk_display *disp, int w_mm, int h_mm);
void pk_wl_destroy(struct pk_wl *wl);

/*
 * Ta emot dmabuf-buffertar (EGL-klienter) med dev som main_device (renderingsnodens st_rdev).
 * Kontexten för pk_dmabuf_set_log/set_sync; NULL vid fel (då finns bara wl_shm).
 */
struct pk_dmabuf_ctx;
struct pk_dmabuf_ctx *pk_wl_enable_dmabuf(struct pk_wl *wl, dev_t dev);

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
 * NULL vid fel. Den visas inte förrän pk_wl_show. */
struct wl_client *pk_wl_add_client_fd(struct pk_wl *wl, int fd);
void pk_wl_set_map_cb(struct pk_wl *wl, pk_wl_map_cb cb, void *data);
/* Bara för den visade klienten. */
void pk_wl_set_commit_cb(struct pk_wl *wl, pk_wl_commit_cb cb, void *data);
void pk_wl_set_client_cb(struct pk_wl *wl, pk_wl_client_cb cb, void *data);
void pk_wl_set_title_cb(struct pk_wl *wl, pk_wl_title_cb cb, void *data);
void pk_wl_set_activate_cb(struct pk_wl *wl, pk_wl_activate_cb cb, void *data);
void pk_wl_set_text_cb(struct pk_wl *wl, pk_wl_text_cb cb, void *data);
/*
 * Startnyckel för en app som skalet startar (XDG_ACTIVATION_TOKEN i dess miljö): en betrodd token
 * som bara klienten c får använda, en gång, inom PK_WL_LAUNCH_TOKEN_MS (en app startar långsamt på
 * plattan). Den försvinner med klienten. -1 om c inte är en klient hos servern.
 */
int pk_wl_launch_token(struct pk_wl *wl, struct wl_client *c, char out[PK_WL_TOKEN_LEN + 1]);
/* Är någon klient ansluten (med eller utan fönster)? */
bool pk_wl_has_client(const struct pk_wl *wl);
/* Visa klienten c i appytan (NULL = ingen): den gamla får leave och en configure utan
 * ACTIVATED, den nya enter och en configure med. */
void pk_wl_show(struct pk_wl *wl, struct wl_client *c);
/* Den visade klienten, NULL = ingen. */
struct wl_client *pk_wl_shown(const struct pk_wl *wl);
/* Har klienten c ett fönster med innehåll (visad eller ej)? */
bool pk_wl_client_mapped(const struct pk_wl *wl, struct wl_client *c);
/* xdg_toplevel.close till alla klientens toplevels. Antal som fick den. */
int pk_wl_close(struct pk_wl *wl, struct wl_client *c);
/* xdg_wm_base.ping till klienten c (svarar den med pong lever den och läser sin socket). Antal
 * xdg_wm_base som fick den; 0 = inget att pinga med (ingen xdg_wm_base, eller ingen klient). */
int pk_wl_ping(struct pk_wl *wl, struct wl_client *c);
/* Har c inte svarat på den senaste pk_wl_ping än? */
bool pk_wl_ping_pending(const struct pk_wl *wl, struct wl_client *c);
/* En timer i wayland-loopen (som pk_wl_fd väcker): cb körs när den löper ut. */
struct wl_event_source;
struct wl_event_source *pk_wl_add_timer(struct pk_wl *wl, int (*cb)(void *data), void *data);
/* Har den visade klienten ett fönster med innehåll i appytan? */
bool pk_wl_mapped(const struct pk_wl *wl);

/* fd att polla; pk_wl_dispatch när den är läsbar. Blockerar aldrig. */
int pk_wl_fd(const struct pk_wl *wl);
void pk_wl_dispatch(struct pk_wl *wl);
/* Skicka det som köats till klienten. Anropas före poll. */
void pk_wl_flush(struct pk_wl *wl);
/*
 * Skalet har målat (flippen är begärd): frame-callbacks för det som kom med i målningen skickas
 * nu och inte först när flippen landar, som i weston. Klienten får då hela tiden till nästa
 * målning och inte bara till nästa fönster: en klient med vsync hinner till nästa vblank även
 * om den behöver mer än perioden minus fönstret och kopian.
 */
void pk_wl_painted(struct pk_wl *wl, uint64_t t_us);
/* En flip landade: det som committats medan den var på väg följer med i nästa målning. */
void pk_wl_flip_done(struct pk_wl *wl, uint64_t t_us);
/* Skärmen av (asleep) eller på: medan den är av får alla klienter sina frame-callbacks som
 * dolda, högst en gång per sekund. */
void pk_wl_set_asleep(struct pk_wl *wl, bool asleep);
/* Appytan har bytt storlek (pk_surface_alloc): skicka en ny configure, rita appytan igen och
 * avbryt fingrarna i den visade klienten. */
void pk_wl_configure(struct pk_wl *wl);

/*
 * Klienten c i musläge (mode, '|mus' i applistan) eller inte (PK_MOUSE_OFF): i musläge annonseras
 * ingen wl_touch (sätet skickar nya capabilities) och pek går till wl_pointer.
 *
 * PK_MOUSE_HOVER: pekaren följer fingret utan knapp och stannar där när fingret lyfts (ingen
 * leave förrän klienten döljs, avbryts eller får en ny toplevel). Ett tryck flyttar först
 * pekaren dit (motion); släpps det inom PK_WL_TAP_MS utan att ha rört sig PK_WL_TAP_SLOP_MM är
 * det ett vänsterklick där pekaren är, ligger det still PK_WL_LONG_PRESS_MS ett högerklick
 * (direkt). Ett kort svep (släppt inom PK_WL_TAP_MS) klickar om fingret stod still de sista
 * PK_WL_STILL_MS, ett längre svep klickar inte. Två fingrar: släpps det första utan att något rört sig är det ett
 * högerklick; rör sig något av dem är det ett drag med vänster knapp nere, pekaren efter det
 * första fingret, tills ett av dem lyfts. arg (lift_mm) > 0: pekaren hamnar så många mm ovanför
 * fingret (i appens upp), så att fingret inte skymmer det som pekas på.
 *
 * PK_MOUSE_PAD: som en styrplatta. Pekaren hoppar aldrig till fingret: den står där den stod (mitt
 * i appytan första gången) och ett svep lägger till fingrets förflyttning, gånger arg / 10
 * (PK_WL_PAD_GAIN om 0) och lätt acceleration, inom appytan. Ett tryck (som i PK_MOUSE_HOVER, men
 * ett svep klickar aldrig) klickar där pekaren stod när fingret gick ned, långt tryck och två
 * fingrar som i PK_MOUSE_HOVER, men under ett drag med två fingrar flyttas pekaren relativt.
 *
 * PK_MOUSE_DRAG: ett kort tryck är ett vänsterklick där fingret gick ned, ett som ligger still
 * PK_WL_LONG_PRESS_MS ett högerklick (direkt, fingret är fortfarande nere), och ett som rör sig
 * PK_WL_SLOP_MM ett drag med vänster knapp nere. Enter och leave runt varje tryck som annars
 * (leave först när klicket är klart).
 *
 * Båda: ett klick är motion till pekarens läge, knappen ned en bildruta (PK_WL_CLICK_GAP_MS)
 * senare och upp PK_WL_CLICK_HOLD_MS efter det, var och en med sin frame, utan att loopen
 * väntar. Under klicket står pekaren still hos klienten (motion dit fingret gått när det är
 * klart); går ett nytt finger ned, döljs klienten eller byts läget görs det klart direkt.
 */
void pk_wl_set_mouse(struct pk_wl *wl, struct wl_client *c, enum pk_mouse mode, int arg);
/* Logga varje gest i musläge (tid, rörelse i mm, beslut) till f, en rad per gest; NULL = inte
 * (standard). main sätter stderr med --verbose. */
void pk_wl_set_mouse_log(struct pk_wl *wl, FILE *f);
/*
 * Klienten c i skala n ('|skala=N' i applistan, 1..PK_WL_SCALE_MAX): den får configure och
 * wl_output i appytans storlek delad med n (avrundat nedåt), dess bild skalas upp n gånger med
 * närmaste granne (i helskärm direkt i vridningen, som med wp_viewporter) och pek kommer i dess
 * koordinater, delade med n. Gäller direkt, också för en klient som kör.
 */
#define PK_WL_SCALE_MAX 4
void pk_wl_set_scale(struct pk_wl *wl, struct wl_client *c, int n);

/*
 * Pek i skärmkoordinater. true = händelsen gick till klienten och skalet ska låta bli den.
 * DOWN tas bara om appytan syns, punkten ligger i den och inte under en synlig
 * tangentbordsyta, och klienten har wl_touch (eller wl_pointer, och inget annat finger är
 * pekaren redan); MOTION/UP följer det finger som togs.
 */
bool pk_wl_touch(struct pk_wl *wl, const struct pk_touch_event *ev);

/*
 * Tangenttryck (press + release, med shift/AltGr runt om) till klienten med fokus.
 * 0 om allt gick fram; -1 om ingen klient har fokus eller något tecken saknas i kartan
 * (de som finns skickas ändå).
 */
int pk_wl_send_utf8(struct pk_wl *wl, const char *utf8);
int pk_wl_send_keysym(struct pk_wl *wl, uint32_t keysym);
/* Som pk_wl_send_keysym med extra_mods (PK_MOD_CTRL …) nere runt trycket, t.ex. Ctrl+F5. */
int pk_wl_send_key(struct pk_wl *wl, uint32_t keysym, uint32_t extra_mods);

#endif
