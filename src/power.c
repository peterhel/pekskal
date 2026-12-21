#include "power.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "audio.h"
#include "battery.h"
#include "chime.h"
#include "font.h"
#include "orient.h"
#include "prio.h"
#include "sleep.h"
#include "timelog.h"
#include "ui_shell.h"
#include "volume.h"
#include "wl_app.h"
#include "wl_server.h"
#include "zones.h"

#define MENU_BG pk_rgb(0x30, 0x34, 0x3c)
#define BTN_BG pk_rgb(0x50, 0x58, 0x66)
#define BTN_WARN pk_rgb(0xa0, 0x30, 0x30)
#define BTN_DOWN pk_rgb(0x70, 0x90, 0xc0)
#define TEXT_FG pk_rgb(0xf4, 0xf4, 0xf0)
#define TEXT_MM 5.0
#define GAP_MM 3.0

static const char *const labels[PK_POWER_BUTTONS] = { "Starta om skalet", "Starta om", "Stäng av",
							"Starta om ljudet", "Labbläge", "Rotation", "Notisljud",
							"Batteriskydd", "Avbryt" };
static const char *const busy[PK_POWER_CANCEL] = { "Startar om skalet …", "Startar om …", "Stänger av …",
						   "Startar om ljudet …", NULL, NULL, NULL, NULL };
static const char *const verbs[PK_POWER_CANCEL] = { NULL, "reboot", "poweroff", NULL, NULL, NULL, NULL, NULL };

static bool has_guard(const struct pk_power *p)
{
	return p->bat && p->bat->ctl[0];
}

static void draw(struct pk_power *p)
{
	struct pk_fb *fb = pk_surface_fb(p->comp, PK_SURF_MENU);
	struct pk_rect all = { 0, 0, p->rect.w, p->rect.h };
	pk_fb_fill(fb, all, MENU_BG);
	if (p->chosen >= 0 && p->hung) {
		/* Notisen: två rader mitt i menyn. */
		int lh = p->text_px * 3 / 2;
		struct pk_rect top = { 0, p->rect.h / 2 - lh, p->rect.w, lh }, bottom = { 0, p->rect.h / 2, p->rect.w, lh };
		pk_font_draw_centered(p->font, p->text_px, fb, top, "Ljudet hängde sig", TEXT_FG);
		pk_font_draw_centered(p->font, p->text_px, fb, bottom, busy[p->chosen], TEXT_FG);
	} else if (p->chosen >= 0) {
		/* Valt: bara vad som händer, inga knappar. */
		pk_font_draw_centered(p->font, p->text_px, fb, all, busy[p->chosen], TEXT_FG);
	} else {
		char lab[32], rot[32], chime[32], guard[32];
		snprintf(lab, sizeof(lab), "Labbläge: %s", !p->sleep ? "-" : p->sleep->lab ? "på" : "av");
		snprintf(rot, sizeof(rot), "Rotation: %s", !p->orient ? "-" : p->orient->lock < 0 ? "auto" : "låst");
		snprintf(chime, sizeof(chime), "Notisljud: %s", !p->chime ? "-" : p->chime->on ? "på" : "av");
		snprintf(guard, sizeof(guard), "Batteriskydd: %s", !has_guard(p) ? "-" : p->bat->guard == 80 ? "80 %"
								 : p->bat->guard == 90 ? "90 %" : "av");
		for (int i = 0; i < PK_POWER_BUTTONS; i++) {
			bool warn = i < PK_POWER_LAB;
			pk_fb_fill(fb, p->btn[i], i == p->pressed ? BTN_DOWN : warn ? BTN_WARN : BTN_BG);
			const char *text = i == PK_POWER_LAB ? lab : i == PK_POWER_ROT ? rot : i == PK_POWER_CHIME ? chime :
					   i == PK_POWER_GUARD ? guard : labels[i];
			pk_font_draw_centered(p->font, p->text_px, fb, p->btn[i], text, TEXT_FG);
		}
	}
	pk_surface_damage(p->comp, PK_SURF_MENU, all);
}

