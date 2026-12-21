/*
 * Värdtester för strömknappen: knapplogiken med falsk klocka, skärmen av och på och menyn genom
 * ett headless-skal (hem, tangentbord, wayland, appar), och kommandot genom en falsk exec.
 * Värdens /dev/input rörs aldrig, och reboot/poweroff körs aldrig.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <poll.h>
#include <arpa/inet.h>
#include <unistd.h>

#include <linux/input.h>

#include "audio.h"
#include "battery.h"
#include "cgroup.h"
#include "chime.h"
#include "display_priv.h"
#include "orient.h"
#include "power.h"
#include "powerkey.h"
#include "prio.h"
#include "sleep.h"
#include "surface.h"
#include "ui_shell.h"
#include "wake.h"
#include "wifi.h"
#include "wl_app.h"
#include "wl_server.h"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

#define CHECK_EQ(a, b)                                                                     \
	do {                                                                               \
		long long _a = (a), _b = (b);                                              \
		checks++;                                                                  \
		if (_a != _b) {                                                            \
			failed++;                                                          \
			fprintf(stderr, "%s:%d: FEL: %s = %lld, väntade %lld\n", __FILE__, \
				__LINE__, #a, _a, _b);                                     \
		}                                                                          \
	} while (0)

#define MS 1000ULL

static void test_powerkey(void)
{
	struct pk_powerkey k;
	pk_powerkey_init(&k);
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_powerkey_deadline(&k), 0);

	/* Kort: inget vid ned, kort vid släpp före 700 ms. */
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_deadline(&k), t + 700 * MS);
	CHECK_EQ(pk_powerkey_tick(&k, t + 699 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 699 * MS), PK_POWER_SHORT);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);
	CHECK_EQ(pk_powerkey_tick(&k, t + 800 * MS), PK_POWER_NONE);

	/* Långt: vid 700 ms medan knappen hålls, en gång; släppet ger inget. Upprepning ignoreras. */
	t = 3000 * MS;
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 2, t + 300 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t + 400 * MS), PK_POWER_NONE); /* dubbel ned */
	CHECK_EQ(pk_powerkey_deadline(&k), t + 700 * MS);
	CHECK_EQ(pk_powerkey_tick(&k, t + 700 * MS), PK_POWER_LONG);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);
	CHECK_EQ(pk_powerkey_tick(&k, t + 900 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 2, t + 950 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 2000 * MS), PK_POWER_NONE);

	/* Sen väckning: släppt efter 700 ms utan att tick hann = långt, inte kort. */
	t = 6000 * MS;
	pk_powerkey_key(&k, KEY_POWER, 1, t);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 700 * MS), PK_POWER_LONG);

	/* Släpp utan ned, andra knappar: inget. */
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_VOLUMEUP, 1, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);

	/* Tappad (SYN_DROPPED): släppt utan handling, och nästa tryck börjar om. */
	t = 9000 * MS;
	pk_powerkey_key(&k, KEY_POWER, 1, t);
	pk_powerkey_release(&k);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);
	CHECK_EQ(pk_powerkey_tick(&k, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t + 900 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 1000 * MS), PK_POWER_SHORT);
}

#define SCREEN_W 800
#define SCREEN_H 1280
#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

/* Skalet i miniatyr, som main kopplar det. */
static struct {
	struct pk_display *disp;
	struct pk_comp comp;
	struct pk_ui ui;
	struct pk_wl *wl;
	struct pk_app app;
	struct pk_power power;
	int flips;
	int passed; /* pekhändelser som gick vidare till skalet */
	/* Falsk exec: det senaste kommandot, och vad den svarar. */
	char cmd[64];
	int execs, exec_status;
	int quits, quit_status; /* falsk quit: Starta om skalet */
} S;

static void on_flip(void *data, uint64_t t_us)
{
	(void)data;
	S.flips++;
	pk_wl_flip_done(S.wl, t_us);
}

static int fake_exec(void *data, char *const argv[])
{
	(void)data;
	S.execs++;
	snprintf(S.cmd, sizeof(S.cmd), "%s %s", argv[0], argv[1] ? argv[1] : "");
	return S.exec_status;
}

static void fake_quit(void *data, int status)
{
	(void)data;
	S.quits++;
	S.quit_status = status;
}

static FILE *logf;

static int rig_open(void)
{
	memset(&S, 0, sizeof(S));
	struct pk_metrics m = { SCREEN_W, SCREEN_H, 107, 172 };
	S.disp = pk_display_open_headless(SCREEN_W, SCREEN_H);
	pk_display_set_flip_cb(S.disp, on_flip, NULL);
	pk_comp_init(&S.comp, SCREEN_W, SCREEN_H);
	CHECK_EQ(pk_ui_init(&S.ui, &S.comp, &m, FONT), 0);
	S.wl = pk_wl_create(&S.comp, S.disp, m.w_mm, m.h_mm);
	CHECK(S.wl != NULL);
	if (!S.wl)
		return -1;
	CHECK_EQ(pk_app_init(&S.app, &S.ui, S.wl, NULL), 0);
	CHECK_EQ(pk_app_set_command(&S.app, "true", geteuid() ? "phablet" : "nobody"), 0);
	if (!logf) /* öppen hela körningen: test_chime och andra använder den utan rigg */
		logf = fopen("/dev/null", "w");
	CHECK_EQ(pk_power_init(&S.power, &S.ui, S.disp, S.wl, &S.app, logf), 0);
	S.power.exec = fake_exec;
	S.power.quit = fake_quit;
	return 0;
}

static void rig_close(void)
{
	pk_app_finish(&S.app);
	pk_wl_destroy(S.wl);
	pk_ui_finish(&S.ui);
	pk_comp_finish(&S.comp);
	pk_display_close(S.disp);
}

/* Ett varv som mains prepare: strömmen först, sedan målning och flip om skärmen får. */
static void frame(uint64_t now)
{
	if (pk_power_prepare(&S.power, now) && pk_comp_has_damage(&S.comp) && !pk_display_flip_pending(S.disp)) {
		pk_comp_paint(&S.comp, pk_display_back(S.disp));
		CHECK_EQ(pk_display_flip(S.disp), 0);
	}
	pk_wl_flush(S.wl);
}

/* Som mains touch-callback: strömmen först, sedan resten av skalet. */
static void touch(enum pk_touch_type type, int slot, int x, int y, uint64_t now)
{
	struct pk_touch_event ev = { type, slot, x, y, now };
	if (pk_power_touch(&S.power, &ev, now))
		return;
	S.passed++;
	pk_app_touch(&S.app, &ev);
}

static void tap(int x, int y, uint64_t now)
{
	touch(PK_TOUCH_DOWN, 0, x, y, now);
	touch(PK_TOUCH_UP, 0, x, y, now + 50 * MS);
}

static uint32_t screen_px(int x, int y)
{
	return *pk_fb_at(pk_display_front(S.disp), x, y) & 0xffffff;
}

/* Mitten av menyknappen i på skärmen. */
static void btn_center(int i, int *x, int *y)
{
	const struct pk_power *p = &S.power;
	*x = p->rect.x + p->btn[i].x + p->btn[i].w / 2;
	*y = p->rect.y + p->btn[i].y + p->btn[i].h / 2;
}

static void key(int value, uint64_t now)
{
	struct input_event ev = { .type = EV_KEY, .code = KEY_POWER, .value = value };
	pk_power_input(&S.power, &ev, now);
}

static void test_screen(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	frame(t);
	CHECK_EQ(S.flips, 1); /* hemmets första bild */
	uint32_t home = screen_px(5, SCREEN_H / 2);

	/* Ett finger nere när skärmen släcks får sitt UP; allt nytt kastas. */
	touch(PK_TOUCH_DOWN, 1, 400, 1200, t);
	CHECK_EQ(S.passed, 1);

	/* Kort tryck med knappen: av. Flip på väg: DPMS väntar på den. */
	pk_surface_damage(&S.comp, PK_SURF_BG, (struct pk_rect){ 0, 0, 10, 10 });
	pk_comp_paint(&S.comp, pk_display_back(S.disp));
	S.disp->pending = true; /* headless flippar direkt; här är en på väg */
	bool uclamp = !pk_prio_uclamp(PK_PRIO_UCLAMP_MIN, NULL);
	key(1, t);
	CHECK(pk_power_screen_on(&S.power));
	key(0, t + 100 * MS);
	CHECK(!pk_power_screen_on(&S.power));
	if (uclamp) /* skalet går inte på full frekvens i vilan */
		CHECK_EQ(pk_prio_uclamp_get(), 0);
	frame(t + 101 * MS);
	CHECK(pk_display_on(S.disp));
	pk_display_flip_done(S.disp, t + 110 * MS);
	int flips = S.flips;
	frame(t + 120 * MS);
	CHECK(!pk_display_on(S.disp));

	/* Av: ingen målning, inga flippar, tryck kastas (kön töms ändå: de läses och slängs). */
	touch(PK_TOUCH_MOTION, 1, 410, 1200, t + 130 * MS);
	touch(PK_TOUCH_UP, 1, 410, 1200, t + 140 * MS);
	CHECK_EQ(S.passed, 3);
	unsigned seq = S.comp.seq;
	tap(100, 100, t + 200 * MS);
	tap(400, 1200, t + 300 * MS); /* tangentbordet: skulle ha skrivit */
	CHECK_EQ(S.passed, 3);
	CHECK_EQ(S.comp.seq, seq);
	pk_fb_fill(pk_surface_fb(&S.comp, PK_SURF_BG), (struct pk_rect){ 0, 0, SCREEN_W, SCREEN_H }, 0x123456);
	pk_surface_damage(&S.comp, PK_SURF_BG, (struct pk_rect){ 0, 0, 10, 10 });
	for (int i = 0; i < 5; i++)
		frame(t + 400 * MS + i);
	CHECK_EQ(S.flips, flips);
	CHECK_EQ(screen_px(5, SCREEN_H / 2), home);

	/* Volymknapparna och annat i skalet ändrar ytor medan den är av; på: allt ritas om. */
	pk_power_action(&S.power, PK_POWER_SHORT, t + 500 * MS);
	CHECK(pk_power_screen_on(&S.power));
	CHECK(pk_display_on(S.disp));
	if (uclamp)
		CHECK_EQ(pk_prio_uclamp_get(), PK_PRIO_UCLAMP_MIN);
	CHECK(pk_comp_has_damage(&S.comp));
	frame(t + 501 * MS);
	CHECK_EQ(S.flips, flips + 1);
	CHECK_EQ(screen_px(5, SCREEN_H / 2), 0x123456); /* hela, inte bara den skadade rutan */
	CHECK_EQ(screen_px(SCREEN_W - 1, 300), 0x123456);
	tap(100, 100, t + 600 * MS);
	CHECK_EQ(S.passed, 5);

	/* Av och på igen innan prepare hann: skärmen släcktes aldrig. */
	pk_power_action(&S.power, PK_POWER_SHORT, t + 700 * MS);
	pk_power_action(&S.power, PK_POWER_SHORT, t + 710 * MS);
	frame(t + 720 * MS);
	CHECK(pk_display_on(S.disp));
	CHECK(pk_power_screen_on(&S.power));

	/* Långt tryck medan skärmen är av: på först, sedan menyn. */
	pk_power_action(&S.power, PK_POWER_SHORT, t + 800 * MS);
	frame(t + 801 * MS);
	CHECK(!pk_display_on(S.disp));
	key(1, t + 900 * MS);
	CHECK_EQ(pk_power_deadline(&S.power), t + 1600 * MS);
	pk_power_tick(&S.power, t + 1599 * MS);
	CHECK(!pk_power_screen_on(&S.power));
	pk_power_tick(&S.power, t + 1600 * MS);
	CHECK(pk_power_screen_on(&S.power));
	CHECK(pk_display_on(S.disp));
	CHECK(S.power.menu);
	CHECK(S.comp.surf[PK_SURF_MENU].visible);
	key(0, t + 2000 * MS); /* släppet efter ett långt: inget */
	CHECK(S.power.menu);
	CHECK(pk_power_screen_on(&S.power));
	rig_close();
}

static void rotated(void *data, const struct pk_metrics *m)
{
	(void)data;
	CHECK_EQ(pk_power_set_metrics(&S.power, m), 0);
}

