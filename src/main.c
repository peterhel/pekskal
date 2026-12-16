/*
 * Demo för steg 1: enfärgat hem, ett tryck ritar en fylld ruta under fingret som syns i nästa
 * flip. Varje tryck loggas med input-, ritnings- och flip-tid.
 */
#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <unistd.h>

#include "display.h"
#include "loop.h"
#include "mm.h"
#include "surface.h"
#include "timelog.h"
#include "touch.h"
#include "wl_server.h"

#define BG_COLOR pk_rgb(0x20, 0x30, 0x48)
#define DOT_COLOR pk_rgb(0xf0, 0xc0, 0x40)
#define DOT_MM 8.0

struct shell {
	struct pk_display *disp;
	struct pk_touch touch;
	struct pk_comp comp;
	struct pk_loop loop;
	struct pk_metrics m;
	struct pk_timelog log;
	struct pk_wl *wl;
	int sfd;
};

static void on_touch(void *data, const struct pk_touch_event *ev)
{
	struct shell *s = data;
	if (pk_wl_touch(s->wl, ev))
		return;
	if (ev->type == PK_TOUCH_UP)
		return;
	if (ev->type == PK_TOUCH_DOWN)
		pk_timelog_input(&s->log, ev->t_us, ev->x, ev->y);
	int w = pk_mm_to_px_x(&s->m, DOT_MM), h = pk_mm_to_px_y(&s->m, DOT_MM);
	struct pk_rect r = { ev->x - w / 2, ev->y - h / 2, w, h };
	pk_fb_fill(pk_surface_fb(&s->comp, PK_SURF_BG), r, DOT_COLOR);
	pk_surface_damage(&s->comp, PK_SURF_BG, r);
}

static void on_flip(void *data, uint64_t t_us)
{
	struct shell *s = data;
	pk_timelog_flip(&s->log, t_us);
	pk_wl_flip_done(s->wl, t_us);
}

static void on_wl(void *data, int fd, short revents)
{
	(void)fd;
	(void)revents;
	struct shell *s = data;
	pk_wl_dispatch(s->wl);
}

/* Klientens fönster syns när det har innehåll. */
static void on_map(void *data, bool mapped)
{
	struct shell *s = data;
	pk_surface_set_visible(&s->comp, PK_SURF_APP, mapped);
}

static void prepare(void *data)
{
	struct shell *s = data;
	if (pk_comp_has_damage(&s->comp) && !pk_display_flip_pending(s->disp)) {
		pk_comp_paint(&s->comp, pk_display_back(s->disp));
		pk_timelog_drawn(&s->log, pk_now_us());
		if (pk_display_flip(s->disp))
			s->loop.quit = true;
	}
	pk_wl_flush(s->wl);
}

static void on_drm(void *data, int fd, short revents)
{
	(void)fd;
	(void)revents;
	struct shell *s = data;
	if (pk_display_dispatch(s->disp) < 0)
		s->loop.quit = true;
}

static void on_input(void *data, int fd, short revents)
{
	(void)fd;
	struct shell *s = data;
	if (pk_touch_read(&s->touch) < 0 || (revents & (POLLHUP | POLLERR))) {
		fprintf(stderr, "pekskal: pekskärmen försvann\n");
		s->loop.quit = true;
	}
}

static void on_signal(void *data, int fd, short revents)
{
	(void)revents;
	struct shell *s = data;
	struct signalfd_siginfo si;
	if (read(fd, &si, sizeof(si)) == sizeof(si))
		fprintf(stderr, "pekskal: signal %u, avslutar\n", si.ssi_signo);
	s->loop.quit = true;
}

/* Bara om signalfd inte gick att få. */
static struct shell *sig_shell;
static void on_signal_handler(int sig)
{
	(void)sig;
	sig_shell->loop.quit = 1;
}

static void usage(void)
{
	fprintf(stderr, "användning: pekskal [--card /dev/dri/card1] [--input /dev/input/event0]\n"
			"                [--mm BREDDxHÖJD] [--log FIL] [--socket NAMN]\n"
			"                [--swap-xy] [--invert-x] [--invert-y]\n");
}