/*
 * Knapparna under varandra, menyn så hög som de behöver och mitt på skärmen. Ryms de inte (skärmen
 * ligger) blir knapparna lägre, så att menyn får en kant ovanför och under; skulle de bli lägre än
 * PK_ZONE_MIN_MM halveras mellanrummet först.
 */
static int layout(struct pk_power *p)
{
	const struct pk_metrics *m = &p->m;
	double w = m->w_mm - 2 * PK_POWER_PAD_MM < PK_POWER_MENU_W_MM ? m->w_mm - 2 * PK_POWER_PAD_MM : PK_POWER_MENU_W_MM;
	double bh = PK_POWER_BTN_H_MM, gap = GAP_MM;
	double room = m->h_mm - 4 * PK_POWER_PAD_MM - (PK_POWER_BUTTONS - 1) * gap;
	if (room / PK_POWER_BUTTONS < PK_ZONE_MIN_MM) { /* trångt: halva mellanrummet först */
		gap = GAP_MM / 2;
		room = m->h_mm - 4 * PK_POWER_PAD_MM - (PK_POWER_BUTTONS - 1) * gap;
	}
	if (bh * PK_POWER_BUTTONS > room)
		bh = room / PK_POWER_BUTTONS;
	double gaps = (PK_POWER_BUTTONS - 1) * gap;
	double h = 2 * PK_POWER_PAD_MM + PK_POWER_BUTTONS * bh + gaps;
	p->rect = pk_mm_rect(m, (m->w_mm - w) / 2, (m->h_mm - h) / 2, w, h);
	for (int i = 0; i < PK_POWER_BUTTONS; i++) {
		struct pk_rect b = pk_mm_rect(m, (m->w_mm - w) / 2 + PK_POWER_PAD_MM,
					      (m->h_mm - h) / 2 + PK_POWER_PAD_MM + i * (bh + gap),
					      w - 2 * PK_POWER_PAD_MM, bh);
		p->btn[i] = (struct pk_rect){ b.x - p->rect.x, b.y - p->rect.y, b.w, b.h };
	}
	return pk_surface_alloc(p->comp, PK_SURF_MENU, p->rect.x, p->rect.y, p->rect.w, p->rect.h);
}

int pk_power_init(struct pk_power *p, struct pk_ui *ui, struct pk_display *disp, struct pk_wl *wl,
		  struct pk_app *app, FILE *log)
{
	memset(p, 0, sizeof(*p));
	p->comp = ui->comp;
	p->disp = disp;
	p->wl = wl;
	p->app = app;
	p->font = ui->font;
	p->m = ui->home.m;
	p->log = log;
	p->chosen = -1;
	p->pressed = -1;
	p->exec = pk_power_exec_default;
	p->exec_data = log;
	pk_powerkey_init(&p->key);
	p->text_px = pk_mm_to_px_y(&p->m, TEXT_MM);
	return layout(p);
}

int pk_power_set_metrics(struct pk_power *p, const struct pk_metrics *m)
{
	p->m = *m;
	p->pressed = -1;
	if (layout(p))
		return -1;
	if (p->menu) {
		pk_surface_set_visible(p->comp, PK_SURF_MENU, true);
		draw(p);
	}
	return 0;
}

bool pk_power_screen_on(const struct pk_power *p)
{
	return !p->off;
}