/* Menyn i 107x172 mm (800x1280): mitt på, knappar minst 12 mm höga, inga överlapp. */
static void test_menu_layout(void)
{
	if (rig_open())
		return;
	const struct pk_power *p = &S.power;
	double px_per_mm = SCREEN_H / 172.0;
	CHECK(p->rect.x >= 0 && p->rect.y >= 0);
	CHECK(p->rect.x + p->rect.w <= SCREEN_W && p->rect.y + p->rect.h <= SCREEN_H);
	CHECK(abs(p->rect.x + p->rect.w / 2 - SCREEN_W / 2) <= 1);
	CHECK(abs(p->rect.y + p->rect.h / 2 - SCREEN_H / 2) <= 1);
	for (int i = 0; i < PK_POWER_BUTTONS; i++) {
		struct pk_rect b = p->btn[i];
		CHECK(b.h >= 12 * px_per_mm);
		CHECK(b.w >= 40 * px_per_mm);
		CHECK(pk_rect_contains((struct pk_rect){ 0, 0, p->rect.w, p->rect.h }, b));
		for (int j = 0; j < i; j++)
			CHECK(pk_rect_empty(pk_rect_intersect(b, p->btn[j])));
	}
	/* Ordningen uppifrån: Starta om skalet, Starta om, Stäng av, Starta om ljudet, Labbläge, Rotation,
	 * Notisljud, Batteriskydd, Avbryt. */
	CHECK(p->btn[PK_POWER_SHELL].y < p->btn[PK_POWER_REBOOT].y);
	CHECK(p->btn[PK_POWER_REBOOT].y < p->btn[PK_POWER_POWEROFF].y);
	CHECK(p->btn[PK_POWER_POWEROFF].y < p->btn[PK_POWER_AUDIO].y);
	CHECK(p->btn[PK_POWER_AUDIO].y < p->btn[PK_POWER_LAB].y);
	CHECK(p->btn[PK_POWER_LAB].y < p->btn[PK_POWER_ROT].y);
	CHECK(p->btn[PK_POWER_ROT].y < p->btn[PK_POWER_CHIME].y);
	CHECK(p->btn[PK_POWER_CHIME].y < p->btn[PK_POWER_GUARD].y);
	CHECK(p->btn[PK_POWER_GUARD].y < p->btn[PK_POWER_CANCEL].y);

	/* Synlig och överst: menyns färg på skärmen, inte hemmets. */
	pk_power_action(&S.power, PK_POWER_LONG, 1000 * MS);
	frame(1000 * MS);
	int x, y;
	btn_center(PK_POWER_CANCEL, &x, &y);
	uint32_t cancel = screen_px(p->rect.x + p->btn[PK_POWER_CANCEL].x + 2, y);
	btn_center(PK_POWER_REBOOT, &x, &y);
	uint32_t reboot = screen_px(p->rect.x + p->btn[PK_POWER_REBOOT].x + 2, y);
	CHECK(cancel != reboot);
	CHECK(screen_px(p->rect.x + 1, p->rect.y + 1) != reboot);
	pk_fb_write_ppm(pk_display_front(S.disp), "power_menu.ppm");

	/* Skärmen vrids medan menyn är öppen (som main: rot_cb): mitt på den liggande skärmen, lägre
	 * knappar som ryms, ritad igen; Avbryt fungerar i skärmens koordinater. */
	S.app.rot_cb = rotated;
	pk_app_set_device_rot(&S.app, 1);
	CHECK(S.power.menu && S.comp.surf[PK_SURF_MENU].visible);
	CHECK(p->rect.x >= 0 && p->rect.y > 0 && p->rect.x + p->rect.w <= SCREEN_H && p->rect.y + p->rect.h < SCREEN_W);
	CHECK(abs(p->rect.x + p->rect.w / 2 - SCREEN_H / 2) <= 1);
	CHECK(abs(p->rect.y + p->rect.h / 2 - SCREEN_W / 2) <= 1);
	for (int i = 0; i < PK_POWER_BUTTONS; i++) {
		struct pk_rect b = p->btn[i];
		CHECK(b.h >= PK_ZONE_MIN_MM * px_per_mm);
		CHECK(pk_rect_contains((struct pk_rect){ 0, 0, p->rect.w, p->rect.h }, b));
		for (int j = 0; j < i; j++)
			CHECK(pk_rect_empty(pk_rect_intersect(b, p->btn[j])));
	}
	frame(1100 * MS);
	frame(1110 * MS);
	pk_comp_to_phys(&S.comp, p->rect.x + p->btn[PK_POWER_REBOOT].x + 2, p->rect.y + p->btn[PK_POWER_REBOOT].y + 2, &x, &y);
	CHECK_EQ(screen_px(x, y), reboot);
	pk_fb_write_ppm(pk_display_front(S.disp), "power_menu_rot.ppm");
	btn_center(PK_POWER_CANCEL, &x, &y);
	touch(PK_TOUCH_DOWN, 0, x, y, 1200 * MS);
	touch(PK_TOUCH_UP, 0, x, y, 1250 * MS);
	CHECK(!S.power.menu);
	rig_close();
}

static void test_menu_choice(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y, x2, y2;

	/* Avbryt stänger, och ett kort tryck stänger. Utanför menyn: tas men gör inget. */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	CHECK(S.power.menu);
	tap(5, 5, t);
	CHECK_EQ(S.passed, 0);
	CHECK(S.power.menu);
	btn_center(PK_POWER_CANCEL, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK(!S.power.menu);
	CHECK(!S.comp.surf[PK_SURF_MENU].visible);
	pk_power_action(&S.power, PK_POWER_LONG, t + 200 * MS);
	pk_power_action(&S.power, PK_POWER_LONG, t + 210 * MS); /* redan öppen */
	CHECK(S.power.menu);
	pk_power_action(&S.power, PK_POWER_SHORT, t + 300 * MS);
	CHECK(!S.power.menu);
	CHECK(pk_power_screen_on(&S.power)); /* stängde menyn, släckte inte */

	/* Ned på en knapp, upp på en annan: inget val. */
	pk_power_action(&S.power, PK_POWER_LONG, t + 400 * MS);
	btn_center(PK_POWER_REBOOT, &x, &y);
	btn_center(PK_POWER_CANCEL, &x2, &y2);
	touch(PK_TOUCH_DOWN, 0, x, y, t + 500 * MS);
	CHECK_EQ(S.power.pressed, PK_POWER_REBOOT);
	touch(PK_TOUCH_MOTION, 0, x2, y2, t + 520 * MS);
	touch(PK_TOUCH_UP, 0, x2, y2, t + 540 * MS);
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);

	/* Starta om: inga appar kör, så kommandot körs i nästa prepare. */
	tap(x, y, t + 600 * MS);
	CHECK_EQ(S.power.chosen, PK_POWER_REBOOT);
	CHECK_EQ(S.execs, 0);
	frame(t + 700 * MS);
	CHECK_EQ(S.execs, 1);
	CHECK(!strcmp(S.cmd, "systemctl reboot"));
	frame(t + 800 * MS);
	CHECK_EQ(S.execs, 1); /* en gång */
	pk_power_action(&S.power, PK_POWER_SHORT, t + 900 * MS); /* inget ångrar ett val */
	CHECK(S.power.menu);
	CHECK(pk_power_screen_on(&S.power));
	rig_close();

	/* Stäng av, och kommandot går fel: menyn stängs och skalet går vidare. */
	if (rig_open())
		return;
	S.exec_status = 1;
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_POWEROFF, &x, &y);
	tap(x, y, t + 100 * MS);
	pk_power_tick(&S.power, t + 200 * MS);
	CHECK_EQ(S.execs, 1);
	CHECK(!strcmp(S.cmd, "systemctl poweroff"));
	CHECK(!S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	tap(100, 100, t + 300 * MS);
	CHECK_EQ(S.passed, 2);
	rig_close();
}

/* En app som kör får close (här: ingen klient, så SIGTERM direkt); kommandot väntar tills den
 * gått, högst PK_POWER_CLOSE_MS. */
static pid_t fake_app(bool ignore_term)
{
	pid_t pid = fork();
	if (pid == 0) {
		/* Inte testets utdata (make väntar annars på den), och aldrig längre än 10 s. */
		int null = open("/dev/null", O_WRONLY);
		dup2(null, STDOUT_FILENO);
		dup2(null, STDERR_FILENO);
		alarm(10);
		setsid();
		if (ignore_term)
			signal(SIGTERM, SIG_IGN);
		for (;;)
			pause();
	}
	return pid;
}

static void test_close_apps(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y;
	struct pk_app_entry *e = &S.app.e[0];
	CHECK(e->used);
	e->pid = fake_app(false);
	usleep(20000); /* setsid före SIGTERM till gruppen */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_REBOOT, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK_EQ(pk_power_deadline(&S.power), t + 150 * MS + PK_POWER_CLOSE_MS * MS);
	frame(t + 200 * MS);
	CHECK_EQ(S.execs, 0);
	for (int i = 0; i < 100 && e->pid; i++) {
		usleep(10000);
		pk_app_reap(&S.app);
	}
	CHECK_EQ(e->pid, 0);
	frame(t + 300 * MS);
	CHECK_EQ(S.execs, 1);
	rig_close();

	/* Den som inte går: kommandot körs ändå när tiden är ute. */
	if (rig_open())
		return;
	e = &S.app.e[0];
	pid_t pid = e->pid = fake_app(true);
	usleep(20000);
	pk_power_action(&S.power, PK_POWER_LONG, t);
	tap(x, y, t + 100 * MS);
	frame(t + 200 * MS);
	pk_app_reap(&S.app);
	pk_power_tick(&S.power, t + 150 * MS + PK_POWER_CLOSE_MS * MS - 1);
	CHECK_EQ(S.execs, 0);
	pk_power_tick(&S.power, t + 150 * MS + PK_POWER_CLOSE_MS * MS);
	CHECK_EQ(S.execs, 1);
	CHECK(e->pid != 0);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	e->pid = 0;
	rig_close();
}

/* Starta om skalet: apparna stängs som vid omstart, sedan quit med PK_POWER_RESTART_STATUS och inget
 * kommando. Utan quit: menyn stängs och skalet går vidare. */
static void test_restart_shell(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y;
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_SHELL, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK_EQ(S.power.chosen, PK_POWER_SHELL);
	CHECK_EQ(S.quits, 0);
	frame(t + 200 * MS);
	CHECK_EQ(S.quits, 1);
	CHECK_EQ(S.quit_status, PK_POWER_RESTART_STATUS);
	CHECK_EQ(S.execs, 0);
	CHECK_EQ(pk_power_deadline(&S.power), 0);
	frame(t + 300 * MS);
	CHECK_EQ(S.quits, 1); /* en gång */
	CHECK_EQ(pk_power_restart_shell(&S.power, t + 400 * MS), -1);
	rig_close();

	/* Utan quit (inget main): menyn stängs, skalet går vidare. */
	if (rig_open())
		return;
	S.power.quit = NULL;
	pk_power_action(&S.power, PK_POWER_LONG, t);
	tap(x, y, t + 100 * MS);
	frame(t + 200 * MS);
	CHECK(!S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	CHECK_EQ(S.execs, 0);
	rig_close();

	/* pk_power_restart_shell (pkctl) med skärmen av: tänds, menyn visar vad som händer. En app som
	 * kör får close först; quit väntar på den. */
	if (rig_open())
		return;
	struct pk_app_entry *e = &S.app.e[0];
	e->pid = fake_app(false);
	usleep(20000);
	pk_power_action(&S.power, PK_POWER_SHORT, t);
	frame(t + 10 * MS);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK_EQ(pk_power_restart_shell(&S.power, t + 100 * MS), 0);
	CHECK(pk_power_screen_on(&S.power));
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, PK_POWER_SHELL);
	frame(t + 200 * MS);
	CHECK_EQ(S.quits, 0);
	for (int i = 0; i < 100 && e->pid; i++) {
		usleep(10000);
		pk_app_reap(&S.app);
	}
	CHECK_EQ(e->pid, 0);
	frame(t + 300 * MS);
	CHECK_EQ(S.quits, 1);
	rig_close();
}

/* Ljudet med falska steg: inga som håller kortet, barnen avslutas när testet säger det. */
static int audio_spawns, audio_opens;
static void a_nop(void *d) { (void)d; }
static bool a_open(void *d) { (void)d; audio_opens++; return true; }
static int a_holders(void *d, struct pk_audio_holder *h, int max) { (void)d, (void)h, (void)max; return 0; }
static pid_t a_spawn(void *d, char *const argv[]) { (void)d, (void)argv; return 1000 + audio_spawns++; }
static bool a_ready(void *d) { (void)d; return true; }
static void a_hung(void *d, uint64_t now, bool first) { (void)d, (void)now, (void)first; }
static const struct pk_audio_ops audio_ops = { .mixer_close = a_nop, .mixer_open = a_open, .release = a_nop,
					       .holders = a_holders, .spawn = a_spawn, .card_ready = a_ready,
					       .hung = a_hung };

static pid_t reaped;
static int reaped_status;
static void on_reap(void *d, pid_t pid, int status)
{
	(void)d;
	reaped = pid;
	reaped_status = status;
}