int main(int argc, char **argv)
{
	const char *card = "/dev/dri/card1", *input = "/dev/input/event0", *logpath = NULL;
	const char *socket = NULL;
	int flag_w_mm = 0, flag_h_mm = 0;
	unsigned touch_flags = 0;
	static const struct option opts[] = {
		{ "card", required_argument, NULL, 'c' },
		{ "input", required_argument, NULL, 'i' },
		{ "mm", required_argument, NULL, 'm' },
		{ "log", required_argument, NULL, 'l' },
		{ "socket", required_argument, NULL, 'w' },
		{ "swap-xy", no_argument, NULL, 's' },
		{ "invert-x", no_argument, NULL, 'x' },
		{ "invert-y", no_argument, NULL, 'y' },
		{ "help", no_argument, NULL, 'h' },
		{ 0 },
	};
	for (int o; (o = getopt_long(argc, argv, "", opts, NULL)) != -1;) {
		switch (o) {
		case 'c': card = optarg; break;
		case 'i': input = optarg; break;
		case 'l': logpath = optarg; break;
		case 'w': socket = optarg; break;
		case 's': touch_flags |= PK_TOUCH_SWAP_XY; break;
		case 'x': touch_flags |= PK_TOUCH_INVERT_X; break;
		case 'y': touch_flags |= PK_TOUCH_INVERT_Y; break;
		case 'm':
			if (sscanf(optarg, "%dx%d", &flag_w_mm, &flag_h_mm) != 2 || flag_w_mm <= 0 ||
			    flag_h_mm <= 0) {
				usage();
				return 2;
			}
			break;
		default: usage(); return o == 'h' ? 0 : 2;
		}
	}

	static struct shell s;
	s.touch.fd = -1;
	FILE *logf = stderr;
	if (logpath && !(logf = fopen(logpath, "w"))) {
		fprintf(stderr, "pekskal: %s: %s\n", logpath, strerror(errno));
		return 1;
	}
	pk_timelog_init(&s.log, logf);

	/* Signaler som fd, så att loopen tar dem och städar på vanligt sätt. */
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGHUP);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	s.sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
	if (s.sfd < 0) {
		/* Utan SA_RESTART avbryts poll() och loopen ser quit. */
		fprintf(stderr, "pekskal: signalfd: %s, använder signalhanterare\n", strerror(errno));
		sig_shell = &s;
		struct sigaction sa = { .sa_handler = on_signal_handler };
		sigemptyset(&sa.sa_mask);
		sigaction(SIGINT, &sa, NULL);
		sigaction(SIGTERM, &sa, NULL);
		sigaction(SIGHUP, &sa, NULL);
		sigprocmask(SIG_UNBLOCK, &mask, NULL);
	}

	int ret = 1;
	s.disp = pk_display_open_kms(card);
	if (!s.disp)
		goto out;
	s.m.w_px = pk_display_width(s.disp);
	s.m.h_px = pk_display_height(s.disp);
	/* --mm vinner (i915/VBT kan ljuga), sedan connectorn, sist 7-tumsstandarden. */
	pk_display_mm(s.disp, &s.m.w_mm, &s.m.h_mm);
	if (flag_w_mm) {
		s.m.w_mm = flag_w_mm;
		s.m.h_mm = flag_h_mm;
	} else if (!s.m.w_mm || !s.m.h_mm) {
		s.m.w_mm = PK_DEFAULT_W_MM;
		s.m.h_mm = PK_DEFAULT_H_MM;
	}
	fprintf(stderr, "pekskal: %dx%d px, %dx%d mm\n", s.m.w_px, s.m.h_px, s.m.w_mm, s.m.h_mm);
	pk_display_set_flip_cb(s.disp, on_flip, &s);

	if (pk_touch_open(&s.touch, input, s.m.w_px, s.m.h_px, touch_flags, on_touch, &s))
		goto out;

	pk_comp_init(&s.comp, s.m.w_px, s.m.h_px);
	if (pk_surface_alloc(&s.comp, PK_SURF_BG, 0, 0, s.m.w_px, s.m.h_px))
		goto out;
	struct pk_fb *bg = pk_surface_fb(&s.comp, PK_SURF_BG);
	pk_fb_fill(bg, (struct pk_rect){ 0, 0, bg->w, bg->h }, BG_COLOR);
	pk_surface_set_visible(&s.comp, PK_SURF_BG, true);

	/* Appytan: hela skärmen tills vidare; byter den storlek ska pk_wl_configure anropas. */
	if (pk_surface_alloc(&s.comp, PK_SURF_APP, 0, 0, s.m.w_px, s.m.h_px))
		goto out;
	s.wl = pk_wl_create(&s.comp, s.disp, s.m.w_mm, s.m.h_mm);
	if (!s.wl)
		goto out;
	if (pk_wl_listen(s.wl, socket)) {
		fprintf(stderr, "pekskal: kunde inte öppna wayland-socketen %s i XDG_RUNTIME_DIR (%s)\n",
			socket ? socket : "wayland-N", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "osatt");
		goto out;
	}
	fprintf(stderr, "pekskal: WAYLAND_DISPLAY=%s\n", pk_wl_socket(s.wl));
	pk_wl_set_map_cb(s.wl, on_map, &s);

	pk_loop_init(&s.loop);
	pk_loop_set_prepare(&s.loop, prepare, &s);
	pk_loop_add(&s.loop, pk_display_fd(s.disp), on_drm, &s);
	pk_loop_add(&s.loop, s.touch.fd, on_input, &s);
	pk_loop_add(&s.loop, pk_wl_fd(s.wl), on_wl, &s);
	if (s.sfd >= 0)
		pk_loop_add(&s.loop, s.sfd, on_signal, &s);
	ret = pk_loop_run(&s.loop) ? 1 : 0;

out:
	pk_wl_destroy(s.wl);
	pk_touch_close(&s.touch);
	pk_display_close(s.disp);
	pk_comp_finish(&s.comp);
	if (s.sfd >= 0)
		close(s.sfd);
	if (logf != stderr)
		fclose(logf);
	return ret;
}