static void screen(struct pk_power *p, bool on, uint64_t now_us)
{
	if (p->off == !on)
		return;
	p->off = !on;
	if (p->log)
		fprintf(p->log, "pekskal: skärmen %s\n", on ? "på" : "av");
	if (p->wl)
		pk_wl_set_asleep(p->wl, !on);
	if (p->sleep)
		pk_sleep_screen(p->sleep, on, now_us); /* apparna, governor, pekskärmen, suspend */
	pk_prio_uclamp(on ? PK_PRIO_UCLAMP_MIN : 0, p->log); /* ingen full frekvens för skalet i vilan */
	if (!on)
		return; /* DPMS i pk_power_prepare, när ingen flip är på väg */
	if (!pk_display_on(p->disp))
		pk_display_set_power(p->disp, true);
	pk_comp_damage_all(p->comp); /* allt som ändrats medan den var av */
}

static void show_menu(struct pk_power *p, bool show)
{
	p->menu = show;
	p->pressed = -1;
	pk_surface_set_visible(p->comp, PK_SURF_MENU, show);
	if (show)
		draw(p);
}

void pk_power_action(struct pk_power *p, enum pk_power_action a, uint64_t now_us)
{
	if (a == PK_POWER_SHORT && p->woke && !p->off && now_us - p->woke < PK_SLEEP_WAKE_IGNORE_MS * 1000ULL) {
		/* Trycket som väckte plattan läses först nu: skärmen är redan på. */
		p->woke = 0;
		if (p->log)
			fprintf(p->log, "pekskal: trycket som väckte plattan\n");
		return;
	}
	if (a != PK_POWER_NONE)
		p->woke = 0;
	if (a != PK_POWER_NONE && p->chosen == PK_POWER_AUDIO) {
		/* Ljudet startas om: skärmen går att släcka och tända, menyn visar vad som händer. */
		if (a == PK_POWER_SHORT) {
			screen(p, p->off, now_us);
		} else {
			screen(p, true, now_us);
			if (!p->menu)
				show_menu(p, true);
		}
		return;
	}
	if (a == PK_POWER_NONE || p->chosen >= 0)
		return; /* valt: inget ångrar det */
	if (a == PK_POWER_SHORT) {
		if (p->menu)
			show_menu(p, false);
		else
			screen(p, p->off, now_us);
		return;
	}
	screen(p, true, now_us);
	if (!p->menu)
		show_menu(p, true);
}

void pk_power_input(struct pk_power *p, const struct input_event *ev, uint64_t now_us)
{
	if (ev->type == EV_KEY)
		pk_power_action(p, pk_powerkey_key(&p->key, ev->code, ev->value, now_us), now_us);
}

/* Alla appar som kör får close; hemmet visas. */
static void close_apps(struct pk_power *p)
{
	if (!p->app)
		return;
	for (int i = 0; i < PK_APP_MAX; i++)
		if (p->app->e[i].used && (p->app->e[i].client || p->app->e[i].pid))
			pk_app_close(p->app, i);
}

static bool apps_gone(const struct pk_power *p)
{
	if (!p->app)
		return true;
	for (int i = 0; i < PK_APP_MAX; i++)
		if (p->app->e[i].used && (p->app->e[i].client || p->app->e[i].pid))
			return false;
	return true;
}

/* Ljudet startas om; menyn (om den visas) säger det tills det är klart. -1 om det inte gick. */
static int start_audio(struct pk_power *p, uint64_t now_us, bool hung)
{
	if (!p->audio || pk_audio_restart(p->audio, now_us)) {
		if (p->log)
			fprintf(p->log, "pekskal: ljudet går inte att starta om%s\n", p->audio ? " (pågår redan)" : "");
		return -1;
	}
	p->chosen = PK_POWER_AUDIO;
	p->ran = true;
	p->hung = hung;
	p->pressed = -1;
	if (p->menu)
		draw(p);
	return 0;
}