/* Barnen modprobe -r, modprobe och alsactl avslutas med status 0, ett i taget. */
static void audio_children_done(struct pk_audio *a, uint64_t now)
{
	pk_audio_tick(a, now + PK_AUDIO_STEP_MS * MS); /* ingen håller kortet: modprobe -r */
	for (int i = 0; i < 3 && a->child; i++)
		CHECK(pk_audio_child(a, a->child, 0, now + (i + 2) * PK_AUDIO_STEP_MS * MS));
}

/* Starta om ljudet: menyn visar vad som händer och stängs när det är klart; apparna stängs inte. */
static void test_restart_audio(void)
{
	if (rig_open())
		return;
	struct pk_audio audio;
	pk_audio_init(&audio, &audio_ops, NULL, logf);
	audio_spawns = audio_opens = 0;
	uint64_t t = 1000 * MS;
	int x, y;

	/* Utan ljud: menyn stängs, inget val. pkctl: fel. */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_AUDIO, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK(!S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	CHECK_EQ(pk_power_restart_audio(&S.power, t + 200 * MS, PK_POWER_AUDIO_MANUAL), -1);
	CHECK(!S.power.menu);

	S.power.audio = &audio;
	struct pk_app_entry *e = &S.app.e[0];
	pid_t pid = e->pid = fake_app(false);
	pk_power_action(&S.power, PK_POWER_LONG, t + 300 * MS);
	tap(x, y, t + 400 * MS);
	CHECK_EQ(S.power.chosen, PK_POWER_AUDIO);
	CHECK(S.power.menu);
	CHECK(pk_audio_busy(&audio));
	CHECK_EQ(e->closing, 0); /* appen får vara kvar: håller den kortet dödar ljudet den */
	CHECK_EQ(pk_power_deadline(&S.power), 0);
	CHECK_EQ(pk_power_restart_audio(&S.power, t + 450 * MS, PK_POWER_AUDIO_MANUAL), -1); /* pågår */
	frame(t + 500 * MS);
	CHECK(S.power.menu);
	/* Ett tryck i menyn medan det pågår: tas, gör inget. */
	tap(x, y, t + 550 * MS);
	CHECK_EQ(S.passed, 0);
	CHECK_EQ(S.power.chosen, PK_POWER_AUDIO);
	audio_children_done(&audio, t + 600 * MS);
	CHECK(!pk_audio_busy(&audio));
	CHECK_EQ(audio_spawns, 3);
	CHECK_EQ(audio_opens, 1);
	frame(t + 2000 * MS);
	CHECK(!S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	CHECK_EQ(S.execs, 0);
	CHECK_EQ(S.quits, 0);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	e->pid = 0;

	/* pkctl med skärmen av: tänds, menyn visar vad som händer. Kort tryck under tiden släcker. */
	t += 5000 * MS;
	pk_power_action(&S.power, PK_POWER_SHORT, t);
	frame(t + 10 * MS);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK_EQ(pk_power_restart_audio(&S.power, t + 100 * MS, PK_POWER_AUDIO_MANUAL), 0);
	CHECK(pk_power_screen_on(&S.power));
	CHECK(S.power.menu);
	CHECK(!S.power.hung);
	pk_power_action(&S.power, PK_POWER_SHORT, t + 200 * MS);
	CHECK(!pk_power_screen_on(&S.power));
	pk_power_action(&S.power, PK_POWER_SHORT, t + 300 * MS);
	CHECK(pk_power_screen_on(&S.power));
	audio_children_done(&audio, t + 400 * MS);
	frame(t + 2000 * MS);
	CHECK(!S.power.menu);

	/* Hänget med skärmen på: notisen, två rader. */
	t += 5000 * MS;
	CHECK_EQ(pk_power_restart_audio(&S.power, t, PK_POWER_AUDIO_NOTICE), 0);
	CHECK(S.power.menu);
	CHECK(S.power.hung);
	frame(t + 100 * MS);
	pk_fb_write_ppm(pk_display_front(S.disp), "power_audio_hung.ppm");
	audio_children_done(&audio, t + 200 * MS);
	frame(t + 2000 * MS);
	CHECK(!S.power.menu);
	CHECK(!S.power.hung);

	/* Hänget med skärmen av: förblir av, ingen meny; ljudet startas om ändå. */
	t += 5000 * MS;
	pk_power_action(&S.power, PK_POWER_SHORT, t);
	frame(t + 10 * MS);
	CHECK_EQ(pk_power_restart_audio(&S.power, t + 100 * MS, PK_POWER_AUDIO_NOTICE), 0);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK(!S.power.menu);
	CHECK(pk_audio_busy(&audio));
	audio_children_done(&audio, t + 200 * MS);
	frame(t + 2000 * MS);
	CHECK_EQ(S.power.chosen, -1);
	CHECK(!pk_power_screen_on(&S.power));

	/* Barn som inte är appar (modprobe, alsactl) går till reap_cb, med status. */
	S.app.reap_cb = on_reap;
	pid_t child = fork();
	if (child == 0)
		_exit(3);
	for (int i = 0; i < 100 && reaped != child; i++) {
		usleep(10000);
		pk_app_reap(&S.app);
	}
	CHECK_EQ(reaped, child);
	CHECK(WIFEXITED(reaped_status) && WEXITSTATUS(reaped_status) == 3);

	/* Ljudvaktens senare försök med skärmen på: ingen meny. */
	t += 5000 * MS;
	pk_power_action(&S.power, PK_POWER_SHORT, t);
	CHECK(pk_power_screen_on(&S.power));
	CHECK_EQ(pk_power_restart_audio(&S.power, t + 100 * MS, PK_POWER_AUDIO_QUIET), 0);
	CHECK(!S.power.menu);
	CHECK_EQ(S.power.chosen, PK_POWER_AUDIO);
	audio_children_done(&audio, t + 200 * MS);
	frame(t + 2000 * MS);
	CHECK_EQ(S.power.chosen, -1);

	/* Ett annat val pågår: hänget väntar. */
	pk_power_action(&S.power, PK_POWER_SHORT, t + 3000 * MS);
	CHECK_EQ(pk_power_restart_shell(&S.power, t + 3100 * MS), 0);
	CHECK_EQ(pk_power_restart_audio(&S.power, t + 3200 * MS, PK_POWER_AUDIO_NOTICE), -1);
	CHECK(!pk_audio_busy(&audio));
	rig_close();
}

/* Riktig exec (inte systemctl): status och utdata till loggen. Grab på något som inte är en
 * evdev-enhet: en rad i loggen, fd:n stängd. */
static void test_exec_grab(void)
{
	char *text = NULL;
	size_t len = 0;
	FILE *log = open_memstream(&text, &len);
	char *ok[] = { "true", NULL }, *bad[] = { "sh", "-c", "echo hej >&2; exit 3", NULL };
	char *none[] = { "pekskal-finns-inte", NULL };
	CHECK_EQ(pk_power_exec_default(log, ok), 0);
	CHECK_EQ(pk_power_exec_default(log, bad), 3);
	CHECK_EQ(pk_power_exec_default(log, none), 127);
	int fds[2];
	CHECK_EQ(pipe(fds), 0);
	CHECK_EQ(pk_power_grab(fds[0], "/dev/input/eventX", log), -1);
	CHECK(fcntl(fds[0], F_GETFD) == -1 && errno == EBADF);
	close(fds[1]);
	fclose(log);
	CHECK(strstr(text, "pekskal: sh: hej") != NULL);
	CHECK(strstr(text, "pekskal-finns-inte") != NULL);
	CHECK(strstr(text, "/dev/input/eventX gick inte att ta") != NULL);
	free(text);
}

static void put(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

/* Innehållet i path, "" om den inte finns. */
static const char *got(const char *path)
{
	static char buf[256];
	buf[0] = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		size_t n = fread(buf, 1, sizeof(buf) - 1, f);
		buf[n] = 0;
		fclose(f);
	}
	return buf;
}

/* En falsk cgroupfs: katalogerna som kärnan skulle ha fyllt med cgroup.freeze och cgroup.procs. */
static void fake_cg_files(const char *dir)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/cgroup.freeze", dir);
	put(path, "0");
	snprintf(path, sizeof(path), "%s/cgroup.procs", dir);
	put(path, "");
}

/* Apparnas cgroups mot en falsk cgroupfs: egen cgroup ur /proc/self/cgroup, städning efter ett
 * tidigare skal, barnet som lägger sig i sin cgroup, frys och tina. */
static void test_cgroup(void)
{
	char root[] = "cg_XXXXXX", path[512], dir[256];
	CHECK(mkdtemp(root) != NULL);

	/* /proc/self/cgroup: bara v2-raden räknas. */
	snprintf(path, sizeof(path), "%s/self", root);
	put(path, "1:name=systemd:/x\n0::/system.slice/pekskal.service\n");
	CHECK_EQ(pk_cg_own(path, "/sys/fs/cgroup", dir, sizeof(dir)), 0);
	CHECK(!strcmp(dir, "/sys/fs/cgroup/system.slice/pekskal.service"));
	put(path, "0::/\n");
	CHECK_EQ(pk_cg_own(path, "/sys/fs/cgroup", dir, sizeof(dir)), 0);
	CHECK(!strcmp(dir, "/sys/fs/cgroup"));
	put(path, "1:cpu:/x\n");
	CHECK_EQ(pk_cg_own(path, "/sys/fs/cgroup", dir, sizeof(dir)), -1);

	/* Ett tidigare skal lämnade app-3 fryst (med en process kvar: står kvar, tinad) och app-5 tom. */
	snprintf(dir, sizeof(dir), "%s/cg", root);
	mkdir(dir, 0755);
	snprintf(path, sizeof(path), "%s/app-3", dir);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/app-3/cgroup.freeze", dir);
	put(path, "1");
	snprintf(path, sizeof(path), "%s/app-5", dir);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/annan", dir);
	mkdir(path, 0755);
	struct pk_cgroup cg;
	FILE *log = fopen("/dev/null", "w");
	CHECK_EQ(pk_cg_init(&cg, "", log), -1);
	CHECK(!cg.ok);
	char out[256];
	CHECK_EQ(pk_cg_app_dir(&cg, 0, out, sizeof(out)), -1); /* av: ingen cgroup */
	CHECK_EQ(pk_cg_init(&cg, dir, log), 0);
	CHECK(cg.ok);
	snprintf(path, sizeof(path), "%s/app-3/cgroup.freeze", dir);
	CHECK(!strcmp(got(path), "0"));
	snprintf(path, sizeof(path), "%s/app-5", dir);
	CHECK(access(path, F_OK) != 0);
	snprintf(path, sizeof(path), "%s/annan", dir);
	CHECK_EQ(access(path, F_OK), 0); /* inte vår */

	/* Appens cgroup; barnet lägger sig där ('0' till cgroup.procs) före exec. */
	CHECK_EQ(pk_cg_app_dir(&cg, 1, out, sizeof(out)), 0);
	snprintf(path, sizeof(path), "%s/app-1", dir);
	CHECK(!strcmp(out, path));
	CHECK_EQ(pk_cg_app_dir(&cg, 1, out, sizeof(out)), 0); /* finns redan: samma */
	fake_cg_files(out);
	struct pk_launch_user u;
	CHECK_EQ(pk_launch_user(&u, "nobody"), 0);
	int sv[2];
	CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
	pid_t pid = pk_launch("exit 0", &u, sv[1], out, NULL);
	CHECK(pid > 0);
	int st = -1;
	waitpid(pid, &st, 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	close(sv[0]);
	close(sv[1]);
	snprintf(path, sizeof(path), "%s/cgroup.procs", out);
	CHECK(!strcmp(got(path), "0"));

	/* Frys och tina. */
	CHECK_EQ(pk_cg_freeze(&cg, 1, true), 0);
	snprintf(path, sizeof(path), "%s/cgroup.freeze", out);
	CHECK(!strcmp(got(path), "1"));
	CHECK_EQ(pk_cg_freeze(&cg, 1, false), 0);
	CHECK(!strcmp(got(path), "0"));
	CHECK_EQ(pk_cg_freeze(&cg, 7, true), -1); /* finns inte */

	/* Tom cgroup tas bort när appen gått. */
	CHECK_EQ(pk_cg_app_dir(&cg, 2, out, sizeof(out)), 0);
	pk_cg_remove(&cg, 2);
	CHECK(access(out, F_OK) != 0);

	/* Vid avslut: allt tinas, de tomma tas bort. */
	CHECK_EQ(pk_cg_app_dir(&cg, 4, out, sizeof(out)), 0);
	snprintf(path, sizeof(path), "%s/app-1/cgroup.freeze", dir);
	put(path, "1");
	pk_cg_finish(&cg);
	CHECK(!cg.ok);
	CHECK(!strcmp(got(path), "0"));
	CHECK(access(out, F_OK) != 0);
	fclose(log);
	snprintf(path, sizeof(path), "rm -rf %s", root);
	CHECK_EQ(system(path), 0);
}

static void wake_thaw(void *data, int app)
{
	pk_app_thaw(data, app);
}

/* Skärmen av: apparna i en egen cgroup fryses, utom '|bakgrund', inte okända klienter och inte en
 * app som stängs; tinas när skärmen tänds och när appen stängs. */
static void test_app_freeze(void)
{
	if (rig_open())
		return;
	char root[] = "cgapp_XXXXXX", out[256], path[512];
	CHECK(mkdtemp(root) != NULL);
	struct pk_cgroup cg;
	CHECK_EQ(pk_cg_init(&cg, root, logf), 0);
	S.app.cg = &cg;
	struct pk_app_entry *e = S.app.e;
	/* Tre appar som kör, i var sin cgroup; 1 är '|bakgrund'. */
	for (int i = 0; i < 3; i++) {
		e[i].used = true;
		snprintf(e[i].name, sizeof(e[i].name), "app%d", i);
		e[i].pid = 100000 + i; /* skördas aldrig: bara en markering */
		CHECK_EQ(pk_cg_app_dir(&cg, i, out, sizeof(out)), 0);
		fake_cg_files(out);
		e[i].in_cg = true;
	}
	e[1].background = true;
	/* En okänd klient (inte startad av skalet): ingen cgroup. */
	e[3].used = e[3].unknown = true;
	e[3].client = (struct wl_client *)&cg; /* bara icke-NULL; används inte */

	CHECK_EQ(pk_app_freeze(&S.app, true), 2);
	CHECK(e[0].frozen && !e[1].frozen && e[2].frozen && !e[3].frozen);
	snprintf(path, sizeof(path), "%s/app-0/cgroup.freeze", root);
	CHECK(!strcmp(got(path), "1"));
	snprintf(path, sizeof(path), "%s/app-1/cgroup.freeze", root);
	CHECK(!strcmp(got(path), "0")); /* orörd */
	CHECK_EQ(pk_app_freeze(&S.app, true), 2); /* igen: inget nytt */
	e[3].client = NULL;
	e[3].used = e[3].unknown = false;

	/* Skärmen på: alla tinas. app2 har gått under tiden. */
	e[2].pid = 0;
	snprintf(path, sizeof(path), "%s/app-2/cgroup.freeze", root);
	pk_app_freeze(&S.app, false);
	CHECK(!strcmp(got(path), "0"));
	CHECK(!e[0].frozen && !e[2].frozen);
	snprintf(path, sizeof(path), "%s/app-0/cgroup.freeze", root);
	CHECK(!strcmp(got(path), "0"));

	/* Skärmen av igen (app2 kör inte: fryses inte). Ett push till app0 (wake): bara den tinas,
	 * skärmen förblir av. */
	CHECK_EQ(pk_app_freeze(&S.app, true), 1);
	CHECK(e[0].frozen);
	snprintf(e[0].push, sizeof(e[0].push), "org.ex.app0");
	struct pk_wake w = { .app = &S.app, .thaw = wake_thaw, .thaw_data = &S.app };
	int wi;
	CHECK_EQ(pk_wake(&w, "org.ex.app0", false, pk_now_us(), &wi), PK_WAKE_RUNNING);
	CHECK_EQ(wi, 0);
	CHECK(!e[0].frozen);
	CHECK(!strcmp(got(path), "0"));
	e[0].push[0] = 0;
	/* Fryses igen när skärmen släcks nästa gång; app0 stängs: tinas innan close. */
	CHECK_EQ(pk_app_freeze(&S.app, true), 1);
	CHECK(e[0].frozen);
	pid_t child = fork();
	if (child == 0) {
		pause();
		_exit(0);
	}
	e[0].pid = child;
	pk_app_close(&S.app, 0);
	CHECK(!e[0].frozen);
	CHECK(!strcmp(got(path), "0"));
	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	for (int i = 0; i < 3; i++) {
		e[i].pid = 0;
		e[i].in_cg = false;
	}
	S.app.cg = NULL;
	pk_cg_finish(&cg);
	rig_close();
	snprintf(path, sizeof(path), "rm -rf %s", root);
	CHECK_EQ(system(path), 0);
}

/* Falska ops för sömnen: frys, spelar och suspend. */
static struct {
	int freezes, thaws, suspends, suspend_ret;
	bool playing;
	const char *hold;
} Z;

static void z_freeze(void *data, bool frozen)
{
	(void)data;
	if (frozen)
		Z.freezes++;
	else
		Z.thaws++;
}

static bool z_playing(void *data)
{
	(void)data;
	return Z.playing;
}

static int z_suspend(void *data)
{
	(void)data;
	Z.suspends++;
	return Z.suspend_ret;
}

static const char *z_hold(void *data)
{
	(void)data;
	return Z.hold;
}

static const struct pk_sleep_ops z_ops = { z_freeze, z_playing, z_suspend, z_hold };

static void policy(const char *cpufreq, int n, const char *gov, const char *avail)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/policy%d", cpufreq, n);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/policy%d/scaling_governor", cpufreq, n);
	put(path, gov);
	snprintf(path, sizeof(path), "%s/policy%d/scaling_available_governors", cpufreq, n);
	put(path, avail);
}

