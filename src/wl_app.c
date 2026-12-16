#include "wl_app.h"

#include <stdio.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <wayland-server-core.h>

void pk_app_show(struct pk_app *a, bool show)
{
	a->shown = show;
	pk_surface_set_visible(a->ui->comp, PK_SURF_APP, show);
	pk_home_set_app_shown(&a->ui->home, show ? "App" : NULL);
}

static void on_key(void *data, const char *utf8, uint32_t keysym)
{
	struct pk_app *a = data;
	if (a->shown && pk_wl_mapped(a->wl)) {
		/* Tangentbordets keysyms är xkb:s, samma som i klientens karta. */
		if (!pk_wl_send_keysym(a->wl, keysym))
			a->key_sent = true;
		return;
	}
	pk_home_type(&a->ui->home, utf8, keysym);
}

static void set_launching(struct pk_app *a, bool on)
{
	a->launching = on;
	pk_home_set_tile_state(&a->ui->home, 0, a->pid > 0, on);
	if (a->launch_timer)
		wl_event_source_timer_update(a->launch_timer, on ? a->launch_ms : 0);
}

static int on_launch_timeout(void *data)
{
	struct pk_app *a = data;
	if (a->launching) {
		fprintf(stderr, "pekskal: appen har inte visat något på %.1f s\n", a->launch_ms / 1000.0);
		set_launching(a, false);
	}
	return 0;
}

static void launch(struct pk_app *a)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) {
		perror("pekskal: socketpair");
		return;
	}
	struct wl_client *c = pk_wl_add_client_fd(a->wl, sv[0]);
	if (!c) {
		close(sv[1]);
		return;
	}
	pk_wl_show(a->wl, c);
	pid_t pid = pk_launch(a->cmd, &a->user, sv[1]);
	close(sv[1]); /* barnet har sin kopia; dör det får servern HUP och släpper klienten */
	if (pid < 0)
		return;
	a->pid = pid;
	fprintf(stderr, "pekskal: startade appen '%s' (pid %d)\n", a->cmd, (int)pid);
	set_launching(a, true);
}

static void on_app(void *data, int app)
{
	struct pk_app *a = data;
	if (app == PK_HOME_CLOSE)
		return;
	if (app == PK_HOME_HOME)
		pk_app_show(a, false);
	else if (pk_wl_mapped(a->wl))
		pk_app_show(a, true);
	else if (a->cmd && !a->pid && !pk_wl_has_client(a->wl))
		launch(a);
}

static void on_map(void *data, struct wl_client *c, bool mapped)
{
	struct pk_app *a = data;
	if (c != pk_wl_shown(a->wl))
		return;
	if (mapped && a->launching)
		set_launching(a, false);
	pk_app_show(a, mapped);
}

/* En klient via socketen visas om ingen annan gör det. */
static void on_client(void *data, struct wl_client *c, bool connected)
{
	struct pk_app *a = data;
	if (connected && !pk_wl_shown(a->wl))
		pk_wl_show(a->wl, c);
}

int pk_app_set_command(struct pk_app *a, const char *cmd, const char *user)
{
	a->cmd = NULL;
	pk_home_set_tile(&a->ui->home, 0, cmd && *cmd ? "App" : NULL, PK_HOME_TILE_COLOR);
	if (!cmd || !*cmd)
		return 0;
	if (pk_launch_user(&a->user, user))
		return -1;
	a->cmd = cmd;
	if (!a->launch_timer)
		a->launch_timer = pk_wl_add_timer(a->wl, on_launch_timeout, a);
	return 0;
}

void pk_app_finish(struct pk_app *a)
{
	if (a->launch_timer)
		wl_event_source_remove(a->launch_timer);
	a->launch_timer = NULL;
}

void pk_app_reap(struct pk_app *a)
{
	int status;
	for (pid_t pid; (pid = waitpid(-1, &status, WNOHANG)) > 0;) {
		if (pid != a->pid)
			continue;
		a->pid = 0;
		pk_home_set_tile_state(&a->ui->home, 0, false, a->launching);
		if (WIFEXITED(status))
			fprintf(stderr, "pekskal: appen (pid %d) avslutades med status %d%s\n", (int)pid,
				WEXITSTATUS(status), a->launching ? " innan den visat något" : "");
		else if (WIFSIGNALED(status))
			fprintf(stderr, "pekskal: appen (pid %d) dog av signal %d%s\n", (int)pid, WTERMSIG(status),
				a->launching ? " innan den visat något" : "");
		if (a->launching)
			set_launching(a, false);
	}
}

static void on_commit(void *data, uint64_t t_us)
{
	struct pk_app *a = data;
	if (a->log)
		pk_timelog_commit(a->log, t_us);
}

int pk_app_init(struct pk_app *a, struct pk_ui *ui, struct pk_wl *wl, struct pk_timelog *log)
{
	*a = (struct pk_app){ .ui = ui, .wl = wl, .log = log, .launch_ms = PK_APP_LAUNCH_MS };
	struct pk_rect r = pk_ui_app_area(ui);
	if (pk_surface_alloc(ui->comp, PK_SURF_APP, r.x, r.y, r.w, r.h))
		return -1;
	pk_wl_configure(wl);
	pk_kbd_set_on_key(&ui->kbd, on_key, a);
	pk_home_set_on_app(&ui->home, on_app, a);
	pk_wl_set_map_cb(wl, on_map, a);
	pk_wl_set_client_cb(wl, on_client, a);
	pk_wl_set_commit_cb(wl, on_commit, a);
	return 0;
}

void pk_app_touch(struct pk_app *a, const struct pk_touch_event *ev)
{
	if (pk_wl_touch(a->wl, ev)) {
		if (a->log && ev->type == PK_TOUCH_DOWN) {
			pk_timelog_input(a->log, ev->t_us, ev->x, ev->y);
			pk_timelog_await_commit(a->log);
		}
		return;
	}
	a->key_sent = false;
	pk_ui_touch(a->ui, ev); /* loggar trycket om det ritade något (tangenten) */
	/* Gick tangenten till klienten är det klientens bild som räknas, inte tangentens. */
	struct pk_timelog *l = a->log;
	if (a->key_sent && l && l->n && l->e[l->n - 1].t_input == ev->t_us)
		pk_timelog_await_commit(a->log);
	a->key_sent = false;
}