static void choose(struct pk_power *p, int i, uint64_t now_us)
{
	if (i == PK_POWER_CANCEL) {
		show_menu(p, false);
		return;
	}
	if (i == PK_POWER_LAB) {
		if (p->sleep)
			pk_power_set_lab(p, !p->sleep->lab, now_us);
		else
			draw(p);
		return;
	}
	if (i == PK_POWER_ROT) {
		if (p->orient)
			pk_power_set_rotation(p, p->orient->lock < 0 ? pk_orient_get(p->orient) : -1, now_us);
		else
			draw(p);
		return;
	}
	if (i == PK_POWER_CHIME) {
		if (p->chime)
			pk_power_set_chime(p, !p->chime->on);
		else
			draw(p);
		return;
	}
	if (i == PK_POWER_GUARD) {
		if (has_guard(p))
			pk_power_set_guard(p, p->bat->guard == 0 ? 80 : p->bat->guard == 80 ? 90 : 0, now_us);
		else
			draw(p);
		return;
	}
	if (i == PK_POWER_AUDIO) {
		if (start_audio(p, now_us, false))
			show_menu(p, false);
		return;
	}
	p->chosen = i;
	p->pressed = -1;
	p->close_end = now_us + PK_POWER_CLOSE_MS * 1000ULL;
	if (p->log)
		fprintf(p->log, "pekskal: %s: stänger apparna\n", labels[i]);
	draw(p);
	close_apps(p);
}

int pk_power_set_lab(struct pk_power *p, bool on, uint64_t now_us)
{
	if (!p->sleep)
		return -1;
	int ret = pk_sleep_set_lab(p->sleep, on, now_us);
	if (p->menu && p->chosen < 0)
		draw(p);
	return ret;
}

int pk_power_set_rotation(struct pk_power *p, int lock, uint64_t now_us)
{
	if (!p->orient)
		return -1;
	int ret = pk_orient_set_lock(p->orient, lock);
	pk_orient_set_active(p->orient, !p->off, now_us);
	if (p->app)
		pk_app_set_device_rot(p->app, pk_orient_get(p->orient));
	if (p->menu && p->chosen < 0)
		draw(p);
	return ret;
}

int pk_power_set_chime(struct pk_power *p, bool on)
{
	if (!p->chime)
		return -1;
	int ret = pk_chime_set(p->chime, on);
	if (p->menu && p->chosen < 0)
		draw(p);
	return ret;
}

int pk_power_set_guard(struct pk_power *p, int pct, uint64_t now_us)
{
	if (!has_guard(p))
		return -1;
	int ret = pk_battery_set_guard(p->bat, pct, now_us);
	if (p->menu && p->chosen < 0)
		draw(p);
	return ret;
}

int pk_power_restart_shell(struct pk_power *p, uint64_t now_us)
{
	if (p->chosen >= 0)
		return -1;
	screen(p, true, now_us);
	if (!p->menu)
		show_menu(p, true);
	choose(p, PK_POWER_SHELL, now_us);
	return 0;
}

int pk_power_restart_audio(struct pk_power *p, uint64_t now_us, enum pk_power_audio_how how)
{
	if (p->chosen >= 0 || !p->audio || pk_audio_busy(p->audio))
		return -1;
	if (how == PK_POWER_AUDIO_MANUAL)
		screen(p, true, now_us);
	bool shown = how != PK_POWER_AUDIO_QUIET && !p->off && !p->menu;
	if (shown)
		show_menu(p, true);
	if (start_audio(p, now_us, how != PK_POWER_AUDIO_MANUAL)) {
		if (shown)
			show_menu(p, false);
		return -1;
	}
	return 0;
}

/* Apparna har gått eller tiden är ute: avsluta skalet, eller kör kommandot. Ljudet: klart, menyn
 * stängs. */