static const char *gov_of(const char *cpufreq, int n)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/policy%d/scaling_governor", cpufreq, n);
	return got(path);
}

/* Governorn mot en falsk sysfs: powersave med skärmen av, tillbaka när den tänds och vid avslut;
 * de gamla i state, som nästa skal läser om det här dog med skärmen av. Pekskärmens inhibited. */
static void test_sleep_governor(void)
{
	char root[] = "gov_XXXXXX", cpufreq[64], state[64], inh[64];
	CHECK(mkdtemp(root) != NULL);
	snprintf(cpufreq, sizeof(cpufreq), "%s/cpufreq", root);
	mkdir(cpufreq, 0755);
	const char *all = "conservative ondemand userspace powersave performance schedutil\n";
	policy(cpufreq, 0, "schedutil", all);
	policy(cpufreq, 4, "powersave", all);                    /* redan: rörs inte */
	policy(cpufreq, 2, "ondemand", "ondemand performance\n"); /* har ingen powersave */
	snprintf(state, sizeof(state), "%s/governor", root);
	snprintf(inh, sizeof(inh), "%s/inhibited", root);
	put(inh, "0");

	memset(&Z, 0, sizeof(Z));
	struct pk_sleep sl;
	FILE *log = fopen("/dev/null", "w");
	pk_sleep_init(&sl, &z_ops, NULL, log);
	snprintf(sl.cpufreq, sizeof(sl.cpufreq), "%s", cpufreq);
	snprintf(sl.state, sizeof(sl.state), "%s", state);
	snprintf(sl.inhibit, sizeof(sl.inhibit), "%s", inh);
	CHECK_EQ(pk_sleep_recover(&sl), 0); /* ingen fil */
	uint64_t t = 1000 * MS;
	char buf[256];

	pk_sleep_screen(&sl, false, t);
	CHECK_EQ(Z.freezes, 1);
	CHECK(!strcmp(gov_of(cpufreq, 0), "powersave"));
	CHECK(!strcmp(gov_of(cpufreq, 4), "powersave"));
	CHECK(!strcmp(gov_of(cpufreq, 2), "ondemand"));
	CHECK(!strcmp(got(state), "policy0 schedutil\n"));
	CHECK(!strcmp(got(inh), "1"));
	pk_sleep_describe(&sl, t, buf, sizeof(buf));
	CHECK(!strcmp(buf, "governor=policy0:powersave(var schedutil) suspend=om 120 s suspends=0 pek=avstängd"));
	pk_sleep_screen(&sl, false, t); /* igen: inget */
	CHECK_EQ(Z.freezes, 1);

	pk_sleep_screen(&sl, true, t + 1000 * MS);
	CHECK_EQ(Z.thaws, 1);
	CHECK(!strcmp(gov_of(cpufreq, 0), "schedutil"));
	CHECK(access(state, F_OK) != 0);
	CHECK(!strcmp(got(inh), "0"));
	pk_sleep_describe(&sl, t, buf, sizeof(buf));
	CHECK(!strcmp(buf, "governor=orörd suspend=- suspends=0 pek=på"));

	/* Skalet dör med skärmen av: nästa skal skriver tillbaka ur state. */
	pk_sleep_screen(&sl, false, t + 2000 * MS);
	CHECK(!strcmp(gov_of(cpufreq, 0), "powersave"));
	struct pk_sleep next;
	pk_sleep_init(&next, &z_ops, NULL, log);
	snprintf(next.cpufreq, sizeof(next.cpufreq), "%s", cpufreq);
	snprintf(next.state, sizeof(next.state), "%s", state);
	snprintf(next.inhibit, sizeof(next.inhibit), "%s", inh);
	CHECK(!strcmp(got(inh), "1"));
	CHECK_EQ(pk_sleep_recover(&next), 1);
	CHECK(!strcmp(got(inh), "0")); /* pekskärmen på igen */
	CHECK(!strcmp(gov_of(cpufreq, 0), "schedutil"));
	CHECK(access(state, F_OK) != 0);

	/* Avslut med skärmen av: governorn och pekskärmen tillbaka. */
	policy(cpufreq, 0, "schedutil", all);
	sl.npol = 0;
	sl.off = false;
	pk_sleep_screen(&sl, false, t + 3000 * MS);
	CHECK(!strcmp(gov_of(cpufreq, 0), "powersave"));
	pk_sleep_finish(&sl);
	CHECK(!strcmp(gov_of(cpufreq, 0), "schedutil"));
	CHECK(!strcmp(got(inh), "0"));
	CHECK(access(state, F_OK) != 0);

	/* conservative om ljudet hackar; inget cpufreq: governor rörs inte. */
	pk_sleep_init(&sl, &z_ops, NULL, log);
	snprintf(sl.cpufreq, sizeof(sl.cpufreq), "%s", cpufreq);
	snprintf(sl.gov, sizeof(sl.gov), "conservative");
	pk_sleep_screen(&sl, false, t);
	CHECK(!strcmp(gov_of(cpufreq, 0), "conservative"));
	CHECK(!strcmp(gov_of(cpufreq, 4), "conservative"));
	pk_sleep_screen(&sl, true, t);
	CHECK(!strcmp(gov_of(cpufreq, 4), "powersave"));
	pk_sleep_init(&sl, &z_ops, NULL, log);
	pk_sleep_screen(&sl, false, t);
	CHECK(!strcmp(gov_of(cpufreq, 0), "schedutil"));

	/* Strömknappens wakeup. */
	char wk[64];
	snprintf(wk, sizeof(wk), "%s/wakeup", root);
	put(wk, "disabled\n");
	CHECK_EQ(pk_sleep_wakeup(wk, log), 0);
	CHECK(!strcmp(got(wk), "enabled"));
	CHECK_EQ(pk_sleep_wakeup(wk, log), 0);
	unlink(wk);
	CHECK_EQ(pk_sleep_wakeup(wk, log), -1);
	CHECK_EQ(pk_sleep_suspend_default(wk, log), -1); /* finns inte */
	put(wk, "");
	CHECK_EQ(pk_sleep_suspend_default(wk, log), 0);
	CHECK(!strcmp(got(wk), "freeze"));

	fclose(log);
	snprintf(buf, sizeof(buf), "rm -rf %s", root);
	CHECK_EQ(system(buf), 0);
}

/* Suspend-beslutet med falsk klocka och falskt pcm-läge: 2 min utan att något spelat med skärmen
 * av; spelar något blir det ingen; gick suspend inte räknas tiden om. */