static void run(struct pk_power *p, uint64_t now_us)
{
	if (p->chosen == PK_POWER_AUDIO) {
		if (pk_audio_busy(p->audio))
			return;
		p->chosen = -1;
		p->ran = p->hung = false;
		if (p->menu)
			show_menu(p, false);
		return;
	}
	if (p->chosen < 0 || p->ran || (!apps_gone(p) && now_us < p->close_end))
		return;
	if (p->chosen == PK_POWER_SHELL) {
		if (p->log)
			fprintf(p->log, "pekskal: startar om skalet%s\n", apps_gone(p) ? "" : " (apparna har inte gått)");
		if (p->quit) {
			p->ran = true;
			p->quit(p->quit_data, PK_POWER_RESTART_STATUS);
			return;
		}
		if (p->log)
			fprintf(p->log, "pekskal: skalet kan inte avsluta sig här, går vidare\n");
		p->chosen = -1;
		show_menu(p, false);
		return;
	}
	char *argv[] = { "systemctl", (char *)verbs[p->chosen], NULL };
	if (p->log)
		fprintf(p->log, "pekskal: kör systemctl %s%s\n", verbs[p->chosen], apps_gone(p) ? "" : " (apparna har inte gått)");
	int st = p->exec(p->exec_data, argv);
	if (st == 0) {
		p->ran = true;
		return;
	}
	if (p->log)
		fprintf(p->log, "pekskal: systemctl %s gick inte (status %d), skalet går vidare\n", verbs[p->chosen], st);
	p->chosen = -1;
	show_menu(p, false);
}

/* Vilken knapp (x, y) på skärmen träffar, -1 = ingen. */
static int hit(const struct pk_power *p, int x, int y)
{
	for (int i = 0; i < PK_POWER_BUTTONS; i++) {
		struct pk_rect b = p->btn[i];
		b.x += p->rect.x;
		b.y += p->rect.y;
		if (pk_rect_contains(b, (struct pk_rect){ x, y, 1, 1 }))
			return i;
	}
	return -1;
}

bool pk_power_touch(struct pk_power *p, const struct pk_touch_event *ev, uint64_t now_us)
{
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return p->off || p->menu;
	if (ev->type == PK_TOUCH_DOWN)
		p->owner[ev->slot] = p->off ? PK_POWER_DROP : p->menu ? PK_POWER_MENU : PK_POWER_PASS;
	int own = p->owner[ev->slot];
	if (ev->type == PK_TOUCH_UP)
		p->owner[ev->slot] = PK_POWER_PASS;
	if (own == PK_POWER_PASS)
		return false;
	if (own == PK_POWER_DROP || !p->menu || p->chosen >= 0)
		return true;
	/* Menyn: knappen fingret gick ned på lyser; valet gäller om det släpps på samma knapp. */
	int b = hit(p, ev->x, ev->y);
	if (ev->type == PK_TOUCH_DOWN) {
		p->pressed = b;
		draw(p);
	} else if (ev->type == PK_TOUCH_UP) {
		int was = p->pressed;
		p->pressed = -1;
		if (was >= 0 && was == b)
			choose(p, b, now_us);
		else
			draw(p);
	}
	return true;
}

bool pk_power_prepare(struct pk_power *p, uint64_t now_us)
{
	run(p, now_us);
	if (!p->off)
		return true;
	if (pk_display_on(p->disp) && !pk_display_flip_pending(p->disp) && pk_display_set_power(p->disp, false)) {
		/* Gick den inte att släcka är den på: då ska den också visa det som händer. */
		if (p->log)
			fprintf(p->log, "pekskal: skärmen gick inte att släcka\n");
		screen(p, true, now_us);
		return true;
	}
	return false;
}

uint64_t pk_power_deadline(const struct pk_power *p)
{
	uint64_t k = pk_powerkey_deadline(&p->key), c = p->chosen >= 0 && !p->ran ? p->close_end : 0;
	uint64_t d = !k ? c : !c || k < c ? k : c, z = p->sleep ? pk_sleep_deadline(p->sleep) : 0;
	return !d ? z : !z || d < z ? d : z;
}

void pk_power_tick(struct pk_power *p, uint64_t now_us)
{
	pk_power_action(p, pk_powerkey_tick(&p->key, now_us), now_us);
	run(p, now_us);
	if (p->sleep && pk_sleep_tick(p->sleep, now_us)) {
		/* Vaknat: skärmen på som vid ett kort tryck. */
		screen(p, true, now_us);
		p->woke = now_us;
	}
}