static void test_sleep_suspend(void)
{
	memset(&Z, 0, sizeof(Z));
	struct pk_sleep sl;
	FILE *log = fopen("/dev/null", "w");
	pk_sleep_init(&sl, &z_ops, NULL, log);
	uint64_t t = 1000 * MS, sus = PK_SLEEP_SUSPEND_MS * MS;
	char buf[256];
	CHECK_EQ(pk_sleep_deadline(&sl), 0);
	pk_sleep_audio(&sl, false, t); /* skärmen på: räknas inte */
	CHECK_EQ(pk_sleep_deadline(&sl), 0);

	pk_sleep_screen(&sl, false, t);
	CHECK_EQ(pk_sleep_deadline(&sl), t + sus);
	CHECK(!pk_sleep_tick(&sl, t + sus - 1));
	CHECK_EQ(Z.suspends, 0);

	/* Musik på efter en minut: ingen nedräkning. Slutar efter 90 s: 2 min därifrån. */
	pk_sleep_audio(&sl, true, t + 60000 * MS);
	CHECK_EQ(pk_sleep_deadline(&sl), 0);
	pk_sleep_describe(&sl, t + 60000 * MS, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=spelar") != NULL);
	pk_sleep_audio(&sl, false, t + 90000 * MS);
	pk_sleep_audio(&sl, false, t + 95000 * MS); /* fortfarande tyst: räknas från första */
	CHECK_EQ(pk_sleep_deadline(&sl), t + 90000 * MS + sus);
	pk_sleep_describe(&sl, t + 100000 * MS, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=om 110 s") != NULL);

	/* Vid tiden spelar det ändå (läsningen är färskare än pk_sleep_audio): ingen suspend. */
	t += 90000 * MS + sus;
	Z.playing = true;
	CHECK(!pk_sleep_tick(&sl, t));
	CHECK_EQ(Z.suspends, 0);
	CHECK_EQ(pk_sleep_deadline(&sl), 0);
	Z.playing = false;
	pk_sleep_audio(&sl, false, t + 1000 * MS);
	t += 1000 * MS;

	/* Suspend går inte: nytt försök om 2 min. */
	Z.suspend_ret = -1;
	CHECK(!pk_sleep_tick(&sl, t + sus));
	CHECK_EQ(Z.suspends, 1);
	CHECK_EQ(pk_sleep_deadline(&sl), t + 2 * sus);
	Z.suspend_ret = 0;
	CHECK(pk_sleep_tick(&sl, t + 2 * sus));
	CHECK_EQ(Z.suspends, 2);
	CHECK_EQ(sl.suspends, 1);
	CHECK_EQ(pk_sleep_deadline(&sl), 0); /* skärmen tänds av power */

	/* En SSH-session håller plattan vaken: ingen suspend, tiden räknas om, och sleep-state säger
	 * varför. När den gått: suspend vid nästa tid. */
	pk_sleep_screen(&sl, true, t);
	pk_sleep_screen(&sl, false, t);
	Z.hold = "ssh";
	pk_sleep_describe(&sl, t, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=hålls (ssh)") != NULL);
	CHECK(!pk_sleep_tick(&sl, t + sus));
	CHECK_EQ(Z.suspends, 2);
	CHECK_EQ(pk_sleep_deadline(&sl), t + 2 * sus);
	CHECK(!pk_sleep_tick(&sl, t + 2 * sus));
	CHECK_EQ(Z.suspends, 2);
	Z.hold = NULL;
	pk_sleep_describe(&sl, t + 2 * sus, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=om 120 s") != NULL);
	CHECK(pk_sleep_tick(&sl, t + 3 * sus));
	CHECK_EQ(Z.suspends, 3);

	/* Spelar när skärmen släcks: ingen nedräkning förrän det slutar. Aldrig: suspend_ms 0. */
	pk_sleep_screen(&sl, true, t);
	Z.playing = true;
	pk_sleep_screen(&sl, false, t);
	CHECK_EQ(pk_sleep_deadline(&sl), 0);
	pk_sleep_screen(&sl, true, t);
	Z.playing = false;
	sl.suspend_ms = 0;
	pk_sleep_screen(&sl, false, t);
	CHECK_EQ(pk_sleep_deadline(&sl), 0);
	pk_sleep_describe(&sl, t, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=aldrig") != NULL);
	fclose(log);
}

/* '|vaken': en app som kör (process eller klient) håller plattan vaken, en som inte kör gör det inte;
 * '|bakgrund' och '|vaken' är var för sig. */
static void test_app_awake(void)
{
	static struct pk_app a;
	memset(&a, 0, sizeof(a));
	struct pk_app_entry *e = a.e;
	CHECK(pk_app_awake(&a) == NULL);
	for (int i = 0; i < 3; i++) {
		e[i].used = true;
		snprintf(e[i].name, sizeof(e[i].name), "app%d", i);
	}
	snprintf(e[2].name, sizeof(e[2].name), "Telefon");
	e[0].pid = 100000; /* kör men utan '|vaken' */
	e[1].awake = true; /* '|vaken' men kör inte */
	e[2].awake = e[2].background = true;
	CHECK(pk_app_awake(&a) == NULL);
	e[2].pid = 100002;
	CHECK(pk_app_awake(&a) && !strcmp(pk_app_awake(&a), "Telefon"));
	e[2].pid = 0;
	e[2].client = (struct wl_client *)&a; /* bara icke-NULL */
	CHECK(pk_app_awake(&a) && !strcmp(pk_app_awake(&a), "Telefon"));
	e[2].client = NULL;
	e[1].pid = 100001;
	CHECK(pk_app_awake(&a) && !strcmp(pk_app_awake(&a), "app1"));
	e[1].used = false;
	CHECK(pk_app_awake(&a) == NULL);
}

/* Skälet att hålla plattan vaken loggas när det kommer och när det byts, inte vid varje försök;
 * efter att skärmen varit tänd loggas det igen. */
static void test_sleep_hold(void)
{
	memset(&Z, 0, sizeof(Z));
	struct pk_sleep sl;
	char *text = NULL, buf[256];
	size_t len = 0;
	FILE *log = open_memstream(&text, &len);
	pk_sleep_init(&sl, &z_ops, NULL, log);
	uint64_t t = 1000 * MS, sus = PK_SLEEP_SUSPEND_MS * MS;
	char why[PK_SLEEP_HELD_MAX];
	snprintf(why, sizeof(why), "app Telefon");
	Z.hold = why;
	pk_sleep_screen(&sl, false, t);
	pk_sleep_describe(&sl, t, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=hålls (app Telefon)") != NULL);
	CHECK(!pk_sleep_tick(&sl, t + sus));
	CHECK(!pk_sleep_tick(&sl, t + 2 * sus));
	CHECK_EQ(Z.suspends, 0);
	fflush(log);
	CHECK(strstr(text, "pekskal: ingen suspend: app Telefon; nytt försök om 120 s\n") != NULL);
	CHECK(strstr(strstr(text, "app Telefon") + 1, "app Telefon") == NULL); /* en gång */
	/* Samma buffert, en annan app: loggas. */
	snprintf(why, sizeof(why), "app Radio");
	CHECK(!pk_sleep_tick(&sl, t + 3 * sus));
	fflush(log);
	CHECK(strstr(text, "ingen suspend: app Radio;") != NULL);
	/* Skärmen på och av igen: samma skäl loggas en gång till. */
	size_t before = len;
	pk_sleep_screen(&sl, true, t + 3 * sus);
	pk_sleep_screen(&sl, false, t + 3 * sus);
	CHECK(!pk_sleep_tick(&sl, t + 4 * sus));
	fflush(log);
	CHECK(strstr(text + before, "ingen suspend: app Radio;") != NULL);
	/* Appen har gått: suspend. */
	Z.hold = NULL;
	CHECK(pk_sleep_tick(&sl, t + 5 * sus));
	CHECK_EQ(Z.suspends, 1);
	fclose(log);
	free(text);
}

/* Labbläget: ingen suspend (ingen tid ens), sparas och läses om; en saknad fil är på. Stängs det
 * av med skärmen av räknas tystnaden från då. */
static void test_sleep_lab(void)
{
	char root[] = "lab_XXXXXX", path[64], buf[256];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/var/labblage", root); /* katalogen var finns inte än */
	memset(&Z, 0, sizeof(Z));
	struct pk_sleep sl;
	FILE *log = fopen("/dev/null", "w");
	pk_sleep_init(&sl, &z_ops, NULL, log);
	CHECK(!sl.lab);
	snprintf(sl.lab_path, sizeof(sl.lab_path), "%s", path);
	pk_sleep_lab_load(&sl);
	CHECK(sl.lab); /* ingen fil: på */
	uint64_t t = 1000 * MS, sus = PK_SLEEP_SUSPEND_MS * MS;

	pk_sleep_screen(&sl, false, t);
	CHECK_EQ(Z.freezes, 1); /* allt annat sover som vanligt */
	CHECK_EQ(pk_sleep_deadline(&sl), 0);
	CHECK(!pk_sleep_tick(&sl, t + 10 * sus));
	CHECK_EQ(Z.suspends, 0);
	pk_sleep_describe(&sl, t, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=av (labbläge)") != NULL);

	/* Av med skärmen av: nedräkningen börjar nu, inte när skärmen släcktes. */
	uint64_t now = t + 5 * sus;
	CHECK_EQ(pk_sleep_set_lab(&sl, false, now), 0);
	CHECK(!strcmp(got(path), "av\n"));
	CHECK_EQ(pk_sleep_deadline(&sl), now + sus);
	pk_sleep_describe(&sl, now, buf, sizeof(buf));
	CHECK(strstr(buf, "suspend=om 120 s") != NULL);
	CHECK(pk_sleep_tick(&sl, now + sus));
	CHECK_EQ(Z.suspends, 1);

	/* Återläsning: av står kvar, på likaså. */
	struct pk_sleep sl2;
	pk_sleep_init(&sl2, &z_ops, NULL, log);
	snprintf(sl2.lab_path, sizeof(sl2.lab_path), "%s", path);
	pk_sleep_lab_load(&sl2);
	CHECK(!sl2.lab);
	CHECK_EQ(pk_sleep_set_lab(&sl2, true, t), 0);
	CHECK(!strcmp(got(path), "på\n"));
	sl2.lab = false;
	pk_sleep_lab_load(&sl2);
	CHECK(sl2.lab);

	/* Går inte att spara: läget gäller ändå. */
	snprintf(sl2.lab_path, sizeof(sl2.lab_path), "%s/finns/inte/heller", path);
	CHECK_EQ(pk_sleep_set_lab(&sl2, false, t), -1);
	CHECK(!sl2.lab);
	fclose(log);
	snprintf(buf, sizeof(buf), "rm -rf %s", root);
	CHECK_EQ(system(buf), 0);
}

/* Labbläge i menyn: växlar och sparar, menyn står kvar och knappen ritas om med det nya läget. */
static void test_menu_lab(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y;
	char root[] = "mlab_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	memset(&Z, 0, sizeof(Z));
	struct pk_sleep sl;
	pk_sleep_init(&sl, &z_ops, NULL, logf);
	snprintf(sl.lab_path, sizeof(sl.lab_path), "%s/labblage", root);
	pk_sleep_lab_load(&sl);
	CHECK(sl.lab);

	/* Utan sömn: knappen gör ingenting, menyn står kvar. */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_LAB, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);

	S.power.sleep = &sl;
	pk_power_action(&S.power, PK_POWER_SHORT, t + 200 * MS); /* stänger menyn */
	pk_power_action(&S.power, PK_POWER_LONG, t + 300 * MS);
	frame(t + 310 * MS);
	struct pk_rect b = S.power.btn[PK_POWER_LAB];
	b.x += S.power.rect.x;
	b.y += S.power.rect.y;
	uint32_t sum_on = 0;
	for (int yy = b.y; yy < b.y + b.h; yy++)
		for (int xx = b.x; xx < b.x + b.w; xx++)
			sum_on = sum_on * 31 + screen_px(xx, yy);
	tap(x, y, t + 400 * MS);
	CHECK(!sl.lab);
	CHECK(!strcmp(got(sl.lab_path), "av\n"));
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	frame(t + 410 * MS);
	uint32_t sum_off = 0;
	for (int yy = b.y; yy < b.y + b.h; yy++)
		for (int xx = b.x; xx < b.x + b.w; xx++)
			sum_off = sum_off * 31 + screen_px(xx, yy);
	CHECK(sum_on != sum_off); /* 'Labbläge: på' blev 'Labbläge: av' */
	tap(x, y, t + 500 * MS);
	CHECK(sl.lab);
	CHECK(!strcmp(got(sl.lab_path), "på\n"));
	S.power.sleep = NULL;
	rig_close();
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/*
 * Rotation: auto/låst i menyn: låser i det läge som gäller, sparat, och menyn står kvar med det
 * nya; låst följer skärmen inte sensorn; auto igen och sensorn vrider skärmen (och menyn följer).
 */
static void test_menu_rot(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y;
	char root[] = "mrot_XXXXXX", path[64];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/rotation", root);
	S.app.rot_cb = rotated;

	/* Utan orient: knappen gör ingenting, menyn står kvar. */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_ROT, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);

	struct pk_orient o;
	pk_orient_init(&o, NULL, path, logf);
	S.power.orient = &o;
	CHECK_EQ(pk_power_set_rotation(&S.power, -1, t), 0);
	frame(t + 110 * MS);
	struct pk_rect b = S.power.btn[PK_POWER_ROT];
	b.x += S.power.rect.x;
	b.y += S.power.rect.y;
	uint32_t sum_auto = 0, sum_locked = 0;
	for (int yy = b.y; yy < b.y + b.h; yy++)
		for (int xx = b.x; xx < b.x + b.w; xx++)
			sum_auto = sum_auto * 31 + screen_px(xx, yy);
	/* Låst i nuvarande läget (stående). */
	tap(x, y, t + 200 * MS);
	CHECK_EQ(o.lock, 0);
	CHECK(!strcmp(got(path), "0\n"));
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	frame(t + 210 * MS);
	for (int yy = b.y; yy < b.y + b.h; yy++)
		for (int xx = b.x; xx < b.x + b.w; xx++)
			sum_locked = sum_locked * 31 + screen_px(xx, yy);
	CHECK(sum_auto != sum_locked); /* 'Rotation: auto' blev 'Rotation: låst' */
	/* Plattan vrids medan det är låst: ingenting. */
	CHECK(!pk_orient_decide(&o, 9.8, 0, 0, t));
	CHECK(!pk_orient_decide(&o, 9.8, 0, 0, t + 600 * MS));
	CHECK_EQ(pk_orient_get(&o), 0);
	CHECK_EQ(S.comp.rot, 0);
	/* Auto igen: sensorn börjar i det låsta läget, sedan vrider plattan skärmen och menyn. */
	tap(x, y, t + 300 * MS);
	CHECK_EQ(o.lock, -1);
	CHECK(!strcmp(got(path), "auto\n"));
	CHECK_EQ(S.comp.rot, 0);
	CHECK(!pk_orient_decide(&o, 9.8, 0, 0, t + 400 * MS));
	CHECK(pk_orient_decide(&o, 9.8, 0, 0, t + 900 * MS));
	pk_app_set_device_rot(&S.app, pk_orient_get(&o)); /* som main efter pk_orient_tick */
	CHECK_EQ(S.comp.rot, 1);
	CHECK(S.power.menu && S.power.rect.x + S.power.rect.w <= SCREEN_H);
	/* Låst liggande från menyn (skärmens koordinater), sedan upp och ned via set_rotation. */
	btn_center(PK_POWER_ROT, &x, &y);
	tap(x, y, t + 1000 * MS);
	CHECK_EQ(o.lock, 1);
	CHECK(!strcmp(got(path), "90\n"));
	CHECK_EQ(pk_power_set_rotation(&S.power, 2, t + 1100 * MS), 0);
	CHECK_EQ(S.comp.rot, 2);
	CHECK(!strcmp(got(path), "180\n"));
	/* Med skärmen av läses ingen sensor (och låst inte heller). */
	pk_orient_set_active(&o, false, t);
	CHECK_EQ(pk_orient_deadline(&o), 0);
	S.power.orient = NULL;
	S.app.rot_cb = NULL;
	rig_close();
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Falsk aplay: samplen läses ur fd:n (den ska stå i början), pid:en är påhittad. */
static struct {
	int calls;
	pid_t pid; /* nästa svar, -1 = gick inte */
	size_t bytes;
	int16_t first[PK_CHIME_SAMPLES];
} F;

static pid_t fake_chime_spawn(void *data, int fd)
{
	(void)data;
	F.calls++;
	ssize_t n = read(fd, F.first, sizeof(F.first));
	char more;
	F.bytes = n > 0 ? (size_t)n + (read(fd, &more, 1) > 0) : 0;
	return F.pid;
}

/* Hur många gånger signalen byter tecken i out[a..b). */
static int crossings(const int16_t *out, size_t a, size_t b)
{
	int n = 0, prev = 0;
	for (size_t i = a; i < b; i++) {
		int sgn = out[i] > 0 ? 1 : out[i] < 0 ? -1 : 0;
		if (sgn && prev && sgn != prev)
			n++;
		if (sgn)
			prev = sgn;
	}
	return n;
}

/*
 * Notisljudet: två toner på PK_CHIME_MS i en egen lägre nivå, utan klick i ändarna; memfd:n har
 * samma sampel; inställningen sparas; spärrarna (av, PK_CHIME_GAP_MS, spelar redan, samtal).
 */
static void test_chime(void)
{
	logf = fopen("/dev/null", "w");
	static int16_t out[PK_CHIME_SAMPLES + 100];
	size_t n = pk_chime_gen(out, sizeof(out) / sizeof(out[0]));
	CHECK_EQ(n, PK_CHIME_SAMPLES);
	CHECK_EQ(n, PK_CHIME_RATE * 3 / 10);
	int peak = 0;
	for (size_t i = 0; i < n; i++)
		peak = abs(out[i]) > peak ? abs(out[i]) : peak;
	CHECK(peak <= 32767 * PK_CHIME_LEVEL + 1);
	CHECK(peak > 32767 * PK_CHIME_LEVEL * 0.8);
	CHECK_EQ(out[0], 0);
	CHECK_EQ(out[n - 1], 0);
	/* Första tonen på 120 ms, andra på 180 ms; tystnad i skarven (båda ändarna tonade). */
	size_t n1 = PK_CHIME_RATE * 120 / 1000;
	CHECK_EQ(out[n1 - 1], 0);
	CHECK_EQ(out[n1], 0);
	int c1 = crossings(out, 0, n1), c2 = crossings(out, n1, n);
	CHECK(abs(c1 - (int)(2 * PK_CHIME_HZ1 * 0.120)) <= 4);
	CHECK(abs(c2 - (int)(2 * PK_CHIME_HZ2 * 0.180)) <= 4);
	/* Kortare buffert: bara det som får plats. */
	CHECK_EQ(pk_chime_gen(out, 10), 10);

	int fd = pk_chime_memfd();
	CHECK(fd >= 0);
	if (fd >= 0) {
		static int16_t got_s[PK_CHIME_SAMPLES + 1];
		CHECK_EQ(read(fd, got_s, sizeof(got_s)), PK_CHIME_SAMPLES * 2);
		pk_chime_gen(out, PK_CHIME_SAMPLES);
		CHECK(!memcmp(got_s, out, PK_CHIME_SAMPLES * 2));
		CHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC);
		close(fd);
	}

	/* Inställningen: saknas filen är det på; av och på sparas och läses tillbaka. */
	char root[] = "chime_XXXXXX", path[64], dir[64], st[96];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/notisljud", root);
	struct pk_chime c;
	pk_chime_init(&c, path, logf);
	CHECK(c.on);
	CHECK(c.spawn == pk_chime_spawn_default);
	CHECK_EQ(pk_chime_set(&c, false), 0);
	CHECK(!c.on && !strcmp(got(path), "off\n"));
	pk_chime_init(&c, path, logf);
	CHECK(!c.on);
	CHECK_EQ(pk_chime_set(&c, true), 0);
	CHECK(!strcmp(got(path), "on\n"));
	pk_chime_init(&c, path, logf);
	CHECK(c.on);
	/* Går inte att spara: gäller ändå. */
	struct pk_chime bad;
	pk_chime_init(&bad, "finns-inte/notisljud", logf);
	CHECK(bad.on);
	CHECK_EQ(pk_chime_set(&bad, false), -1);
	CHECK(!bad.on);

	/* Spärrarna, med falsk aplay och ett falskt kort. */
	memset(&F, 0, sizeof(F));
	F.pid = 4242;
	c.spawn = fake_chime_spawn;
	snprintf(dir, sizeof(dir), "%s/card0", root);
	CHECK_EQ(mkdir(dir, 0755), 0);
	snprintf(st, sizeof(st), "%s/pcm0p", dir);
	CHECK_EQ(mkdir(st, 0755), 0);
	snprintf(st, sizeof(st), "%s/pcm0p/sub0", dir);
	CHECK_EQ(mkdir(st, 0755), 0);
	snprintf(st, sizeof(st), "%s/pcm0p/sub0/status", dir);
	put(st, "state: RUNNING\nhw_ptr      : 100\n"); /* uppspelning är inget samtal */
	snprintf(st, sizeof(st), "%s/pcm0c", dir);
	CHECK_EQ(mkdir(st, 0755), 0);
	snprintf(st, sizeof(st), "%s/pcm0c/sub0", dir);
	CHECK_EQ(mkdir(st, 0755), 0);
	snprintf(st, sizeof(st), "%s/pcm0c/sub0/status", dir);
	put(st, "closed\n");
	pk_chime_set_card(&c, dir);
	CHECK(!pk_chime_in_call(c.capture));

	uint64_t t = 10000 * MS;
	CHECK_EQ(pk_chime_play(&c, t), PK_CHIME_PLAYED);
	CHECK_EQ(F.calls, 1);
	CHECK_EQ(F.bytes, PK_CHIME_SAMPLES * 2);
	CHECK(!memcmp(F.first, out, PK_CHIME_SAMPLES * 2));
	CHECK_EQ(c.child, 4242);
	/* Inom 2 s: inte igen, och räknas inte som spelad. */
	CHECK_EQ(pk_chime_play(&c, t + 1999 * MS), PK_CHIME_SOON);
	CHECK_EQ(c.last, t);
	/* Förra spelar fortfarande. */
	CHECK_EQ(pk_chime_play(&c, t + 2000 * MS), PK_CHIME_PLAYING);
	CHECK(!pk_chime_child(&c, 99, 0));
	CHECK(pk_chime_child(&c, 4242, 0));
	CHECK_EQ(c.child, 0);
	CHECK(!pk_chime_child(&c, 4242, 0));
	CHECK_EQ(pk_chime_play(&c, t + 2100 * MS), PK_CHIME_PLAYED);
	CHECK_EQ(F.calls, 2);
	pk_chime_child(&c, 4242, 1 << 8);
	/* Samtal: kortets inspelning är öppen (baresip), RUNNING eller bara öppen. */
	put(st, "state: RUNNING\nhw_ptr      : 4800\n");
	CHECK_EQ(pk_chime_play(&c, t + 5000 * MS), PK_CHIME_CALL);
	put(st, "state: PREPARED\n");
	CHECK_EQ(pk_chime_play(&c, t + 5100 * MS), PK_CHIME_CALL);
	CHECK_EQ(F.calls, 2);
	/* Inget kort: ingen koll. */
	pk_chime_set_card(&c, NULL);
	CHECK_EQ(pk_chime_play(&c, t + 5200 * MS), PK_CHIME_PLAYED);
	pk_chime_child(&c, 4242, 0);
	pk_chime_set_card(&c, dir);
	put(st, "closed");
	/* Av i menyn. */
	pk_chime_set(&c, false);
	CHECK_EQ(pk_chime_play(&c, t + 9000 * MS), PK_CHIME_OFF);
	CHECK_EQ(F.calls, 3);
	pk_chime_set(&c, true);
	/* aplay gick inte att starta: inget barn att vänta på, men tiden räknas (ingen loggstorm). */
	F.pid = -1;
	CHECK_EQ(pk_chime_play(&c, t + 9000 * MS), PK_CHIME_FAILED);
	CHECK_EQ(c.child, 0);
	CHECK_EQ(pk_chime_play(&c, t + 9500 * MS), PK_CHIME_SOON);

	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
	fclose(logf); /* ingen rigg här: en egen logg, inte den rig_close redan stängt */
	logf = NULL;
}

/* Notisljud i menyn: växlar och sparar, menyn står kvar och knappen ritas om. */
static void test_menu_chime(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y;
	char root[] = "mchime_XXXXXX", path[64];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/notisljud", root);

	/* Utan notisljud: knappen gör ingenting, menyn står kvar. */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_CHIME, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	CHECK_EQ(pk_power_set_chime(&S.power, false), -1);

	struct pk_chime c;
	pk_chime_init(&c, path, logf);
	S.power.chime = &c;
	frame(t + 110 * MS);
	struct pk_rect b = S.power.btn[PK_POWER_CHIME];
	b.x += S.power.rect.x;
	b.y += S.power.rect.y;
	uint32_t sum_on = 0, sum_off = 0;
	for (int yy = b.y; yy < b.y + b.h; yy++)
		for (int xx = b.x; xx < b.x + b.w; xx++)
			sum_on = sum_on * 31 + screen_px(xx, yy);
	tap(x, y, t + 200 * MS);
	CHECK(!c.on);
	CHECK(!strcmp(got(path), "off\n"));
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	frame(t + 210 * MS);
	for (int yy = b.y; yy < b.y + b.h; yy++)
		for (int xx = b.x; xx < b.x + b.w; xx++)
			sum_off = sum_off * 31 + screen_px(xx, yy);
	CHECK(sum_on != sum_off); /* 'Notisljud: på' blev 'Notisljud: av' */
	tap(x, y, t + 300 * MS);
	CHECK(c.on);
	CHECK(!strcmp(got(path), "on\n"));
	S.power.chime = NULL;
	rig_close();
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Batteriskydd i menyn: av → 80 % → 90 % → av, sparat, laddarens tak sätts; menyn står kvar. */
static void test_menu_guard(void)
{
	if (rig_open())
		return;
	uint64_t t = 1000 * MS;
	int x, y;
	char root[] = "mguard_XXXXXX", path[64], cv[64];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/batteriskydd", root);
	snprintf(cv, sizeof(cv), "%s/constant_charge_voltage", root);
	FILE *f = fopen(cv, "w");
	if (f) {
		fputs("4350000\n", f);
		fclose(f);
	}

	/* Utan batteri: knappen gör ingenting, menyn står kvar. */
	pk_power_action(&S.power, PK_POWER_LONG, t);
	btn_center(PK_POWER_GUARD, &x, &y);
	tap(x, y, t + 100 * MS);
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	CHECK_EQ(pk_power_set_guard(&S.power, 80, t), -1);

	/* En laddare utan batteriets läsningar (gest -1): bara taket. */
	struct pk_battery b;
	memset(&b, 0, sizeof(b));
	b.home = &S.ui.home;
	b.log = logf;
	b.gest = b.online = -1;
	snprintf(b.ctl, sizeof(b.ctl), "%s", root);
	snprintf(b.guard_path, sizeof(b.guard_path), "%s", path);
	S.power.bat = &b;
	tap(x, y, t + 200 * MS);
	CHECK_EQ(b.guard, 80);
	CHECK(!strcmp(got(path), "80\n"));
	CHECK(!strcmp(got(cv), "4100000\n"));
	CHECK(S.power.menu);
	CHECK_EQ(S.power.chosen, -1);
	tap(x, y, t + 300 * MS);
	CHECK_EQ(b.guard, 90);
	CHECK(!strcmp(got(path), "90\n"));
	tap(x, y, t + 400 * MS);
	CHECK_EQ(b.guard, 0);
	CHECK(!strcmp(got(path), "av\n"));
	CHECK(!strcmp(got(cv), "4350000\n"));
	S.power.bat = NULL;
	rig_close();
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	CHECK_EQ(system(cmd), 0);
}

/* Strömknappen med sömnen: kort tryck fryser, suspend via pk_power_tick tänder skärmen, och
 * trycket som väckte plattan släcker den inte igen. */
static void test_power_sleep(void)
{
	if (rig_open())
		return;
	memset(&Z, 0, sizeof(Z));
	struct pk_sleep sl;
	pk_sleep_init(&sl, &z_ops, NULL, logf);
	S.power.sleep = &sl;
	uint64_t t = 1000 * MS, sus = PK_SLEEP_SUSPEND_MS * MS;
	frame(t);
	pk_power_action(&S.power, PK_POWER_SHORT, t);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK_EQ(Z.freezes, 1);
	CHECK_EQ(pk_power_deadline(&S.power), t + sus);
	frame(t + 10 * MS);
	CHECK(!pk_display_on(S.disp));

	pk_power_tick(&S.power, t + sus);
	CHECK_EQ(Z.suspends, 1);
	CHECK(pk_power_screen_on(&S.power));
	CHECK_EQ(Z.thaws, 1);
	CHECK(pk_display_on(S.disp));
	/* Väckningens tryck läses efter väckningen: skärmen står kvar på. */
	key(1, t + sus + 100 * MS);
	key(0, t + sus + 200 * MS);
	CHECK(pk_power_screen_on(&S.power));
	/* Nästa tryck släcker. */
	key(1, t + sus + 900 * MS);
	key(0, t + sus + 1000 * MS);
	CHECK(!pk_power_screen_on(&S.power));
	CHECK_EQ(Z.freezes, 2);

	/* Vaknat men inget tryck kommer: ett tryck långt senare släcker som vanligt. */
	pk_power_tick(&S.power, t + 3 * sus);
	CHECK(pk_power_screen_on(&S.power));
	pk_power_action(&S.power, PK_POWER_SHORT, t + 3 * sus + PK_SLEEP_WAKE_IGNORE_MS * MS);
	CHECK(!pk_power_screen_on(&S.power));
	S.power.sleep = NULL;
	rig_close();
}

/* SSH-sessioner mot en falsk /proc: sshd-session (OpenSSH 9.8+) och 'sshd: user@…' räknas; lyssnaren,
 * '[priv]' och andra processer inte. */
static void test_ssh_sessions(void)
{
	char root[] = "proc_XXXXXX", path[256];
	CHECK(mkdtemp(root) != NULL);
	static const struct {
		const char *pid, *comm, *cmdline;
	} p[] = {
		{ "1", "systemd", "/sbin/init" },
		{ "10", "sshd", "sshd: /usr/sbin/sshd -D [listener] 0 of 10-100 startups" },
		{ "40", "sshd", "sshd: phablet [priv]" },
		{ "50", "bash", "-bash" },
	};
	for (size_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", root, p[i].pid);
		mkdir(path, 0755);
		snprintf(path, sizeof(path), "%s/%s/comm", root, p[i].pid);
		put(path, p[i].comm);
		snprintf(path, sizeof(path), "%s/%s/cmdline", root, p[i].pid);
		put(path, p[i].cmdline);
	}
	snprintf(path, sizeof(path), "%s/self", root);
	mkdir(path, 0755);
	CHECK_EQ(pk_sleep_ssh_sessions(root), 0);
	CHECK_EQ(pk_sleep_ssh_sessions("finns-inte"), 0);

	/* Ny: sshd-session. Äldre: 'sshd: phablet@pts/0' (argumenten med NUL emellan). */
	snprintf(path, sizeof(path), "%s/20", root);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/20/comm", root);
	put(path, "sshd-session\n");
	CHECK_EQ(pk_sleep_ssh_sessions(root), 1);
	snprintf(path, sizeof(path), "%s/30", root);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/30/comm", root);
	put(path, "sshd\n");
	snprintf(path, sizeof(path), "%s/30/cmdline", root);
	FILE *f = fopen(path, "w");
	if (f) {
		fwrite("sshd: phablet@pts/0\0\0", 1, 21, f);
		fclose(f);
	}
	CHECK_EQ(pk_sleep_ssh_sessions(root), 2);
	snprintf(path, sizeof(path), "rm -rf %s", root);
	CHECK_EQ(system(path), 0);
}

/* ---- Wifi-vakten: falska eko och steg ---- */

static struct {
	int probes, probe_ret, runs;
	pid_t pid;
	char cmd[8][PK_WIFI_CMD_MAX];
} W;

static int w_probe(void *data)
{
	(void)data;
	W.probes++;
	return W.probe_ret;
}

static pid_t w_run(void *data, const char *cmd)
{
	(void)data;
	snprintf(W.cmd[W.runs % 8], sizeof(W.cmd[0]), "%s", cmd);
	W.runs++;
	return W.pid;
}

static const struct pk_wifi_ops w_ops = { w_probe, w_run };

static bool starts(const char *s, const char *prefix)
{
	return !strncmp(s, prefix, strlen(prefix));
}

/* Kör pk_wifi_tick vid varje deadline till och med end; tiden för sista. */
static uint64_t w_run_until(struct pk_wifi *w, uint64_t end)
{
	uint64_t t = 0;
	for (int i = 0; i < 10000 && pk_wifi_deadline(w) <= end; i++) {
		t = pk_wifi_deadline(w);
		pk_wifi_tick(w, t);
	}
	return t;
}

static void test_wifi(void)
{
	char *text = NULL;
	size_t len = 0;
	FILE *log = open_memstream(&text, &len);
	struct pk_wifi w;
	uint64_t t = 1000000 * MS, s = 1000 * MS;
	memset(&W, 0, sizeof(W));
	W.pid = 4242;
	pk_wifi_init(&w, &w_ops, NULL, log, "wlan9", t);
	CHECK_EQ(pk_wifi_deadline(&w), t); /* första ekot direkt */

	/* Start utan svar: inget steg förrän PK_WIFI_START_MS. */
	w_run_until(&w, t + PK_WIFI_START_MS * MS - 1);
	CHECK_EQ(W.runs, 0);
	CHECK(W.probes > 1);
	pk_wifi_tick(&w, t + PK_WIFI_START_MS * MS);
	CHECK_EQ(W.runs, 1);
	CHECK(!strcmp(W.cmd[0], PK_WIFI_CONNECT "wlan9")); /* först bara anslutningen igen */
	CHECK_EQ(w.losses, 1);
	pk_wifi_answer(&w, t + 130 * s);
	CHECK_EQ(w.step, PK_WIFI_OK);
	CHECK(pk_wifi_child(&w, 4242, 0, t));
	CHECK(!pk_wifi_child(&w, 4242, 0, t)); /* bara en gång */
	CHECK(!pk_wifi_child(&w, 1, 0, t));

	/* Allt svarar: ett eko var 30:e s, inga steg. */
	t += 130 * s;
	CHECK_EQ(pk_wifi_deadline(&w), t + PK_WIFI_POLL_MS * MS);
	for (int i = 0; i < 10; i++) {
		t = pk_wifi_deadline(&w);
		int p = W.probes;
		pk_wifi_tick(&w, t);
		CHECK_EQ(W.probes, p + 1);
		pk_wifi_answer(&w, t + 20 * MS);
	}
	CHECK_EQ(W.runs, 1);
	char buf[256];
	pk_wifi_describe(&w, t + 5 * s, buf, sizeof(buf));
	CHECK(starts(buf, "svar=för 4 s sedan steg=- tapp=1 steg=1 läge=nere adress=ingen signal=- fel=för "));

	/* Tapp: 60 s efter sista svaret steg 1 (två obesvarade eko), sedan eko var 2:a s och steg 2, 3. */
	uint64_t ok = t + 20 * MS;
	t = pk_wifi_deadline(&w);
	pk_wifi_tick(&w, t); /* obesvarat */
	CHECK_EQ(pk_wifi_deadline(&w), t + PK_WIFI_POLL_MS * MS);
	w.off = true;
	w_run_until(&w, ok + PK_WIFI_DEAD_MS * MS - 1);
	CHECK_EQ(W.runs, 1);
	t = w_run_until(&w, ok + PK_WIFI_DEAD_MS * MS);
	CHECK_EQ(t, ok + PK_WIFI_DEAD_MS * MS);
	CHECK_EQ(W.runs, 2);
	CHECK_EQ(w.step, PK_WIFI_STEP_CONNECT);
	CHECK(!strcmp(W.cmd[1], PK_WIFI_CONNECT "wlan9"));
	CHECK_EQ(w.losses, 2);
	CHECK_EQ(pk_wifi_deadline(&w), t + PK_WIFI_FAST_MS * MS);
	/* Medan barnet kör tas inget nytt steg, ekona fortsätter. */
	w_run_until(&w, t + PK_WIFI_STEP_MS * MS + 10 * s);
	CHECK_EQ(W.runs, 2);
	CHECK(pk_wifi_child(&w, 4242, 10 << 8, t)); /* nmcli: anslutningen gick inte */
	t = w_run_until(&w, pk_wifi_deadline(&w)); /* steget var försenat: direkt */
	CHECK_EQ(W.runs, 3);
	CHECK_EQ(w.step, PK_WIFI_STEP_RADIO);
	CHECK(!strcmp(W.cmd[2], PK_WIFI_RADIO PK_WIFI_CONNECT "wlan9")); /* radion, sedan anslut */
	CHECK(pk_wifi_child(&w, 4242, 1 << 8, t));
	t = w_run_until(&w, t + PK_WIFI_STEP_MS * MS);
	CHECK_EQ(W.runs, 4);
	CHECK_EQ(w.step, PK_WIFI_STEP_MODULE);
	CHECK(!strcmp(W.cmd[3], PK_WIFI_MODULE PK_WIFI_CONNECT "wlan9")); /* modulen, sedan anslut */
	CHECK(pk_wifi_child(&w, 4242, 0, t));
	/* Modulen hjälpte inte: vila, ekon var 30:e s, sedan steg 1 igen. */
	w_run_until(&w, t + PK_WIFI_STEP_MS * MS);
	CHECK_EQ(w.step, PK_WIFI_REST);
	CHECK_EQ(W.runs, 4);
	t += PK_WIFI_STEP_MS * MS;
	int p = W.probes;
	w_run_until(&w, t + PK_WIFI_RETRY_MS * MS - 1);
	CHECK(W.probes - p <= (int)(PK_WIFI_RETRY_MS / PK_WIFI_POLL_MS) + 1);
	CHECK_EQ(W.runs, 4);
	w_run_until(&w, t + PK_WIFI_RETRY_MS * MS);
	CHECK_EQ(W.runs, 5);
	CHECK_EQ(w.step, PK_WIFI_STEP_CONNECT);
	CHECK(!strcmp(W.cmd[4], PK_WIFI_CONNECT "wlan9"));
	CHECK_EQ(w.losses, 2);
	pk_wifi_child(&w, 4242, 0, t);
	t += PK_WIFI_RETRY_MS * MS + 5 * s;
	pk_wifi_answer(&w, t);
	CHECK_EQ(w.step, PK_WIFI_OK);

	/* Väckt ur suspend: svar inom 10 s, ekon var 2:a s; annars steg 1 vid 10 s. */
	t += 100 * s;
	pk_wifi_resumed(&w, t);
	CHECK_EQ(pk_wifi_deadline(&w), t);
	pk_wifi_tick(&w, t);
	CHECK_EQ(pk_wifi_deadline(&w), t + PK_WIFI_FAST_MS * MS);
	pk_wifi_answer(&w, t + 3 * s);
	w_run_until(&w, t + 50 * s); /* inget steg vid 10 s */
	CHECK_EQ(W.runs, 5);
	t += 300 * s;
	pk_wifi_answer(&w, t);
	pk_wifi_resumed(&w, t);
	w_run_until(&w, t + PK_WIFI_RESUME_MS * MS - 1);
	CHECK_EQ(W.runs, 5);
	w_run_until(&w, t + PK_WIFI_RESUME_MS * MS);
	CHECK_EQ(W.runs, 6);
	CHECK_EQ(w.losses, 3);

	/* Inget barn (run gick inte), ingen rutt: loggas och vakten går vidare. */
	W.pid = -1;
	W.probe_ret = -1;
	pk_wifi_child(&w, 4242, 0, t);
	pk_wifi_answer(&w, t);
	w_run_until(&w, t + 200 * s);
	CHECK_EQ(w.child, 0);
	CHECK(W.runs > 6);

	fclose(log);
	CHECK(strstr(text, "skärmen av): steg 1: " PK_WIFI_CONNECT "wlan9\n") != NULL);
	CHECK(strstr(text, "steg 2: " PK_WIFI_RADIO PK_WIFI_CONNECT "wlan9\n") != NULL);
	CHECK(strstr(text, "steg 3: " PK_WIFI_MODULE PK_WIFI_CONNECT "wlan9\n") != NULL);
	CHECK(strstr(text, "steg anslut klart (status 10)") != NULL);
	CHECK(strstr(text, "steg radio klart (status 1)") != NULL);
	CHECK(strstr(text, "nytt försök om 600 s") != NULL);
	CHECK(strstr(text, "svarar igen efter") != NULL);
	CHECK(strstr(text, "vaknade, gatewayen ska svara inom 10 s") != NULL);
	CHECK(strstr(text, "steg 1 gick inte att starta") != NULL);
	CHECK(strstr(text, "ingen rutt?") != NULL);
	free(text);
}

/* Symbolens läge, senaste felet, stegen för hand och menyns text. */
static void test_wifi_look(void)
{
	char *text = NULL;
	size_t len = 0;
	FILE *log = open_memstream(&text, &len);
	struct pk_wifi w;
	uint64_t t = 1000000 * MS, s = 1000 * MS;
	char buf[PK_WIFI_TEXT_MAX];
	memset(&W, 0, sizeof(W));
	W.pid = 4242;
	pk_wifi_init(&w, &w_ops, NULL, log, "wlan9", t);
	w.poll_ms = 10000; /* andra obesvarade ekot före steget */
	CHECK(!strcmp(w.iface, "wlan9"));
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_DOWN); /* inte läst: inget gränssnitt */
	pk_wifi_menu_text(&w, t, buf, sizeof(buf));
	CHECK(!strcmp(buf, "Inget wlan9\nAdress: ingen adress\nInga fel"));

	/* Uppe utan vakt: ok; nere (radion av): överstruken. */
	w.present = w.up = true;
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_OK);
	pk_wifi_menu_text(&w, t, buf, sizeof(buf));
	CHECK(starts(buf, "Uppe (ingen vakt)\n"));
	w.up = false;
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_DOWN);
	pk_wifi_menu_text(&w, t, buf, sizeof(buf));
	CHECK(starts(buf, "wlan9 är avstängt\n"));
	w.up = true;

	/* Med vakten: svar = ok; två obesvarade eko = varning, och felet sparas med tiden. */
	w.watching = true;
	pk_wifi_tick(&w, t);
	pk_wifi_answer(&w, t + 10 * MS);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_OK);
	pk_wifi_menu_text(&w, t, buf, sizeof(buf));
	CHECK(starts(buf, "Ansluten, gatewayen svarar\n"));
	t = pk_wifi_deadline(&w);
	pk_wifi_tick(&w, t);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_OK); /* ett obesvarat eko är inget tapp än */
	t = pk_wifi_deadline(&w);
	pk_wifi_tick(&w, t);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_WARN);
	CHECK(!strcmp(w.err, "gatewayen svarade inte"));
	CHECK_EQ(w.err_at, t);
	w.signal = -54;
	pk_wifi_menu_text(&w, t + 125 * s, buf, sizeof(buf));
	CHECK(!strcmp(buf, "Inget eko från gatewayen\nAdress: ingen adress\nSignal: -54 dBm\n"
			   "Senaste fel: gatewayen svarade inte\nför 2 min sedan"));
	pk_wifi_describe(&w, t + 3 * s, buf, sizeof(buf));
	CHECK(strstr(buf, " läge=varning adress=ingen signal=-54 dBm fel=för 3 s sedan: gatewayen svarade inte") != NULL);

	/* Vaktens steg: återansluter, med steget; barnets status blir felet. */
	t = w_run_until(&w, t + PK_WIFI_DEAD_MS * MS);
	CHECK_EQ(w.step, PK_WIFI_STEP_CONNECT);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_FIXING);
	pk_wifi_menu_text(&w, t, buf, sizeof(buf));
	CHECK(starts(buf, "Återansluter: anslut\n"));
	CHECK_EQ(pk_wifi_manual(&w, PK_WIFI_STEP_RADIO, t), -1); /* ett steg kör redan */
	CHECK(pk_wifi_child(&w, 4242, 10 << 8, t + s));
	CHECK(!strcmp(w.err, "steg anslut: status 10"));
	CHECK_EQ(w.err_at, t + s);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_FIXING); /* väntar på svar efter steget */
	pk_wifi_answer(&w, t + 2 * s);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_OK);
	CHECK(!strcmp(w.err, "steg anslut: status 10")); /* felet står kvar */

	/* För hand: samma kommandon, ett i taget; svaret nollställer steget men barnet syns tills det dött. */
	t += 10 * s;
	int runs = W.runs, fixes = w.fixes;
	CHECK_EQ(pk_wifi_manual(&w, PK_WIFI_OK, t), -1);
	CHECK_EQ(pk_wifi_manual(&w, PK_WIFI_REST, t), -1);
	CHECK_EQ(pk_wifi_manual(&w, PK_WIFI_STEP_MODULE, t), 0);
	CHECK_EQ(W.runs, runs + 1);
	CHECK(!strcmp(W.cmd[runs % 8], PK_WIFI_MODULE PK_WIFI_CONNECT "wlan9"));
	CHECK_EQ(w.fixes, fixes + 1);
	CHECK_EQ(w.losses, 1);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_FIXING);
	pk_wifi_answer(&w, t + s);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_FIXING);
	CHECK(pk_wifi_child(&w, 4242, 0, t + 20 * s));
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_OK);
	CHECK_EQ(pk_wifi_manual(&w, PK_WIFI_STEP_CONNECT, t + 30 * s), 0);
	CHECK(!strcmp(W.cmd[(runs + 1) % 8], PK_WIFI_CONNECT "wlan9"));
	pk_wifi_child(&w, 4242, 9, t + 31 * s); /* signal 9 */
	CHECK(!strcmp(w.err, "steg anslut dog"));
	/* Barnet gick inte att starta. */
	W.pid = -1;
	CHECK_EQ(pk_wifi_manual(&w, PK_WIFI_STEP_RADIO, t + 40 * s), -1);
	CHECK(!strcmp(w.err, "steg radio gick inte att starta"));
	CHECK_EQ(w.child, 0);

	fclose(log);
	CHECK(strstr(text, "för hand: steg 3: " PK_WIFI_MODULE PK_WIFI_CONNECT "wlan9\n") != NULL);
	CHECK(strstr(text, "för hand: steg 1: " PK_WIFI_CONNECT "wlan9\n") != NULL);
	free(text);
}