int pk_power_exec_default(void *data, char *const argv[])
{
	FILE *log = data ? data : stderr;
	int pfd[2];
	if (pipe2(pfd, O_CLOEXEC)) {
		fprintf(log, "pekskal: %s: pipe: %s\n", argv[0], strerror(errno));
		return -1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		fprintf(log, "pekskal: %s: fork: %s\n", argv[0], strerror(errno));
		close(pfd[0]);
		close(pfd[1]);
		return -1;
	}
	if (pid == 0) {
		/* Barnet: utdata till pipen, inget annat av skalets, signalerna som vanligt. */
		dup2(pfd[1], STDOUT_FILENO);
		dup2(pfd[1], STDERR_FILENO);
		close_range(3, ~0U, 0);
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		execvp(argv[0], argv);
		dprintf(STDERR_FILENO, "%s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	close(pfd[1]);
	/* systemctl svarar när jobbet ligger i kö; utdata rad för rad till loggen. */
	char buf[1024];
	size_t n = 0;
	uint64_t end = pk_now_us() + PK_POWER_EXEC_MS * 1000ULL;
	for (;;) {
		uint64_t now = pk_now_us();
		struct pollfd pl = { pfd[0], POLLIN, 0 };
		if (now >= end || poll(&pl, 1, (int)((end - now) / 1000) + 1) <= 0) {
			if (errno == EINTR && pk_now_us() < end)
				continue;
			break;
		}
		ssize_t r = read(pfd[0], buf + n, sizeof(buf) - 1 - n);
		if (r <= 0)
			break;
		n += (size_t)r;
		if (n == sizeof(buf) - 1)
			break;
	}
	close(pfd[0]);
	buf[n] = 0;
	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n"))
		fprintf(log, "pekskal: %s: %s\n", argv[0], line);
	int st;
	pid_t w;
	while ((w = waitpid(pid, &st, pk_now_us() < end ? 0 : WNOHANG)) < 0 && errno == EINTR)
		;
	if (w != pid) {
		fprintf(log, "pekskal: %s svarar inte\n", argv[0]);
		return -1;
	}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int pk_power_grab(int fd, const char *path, FILE *log)
{
	if (ioctl(fd, EVIOCGRAB, 1)) {
		if (log)
			fprintf(log, "pekskal: strömknappen %s gick inte att ta (EVIOCGRAB: %s); den lämnas åt "
				     "systemet (logind stänger av vid tryck)\n", path ? path : "?", strerror(errno));
		close(fd);
		return -1;
	}
	return 0;
}

int pk_power_open_input(const char *path, const int *skip, int nskip, FILE *log)
{
	int fd = pk_input_open(path, EV_KEY, KEY_POWER, skip, nskip, log);
	if (fd < 0) {
		if (log)
			fprintf(log, "pekskal: ingen strömknapp\n");
		return -1;
	}
	return pk_power_grab(fd, path, log) ? -1 : fd;
}

int pk_power_read(struct pk_power *p, int fd, bool *dropped, uint64_t now_us)
{
	struct input_event ev[16];
	for (;;) {
		ssize_t n = read(fd, ev, sizeof(ev));
		if (n < 0)
			return errno == EAGAIN ? 0 : -1;
		if (n == 0)
			return -1;
		for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++) {
			if (ev[i].type == EV_SYN && ev[i].code == SYN_DROPPED) {
				/* Släppet kan vara borta: hellre inget tryck än ett långt som aldrig tar slut. */
				*dropped = true;
				pk_powerkey_release(&p->key);
			} else if (*dropped) {
				if (ev[i].type == EV_SYN && ev[i].code == SYN_REPORT)
					*dropped = false;
			} else {
				pk_power_input(p, &ev[i], now_us);
			}
		}
	}
}