/* Länken ur en falsk /sys/class/net och /proc/net/wireless, och loopbackens adress. */
static void test_wifi_link(void)
{
	char dir[] = "wifi_XXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof(path), "%s/wlan0", dir);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/wlan0/flags", dir);
	FILE *f = fopen(path, "w");
	fputs("0x1003\n", f);
	fclose(f);
	bool up = false;
	CHECK_EQ(pk_wifi_link(dir, "wlan0", &up), 0);
	CHECK(up);
	f = fopen(path, "w");
	fputs("0x1002\n", f);
	fclose(f);
	CHECK_EQ(pk_wifi_link(dir, "wlan0", &up), 0);
	CHECK(!up);
	CHECK_EQ(pk_wifi_link(dir, "wlan1", &up), -1);
	CHECK_EQ(pk_wifi_link(dir, "", &up), -1);

	char wl[160];
	snprintf(wl, sizeof(wl), "%s/wireless", dir);
	f = fopen(wl, "w");
	fputs("Inter-| sta-|   Quality        |   Discarded packets               | Missed | WE\n"
	      " face | tus | link level noise |  nwid  crypt   frag  retry   misc | beacon | 22\n"
	      "  eth9: 0000   10.  -80.  -256        0      0      0      0      0        0\n"
	      " wlan0: 0000   56.  -54.  -256        0      0      0      0      0        0\n", f);
	fclose(f);
	CHECK_EQ(pk_wifi_signal(wl, "wlan0"), -54);
	CHECK_EQ(pk_wifi_signal(wl, "eth9"), -80);
	CHECK_EQ(pk_wifi_signal(wl, "wlan1"), 0);
	CHECK_EQ(pk_wifi_signal("finns-inte", "wlan0"), 0);

	struct pk_wifi w;
	pk_wifi_init(&w, NULL, NULL, NULL, "wlan0", 0);
	w.sysnet = dir;
	w.wireless = wl;
	pk_wifi_refresh(&w);
	CHECK(w.present && !w.up);
	CHECK_EQ(w.signal, -54);
	CHECK_EQ(pk_wifi_look(&w), PK_WIFI_LOOK_DOWN);
	unlink(path);
	snprintf(path, sizeof(path), "%s/wlan0", dir);
	rmdir(path);
	pk_wifi_refresh(&w);
	CHECK(!w.present);
	CHECK_EQ(w.signal, 0);
	unlink(wl);
	rmdir(dir);

	char addr[INET_ADDRSTRLEN];
	CHECK_EQ(pk_wifi_addr("finns-inte0", addr, sizeof(addr)), -1);
	CHECK_EQ(pk_wifi_addr("ett-alldeles-för-långt-namn", addr, sizeof(addr)), -1);
	if (!pk_wifi_addr("lo", addr, sizeof(addr)))
		CHECK(!strcmp(addr, "127.0.0.1"));
}

/* Gatewayen ur en falsk /proc/net/route, och ett riktigt eko till 127.0.0.1 om det går. */
static void test_wifi_ping(void)
{
	char root[] = "route_XXXXXX", path[256];
	CHECK(mkdtemp(root) != NULL);
	snprintf(path, sizeof(path), "%s/route", root);
	put(path, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
		  "eth0\t00000000\t016433C6\t0003\t0\t0\t100\t00000000\t0\t0\t0\n"
		  "wlan0\t000200C0\t00000000\t0001\t0\t0\t600\t00FFFFFF\t0\t0\t0\n"
		  "wlan0\t00000000\t010200C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n");
	struct in_addr gw;
	CHECK_EQ(pk_wifi_gateway(path, "wlan0", &gw), 0);
	CHECK(!strcmp(inet_ntoa(gw), "192.0.2.1"));
	CHECK_EQ(pk_wifi_gateway(path, "eth0", &gw), 0);
	CHECK(!strcmp(inet_ntoa(gw), "198.51.100.1"));
	CHECK_EQ(pk_wifi_gateway(path, "usb0", &gw), -1);
	CHECK_EQ(pk_wifi_gateway("finns-inte", "wlan0", &gw), -1);
	snprintf(path, sizeof(path), "rm -rf %s", root);
	CHECK_EQ(system(path), 0);

	int fd = pk_wifi_ping_open(NULL);
	if (fd < 0) {
		printf("(ingen ICMP-socket på värden: %s; ekot mot 127.0.0.1 testas inte)\n", strerror(errno));
		return;
	}
	gw.s_addr = htonl(INADDR_LOOPBACK);
	CHECK_EQ(pk_wifi_ping_read(fd), 0);
	CHECK_EQ(pk_wifi_ping_send(fd, gw, 1), 0);
	int n = 0;
	for (int i = 0; i < 20 && !n; i++) {
		struct pollfd p = { fd, POLLIN, 0 };
		poll(&p, 1, 50);
		n = pk_wifi_ping_read(fd);
	}
	CHECK_EQ(n, 1);
	close(fd);
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	test_powerkey();
	test_screen();
	test_menu_layout();
	test_menu_choice();
	test_close_apps();
	test_restart_shell();
	test_restart_audio();
	test_exec_grab();
	test_cgroup();
	test_app_freeze();
	test_sleep_governor();
	test_sleep_suspend();
	test_sleep_hold();
	test_app_awake();
	test_sleep_lab();
	test_menu_lab();
	test_menu_rot();
	test_chime();
	test_menu_chime();
	test_menu_guard();
	test_power_sleep();
	test_ssh_sessions();
	test_wifi();
	test_wifi_look();
	test_wifi_link();
	test_wifi_ping();
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller (strömknapp)\n", checks);
	return 0;
}
