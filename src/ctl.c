#include "ctl.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

#include "orient.h"
#include "pngw.h"
#include "power.h"
#include "sleep.h"
#include "surface.h"
#include "timelog.h"
#include "wifi.h"
#include "utf8.h"
#include "volume.h"
#include "wake.h"
#include "wl_app.h"
#include "wl_keymap.h"

static const struct {
	const char *name;
	enum pk_ctl_op op;
	int nums; /* antal heltal */
} cmds[] = {
	{ "shot", PK_CTL_SHOT, 0 }, { "tap", PK_CTL_TAP, 2 },   { "drag", PK_CTL_DRAG, 5 },
	{ "key", PK_CTL_KEY, 0 },   { "vol", PK_CTL_VOL, 1 },   { "back", PK_CTL_BACK, 0 },
	{ "show", PK_CTL_SHOW, 0 }, { "apps", PK_CTL_APPS, 0 }, { "state", PK_CTL_STATE, 0 },
	{ "power", PK_CTL_POWER, 0 }, { "screen", PK_CTL_SCREEN, 0 }, { "restart-shell", PK_CTL_RESTART_SHELL, 0 },
	{ "key-meta", PK_CTL_META, 0 }, { "restart-audio", PK_CTL_RESTART_AUDIO, 0 },
	{ "sleep-state", PK_CTL_SLEEP_STATE, 0 }, { "wifi-state", PK_CTL_WIFI_STATE, 0 },
	{ "wake", PK_CTL_WAKE, 0 }, { "lab", PK_CTL_LAB, 0 }, { "rotate", PK_CTL_ROTATE, 0 },
	{ "close", PK_CTL_CLOSE, 0 }, { "open", PK_CTL_OPEN, 0 }, { "notify", PK_CTL_NOTIFY, 0 },
};

static const struct {
	const char *name;
	uint32_t keysym;
} specials[] = {
	{ "esc", PK_KEYSYM_ESCAPE },	 { "enter", PK_KEYSYM_RETURN }, { "tab", PK_KEYSYM_TAB },
	{ "backspace", PK_KEYSYM_BACKSPACE }, { "delete", PK_KEYSYM_DELETE }, { "up", PK_KEYSYM_UP },
	{ "down", PK_KEYSYM_DOWN },	 { "left", PK_KEYSYM_LEFT },	 { "right", PK_KEYSYM_RIGHT },
};

/* Namnets keysym, eller 0. */
static uint32_t special_sym(const char *name, size_t len)
{
	for (size_t i = 0; i < sizeof(specials) / sizeof(specials[0]); i++)
		if (strlen(specials[i].name) == len && !strncmp(name, specials[i].name, len))
			return specials[i].keysym;
	int f;
	char tail, buf[8];
	if (len < sizeof(buf)) {
		memcpy(buf, name, len);
		buf[len] = 0;
		if (sscanf(buf, "f%d%c", &f, &tail) == 1 && f >= 1 && f <= 12 && buf[1] != '0' && buf[1] != '+')
			return PK_KEYSYM_F(f);
	}
	/* Ett tecken (ctrl+c). */
	const char *s = name;
	uint32_t cp = pk_utf8_next(&s);
	return len && (size_t)(s - name) == len && cp != 0xfffd ? pk_keysym_from_cp(cp) : 0;
}

int pk_ctl_special(const char *name, size_t len, uint32_t *keysym, uint32_t *mods)
{
	*mods = 0;
	for (;;) {
		if (len > 5 && !strncmp(name, "ctrl+", 5)) {
			*mods |= PK_MOD_CTRL;
			name += 5, len -= 5;
		} else if (len > 6 && !strncmp(name, "shift+", 6)) {
			*mods |= PK_MOD_SHIFT;
			name += 6, len -= 6;
		} else {
			break;
		}
	}
	uint32_t code, m;
	*keysym = special_sym(name, len);
	return *keysym && pk_keymap_lookup(*keysym, &code, &m) ? 0 : -1;
}

/* key: \n, \b och \\ avkodas, \{NAMN} blir PK_CTL_SPECIAL NAMN }; annat efter \ är fel. */
static int unescape(const char *s, char *out, size_t max)
{
	size_t n = 0;
	for (; *s; s++) {
		char ch = *s;
		if (ch == PK_CTL_SPECIAL)
			return -1;
		if (ch == '\\' && s[1] == '{') {
			const char *name = s + 2, *end = strchr(name, '}');
			uint32_t sym, mods;
			if (!end || pk_ctl_special(name, (size_t)(end - name), &sym, &mods) ||
			    n + 2 + (size_t)(end - name) >= max)
				return -1;
			out[n++] = PK_CTL_SPECIAL;
			memcpy(out + n, name, (size_t)(end - name) + 1);
			n += (size_t)(end - name) + 1;
			s = end;
			continue;
		}
		if (ch == '\\') {
			s++;
			ch = *s == 'n' ? '\n' : *s == 'b' ? '\b' : *s == '\\' ? '\\' : 0;
			if (!ch)
				return -1;
		}
		if (n + 1 >= max)
			return -1;
		out[n++] = ch;
	}
	out[n] = 0;
	return 0;
}

int pk_ctl_parse(const char *line, struct pk_ctl_cmd *c, const char **err)
{
	memset(c, 0, sizeof(*c));
	char buf[PK_CTL_LINE_MAX];
	size_t len = strlen(line);
	if (len >= sizeof(buf)) {
		*err = "för lång rad";
		return -1;
	}
	memcpy(buf, line, len + 1);
	if (len && buf[len - 1] == '\n')
		buf[--len] = 0;
	char *rest = buf + strcspn(buf, " ");
	if (*rest)
		*rest++ = 0;
	int k = -1;
	for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++)
		if (!strcmp(buf, cmds[i].name))
			k = (int)i;
	if (k < 0) {
		*err = "okänt kommando (shot, tap, drag, key, key-meta, vol, back, show, close, apps, state, power, screen, "
		       "restart-shell, restart-audio, sleep-state, wifi-state, lab, rotate, wake, open, notify)";
		return -1;
	}
	c->op = cmds[k].op;
	switch (c->op) {
	case PK_CTL_KEY:
		if (!*rest || unescape(rest, c->arg, sizeof(c->arg))) {
			*err = "key TEXT (\\n enter, \\b radera, \\\\ bakstreck, \\{esc} \\{f5} \\{ctrl+f5} …)";
			return -1;
		}
		return 0;
	case PK_CTL_SHOW:
	case PK_CTL_CLOSE:
		if (!*rest) {
			*err = c->op == PK_CTL_SHOW ? "show NAMN" : "close NAMN";
			return -1;
		}
		snprintf(c->arg, sizeof(c->arg), "%s", rest);
		return 0;
	case PK_CTL_WAKE: {
		char *id = strtok(rest, " "), *prio = strtok(NULL, " ");
		if (!id || strlen(id) >= PK_APP_PUSH_MAX || (prio && strcmp(prio, "hög")) || strtok(NULL, " ")) {
			*err = "wake APPID [hög]";
			return -1;
		}
		snprintf(c->arg, sizeof(c->arg), "%s", id);
		c->n[0] = prio != NULL;
		return 0;
	}
	case PK_CTL_OPEN:
		if (!pk_applist_url_ok(rest)) {
			*err = "open URL (utan blanksteg och styrtecken, inte '-' först)";
			return -1;
		}
		snprintf(c->arg, sizeof(c->arg), "%s", rest);
		return 0;
	case PK_CTL_NOTIFY: {
		/* APP|RUBRIK|TEXT: de två första '|' delar, TEXT får ha fler. */
		char *bar1 = strchr(rest, '|'), *bar2 = bar1 ? strchr(bar1 + 1, '|') : NULL;
		if (!bar2 || bar1 == rest || bar1 - rest >= PK_APP_NAME_MAX) {
			*err = "notify APP|RUBRIK|TEXT";
			return -1;
		}
		*bar1 = *bar2 = 0;
		for (char *p = bar1 + 1; *p; p++)
			*p = (unsigned char)*p < 0x20 || *p == 0x7f ? ' ' : *p;
		for (char *p = bar2 + 1; *p; p++)
			*p = (unsigned char)*p < 0x20 || *p == 0x7f ? ' ' : *p;
		memcpy(c->arg, rest, len - (size_t)(rest - buf) + 1);
		c->n[0] = (int)(bar1 + 1 - rest);
		c->n[1] = (int)(bar2 + 1 - rest);
		return 0;
	}
	case PK_CTL_LAB:
		if (strcmp(rest, "off") && strcmp(rest, "on") && strcmp(rest, "state")) {
			*err = "lab on|off|state";
			return -1;
		}
		c->n[0] = !strcmp(rest, "on") ? 1 : !strcmp(rest, "state") ? 2 : 0;
		return 0;
	case PK_CTL_ROTATE: {
		static const char *const how[] = { "0", "90", "180", "270", "auto", "state" };
		c->n[0] = -2;
		for (int i = 0; i < 6; i++)
			if (!strcmp(rest, how[i]))
				c->n[0] = i < 4 ? i : i == 4 ? -1 : 4;
		if (c->n[0] == -2) {
			*err = "rotate auto|0|90|180|270|state";
			return -1;
		}
		return 0;
	}
	case PK_CTL_POWER:
		if (strcmp(rest, "short") && strcmp(rest, "long")) {
			*err = "power short|long";
			return -1;
		}
		c->n[0] = !strcmp(rest, "long");
		return 0;
	case PK_CTL_TAP:
		if (!strncmp(rest, "-app ", 5)) {
			c->app = true;
			rest += 5;
		}
		break;
	case PK_CTL_SHOT: {
		char *tok = strtok(rest, " ");
		if (tok && !strcmp(tok, "-ppm")) {
			c->ppm = true;
			tok = strtok(NULL, " ");
		}
		if (tok) {
			snprintf(c->arg, sizeof(c->arg), "%s", tok);
			if (tok[0] != '/' || strtok(NULL, " ")) {
				*err = "shot [-ppm] [/absolut/fil]";
				return -1;
			}
		}
		return 0;
	}
	default:
		break;
	}
	int got = 0;
	for (char *tok = strtok(rest, " "); tok; tok = strtok(NULL, " ")) {
		char *end;
		long v = strtol(tok, &end, 10);
		if (*end || end == tok || got == cmds[k].nums || v < -100000 || v > 100000)
			goto bad;
		c->n[got++] = (int)v;
	}
	if (got != cmds[k].nums)
		goto bad;
	if (c->op == PK_CTL_DRAG && (c->n[4] <= 0 || c->n[4] > PK_CTL_DRAG_MAX_MS)) {
		*err = "drag: MS ska vara 1..10000";
		return -1;
	}
	return 0;
bad:
	*err = c->op == PK_CTL_TAP ? "tap [-app] X Y" : c->op == PK_CTL_DRAG ? "drag X1 Y1 X2 Y2 MS" :
	       c->op == PK_CTL_VOL ? "vol N" : "inga argument";
	return -1;
}

static void reply(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void reply(int fd, const char *fmt, ...)
{
	if (fd < 0)
		return;
	char buf[PK_CTL_REPLY_MAX];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n >= (int)sizeof(buf))
		n = sizeof(buf) - 1;
	/* Ett paket; får det inte plats i socketens buffert tappas svaret hellre än att loopen väntar. */
	send(fd, buf, (size_t)n, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static int default_peer_uid(int fd, uid_t *uid)
{
	struct ucred cr;
	socklen_t len = sizeof(cr);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len))
		return -1;
	*uid = cr.uid;
	return 0;
}

static void on_client(void *data, int fd, short revents);
static void on_listen(void *data, int fd, short revents);
static void on_timer(void *data, int fd, short revents);
static void on_close_timer(void *data, int fd, short revents);

int pk_ctl_init(struct pk_ctl *c, struct pk_loop *loop, struct pk_app *app, struct pk_volume *vol,
		pk_touch_cb touch, void *touch_data, FILE *log)
{
	*c = (struct pk_ctl){ .loop = loop, .app = app, .vol = vol, .touch = touch, .touch_data = touch_data,
			      .log = log ? log : stderr, .peer_uid = default_peer_uid, .lfd = -1, .wfd = -1, .g.fd = -1, .cfd = -1,
			      .close_ms = PK_CTL_CLOSE_MS };
	for (int i = 0; i < PK_CTL_CLIENTS; i++)
		c->cl[i] = c->closing[i].fd = -1;
	c->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	c->cfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (c->tfd < 0 || c->cfd < 0 || pk_loop_add(loop, c->tfd, on_timer, c) ||
	    pk_loop_add(loop, c->cfd, on_close_timer, c)) {
		if (log)
			fprintf(log, "pekskal: kontrollsocketens timer: %s\n", strerror(errno));
		pk_loop_remove(loop, c->tfd);
		if (c->tfd >= 0)
			close(c->tfd);
		if (c->cfd >= 0)
			close(c->cfd);
		c->tfd = c->cfd = -1;
		return -1;
	}
	return 0;
}

int pk_ctl_listen(struct pk_ctl *c, const char *path)
{
	const char *slash = strrchr(path, '/');
	if (path[0] != '/' || strlen(path) >= sizeof(c->path) || slash == path) {
		fprintf(c->log, "pekskal: kontrollsocketen %s: ska vara en absolut sökväg i en egen katalog, "
				"kortare än %zu tecken\n", path, sizeof(c->path));
		return -1;
	}
	snprintf(c->dir, sizeof(c->dir), "%.*s", (int)(slash - path), path);
	struct stat st;
	if ((mkdir(c->dir, 0700) && errno != EEXIST) || lstat(c->dir, &st)) {
		fprintf(c->log, "pekskal: %s: %s\n", c->dir, strerror(errno));
		return -1;
	}
	if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid()) {
		fprintf(c->log, "pekskal: %s är inte en katalog som skalets användare äger\n", c->dir);
		return -1;
	}
	if ((st.st_mode & 0777) != 0700 && chmod(c->dir, 0700)) {
		fprintf(c->log, "pekskal: chmod 0700 %s: %s\n", c->dir, strerror(errno));
		return -1;
	}
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	unlink(path); /* från ett skal som dog */
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	mode_t old = umask(0077);
	int r = fd < 0 ? -1 : bind(fd, (struct sockaddr *)&a, sizeof(a));
	umask(old);
	const char *what = fd < 0 ? "socket" : r ? "bind" : chmod(path, 0600) ? "chmod" : listen(fd, PK_CTL_CLIENTS) ? "listen" : NULL;
	if (what || pk_loop_add(c->loop, fd, on_listen, c)) {
		fprintf(c->log, "pekskal: kontrollsocketen %s: %s: %s\n", path, what ? what : "loopen",
			what ? strerror(errno) : "full");
		if (fd >= 0)
			close(fd);
		if (!r)
			unlink(path);
		return -1;
	}
	c->lfd = fd;
	snprintf(c->path, sizeof(c->path), "%s", path);
	return 0;
}

int pk_ctl_listen_wake(struct pk_ctl *c, const char *path, uid_t uid)
{
	if (path[0] != '/' || strlen(path) >= sizeof(c->wake_path)) {
		fprintf(c->log, "pekskal: väckningssocketen %s: ska vara en absolut sökväg kortare än %zu tecken\n",
			path, sizeof(c->wake_path));
		return -1;
	}
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	unlink(path); /* från ett skal som dog */
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	mode_t old = umask(0077);
	int r = fd < 0 ? -1 : bind(fd, (struct sockaddr *)&a, sizeof(a));
	umask(old);
	/* Ägaren först, sedan 0600: ingen annan hinner ansluta emellan (umask 0077 vid bind). */
	const char *what = fd < 0 ? "socket" : r ? "bind" : lchown(path, uid, (gid_t)-1) && uid != geteuid() ? "chown" :
			   chmod(path, 0600) ? "chmod" : listen(fd, PK_CTL_CLIENTS) ? "listen" : NULL;
	if (what || pk_loop_add(c->loop, fd, on_listen, c)) {
		fprintf(c->log, "pekskal: väckningssocketen %s: %s: %s\n", path, what ? what : "loopen",
			what ? strerror(errno) : "full");
		if (fd >= 0)
			close(fd);
		if (!r)
			unlink(path);
		return -1;
	}
	c->wfd = fd;
	c->wake_uid = uid;
	snprintf(c->wake_path, sizeof(c->wake_path), "%s", path);
	return 0;
}

/* Släng det som väntar på fd:n, så att close inte ger klienten ECONNRESET före svaret. */
static void discard(int fd)
{
	char b[PK_CTL_LINE_MAX];
	while (recv(fd, b, sizeof(b), MSG_DONTWAIT) > 0)
		;
}

static int add_client(struct pk_ctl *c, int fd, bool wake)
{
	uid_t uid = (uid_t)-1;
	bool root = !c->peer_uid(fd, &uid) && (uid == 0 || (wake && uid == c->wake_uid));
	if (!root) {
		fprintf(c->log, "pekskal: %s: uid %d avvisad\n", wake ? "väckningssocketen" : "kontrollsocketen", (int)uid);
		reply(fd, wake ? "fel bara appanvändaren och root får väcka" : "fel bara root får styra skalet");
	}
	for (int i = 0; i < PK_CTL_CLIENTS; i++) {
		if (c->cl[i] < 0 && !pk_loop_add(c->loop, fd, on_client, c)) {
			c->cl[i] = fd;
			c->rejected[i] = !root;
			c->wake_only[i] = wake;
			return root ? 0 : -1;
		}
	}
	if (root)
		reply(fd, "fel för många anslutningar");
	discard(fd);
	close(fd);
	return -1;
}

int pk_ctl_add_client(struct pk_ctl *c, int fd)
{
	return add_client(c, fd, false);
}

int pk_ctl_add_wake_client(struct pk_ctl *c, int fd)
{
	return add_client(c, fd, true);
}

static void drop_client(struct pk_ctl *c, int fd)
{
	for (int i = 0; i < PK_CTL_CLIENTS; i++)
		if (c->cl[i] == fd) {
			c->cl[i] = -1;
			c->rejected[i] = c->wake_only[i] = false;
		}
	if (c->g.fd == fd)
		c->g.fd = -1; /* trycket går klart ändå, men ingen får svar */
	for (int i = 0; i < PK_CTL_CLIENTS; i++)
		if (c->closing[i].fd == fd)
			c->closing[i].fd = -1; /* appen stängs ändå */
	pk_loop_remove(c->loop, fd);
	close(fd);
}

void pk_ctl_finish(struct pk_ctl *c)
{
	if (!c->loop) /* aldrig startad */
		return;
	for (int i = 0; i < PK_CTL_CLIENTS; i++)
		if (c->cl[i] >= 0)
			drop_client(c, c->cl[i]);
	if (c->lfd >= 0) {
		pk_loop_remove(c->loop, c->lfd);
		close(c->lfd);
		unlink(c->path);
		c->lfd = -1;
	}
	if (c->wfd >= 0) {
		pk_loop_remove(c->loop, c->wfd);
		close(c->wfd);
		unlink(c->wake_path);
		c->wfd = -1;
	}
	if (c->tfd >= 0) {
		pk_loop_remove(c->loop, c->tfd);
		close(c->tfd);
		c->tfd = -1;
	}
	if (c->cfd >= 0) {
		pk_loop_remove(c->loop, c->cfd);
		close(c->cfd);
		c->cfd = -1;
	}
}

static void on_listen(void *data, int fd, short revents)
{
	(void)revents;
	struct pk_ctl *c = data;
	for (int cfd; (cfd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0;)
		add_client(c, cfd, fd == c->wfd);
}

/* --- tryck och drag --- */

static void send_touch(struct pk_ctl *c, enum pk_touch_type type, int x, int y)
{
	struct pk_touch_event ev = { type, PK_TOUCH_SYNTH_SLOT, x, y, pk_now_us() };
	c->g.x = x;
	c->g.y = y;
	c->touch(c->touch_data, &ev);
}

static void arm(struct pk_ctl *c, uint64_t at_us)
{
	struct itimerspec it = { .it_value = { at_us / 1000000, at_us % 1000000 * 1000 } };
	timerfd_settime(c->tfd, TFD_TIMER_ABSTIME, &it, NULL);
}

/* Ett steg: MOTION mot målet, eller UP när tiden är ute. */
static void step(struct pk_ctl *c)
{
	uint64_t t = pk_now_us() - c->g.t0;
	if (t >= c->g.dur_us) {
		if (c->g.x != c->g.x2 || c->g.y != c->g.y2)
			send_touch(c, PK_TOUCH_MOTION, c->g.x2, c->g.y2);
		send_touch(c, PK_TOUCH_UP, c->g.x2, c->g.y2);
		c->g.on = false;
		reply(c->g.fd, "ok");
		c->g.fd = -1;
		return;
	}
	int x = c->g.x1 + (int)((int64_t)(c->g.x2 - c->g.x1) * (int64_t)t / (int64_t)c->g.dur_us);
	int y = c->g.y1 + (int)((int64_t)(c->g.y2 - c->g.y1) * (int64_t)t / (int64_t)c->g.dur_us);
	if (x != c->g.x || y != c->g.y)
		send_touch(c, PK_TOUCH_MOTION, x, y);
	uint64_t next = c->g.t0 + t - t % (PK_CTL_STEP_MS * 1000) + PK_CTL_STEP_MS * 1000;
	arm(c, next < c->g.t0 + c->g.dur_us ? next : c->g.t0 + c->g.dur_us);
}

static void on_timer(void *data, int fd, short revents)
{
	(void)revents;
	struct pk_ctl *c = data;
	uint64_t n;
	if (read(fd, &n, sizeof(n)) == sizeof(n) && c->g.on)
		step(c);
}

static void gesture(struct pk_ctl *c, int fd, int x1, int y1, int x2, int y2, int ms, bool drag)
{
	const struct pk_comp *comp = c->app->ui->comp;
	int xs[2] = { x1, x2 }, ys[2] = { y1, y2 };
	for (int i = 0; i < 2; i++) {
		if (xs[i] < 0 || ys[i] < 0 || xs[i] >= comp->pw || ys[i] >= comp->ph) {
			reply(fd, "fel utanför skärmen (%dx%d)", comp->pw, comp->ph);
			return;
		}
	}
	if (c->g.on) {
		reply(fd, "fel ett tryck pågår redan");
		return;
	}
	c->g.on = true;
	c->g.fd = fd;
	c->g.x1 = x1, c->g.y1 = y1, c->g.x2 = x2, c->g.y2 = y2;
	c->g.dur_us = (uint64_t)ms * 1000;
	send_touch(c, PK_TOUCH_DOWN, x1, y1);
	c->g.t0 = pk_now_us();
	arm(c, c->g.t0 + (drag && ms > PK_CTL_STEP_MS ? PK_CTL_STEP_MS : ms) * 1000ULL);
}

/* tap -app: appens punkt på panelen, efter skärmens vridning (läge 1: tap -app X Y = tap 799-Y X). */
static void tap(struct pk_ctl *c, int fd, const struct pk_ctl_cmd *cmd)
{
	int x = cmd->n[0], y = cmd->n[1];
	if (cmd->app) {
		const struct pk_comp *comp = c->app->ui->comp;
		const struct pk_surface *s = &comp->surf[PK_SURF_APP];
		int w = s->rect.w, h = s->rect.h;
		if (c->app->cur < 0 || !s->visible) {
			reply(fd, "fel ingen app visas");
			return;
		}
		if (x < 0 || y < 0 || x >= w || y >= h) {
			reply(fd, "fel utanför appen (%dx%d)", w, h);
			return;
		}
		pk_surface_to_screen(s, cmd->n[0], cmd->n[1], &x, &y);
		pk_comp_to_phys(comp, x, y, &x, &y);
	}
	gesture(c, fd, x, y, x, y, PK_CTL_TAP_MS, false);
}

/* --- skärmdump --- */

/* I barnet: komponera, skriv till FIL.tmp, döp om. Svaret till klienten. */
static void shot_child(struct pk_ctl *c, int fd, const char *path, bool ppm)
{
	const struct pk_comp *comp = c->app->ui->comp;
	struct pk_fb fb = { malloc((size_t)comp->pw * comp->ph * 4), comp->pw, comp->ph, comp->pw };
	char tmp[PK_CTL_LINE_MAX + 8];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	int r = -1, out = -1;
	if (fb.px) {
		pk_comp_compose(comp, &fb);
		if (ppm) {
			r = pk_fb_write_ppm(&fb, tmp);
		} else if ((out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644)) >= 0) {
			r = pk_png_write(out, &fb);
			if (close(out))
				r = -1;
		}
	}
	if (!r && rename(tmp, path))
		r = -1;
	if (r) {
		reply(fd, "fel %s: %s", fb.px ? path : "minne", strerror(errno));
		unlink(tmp);
	} else {
		reply(fd, "ok %s %dx%d", path, fb.w, fb.h);
	}
}

static void shot(struct pk_ctl *c, int fd, const struct pk_ctl_cmd *cmd)
{
	char path[PK_CTL_LINE_MAX];
	if (cmd->arg[0])
		snprintf(path, sizeof(path), "%s", cmd->arg);
	else if (c->dir[0])
		snprintf(path, sizeof(path), "%s/%s.%s", c->dir, PK_CTL_SHOT_NAME, cmd->ppm ? "ppm" : "png");
	else {
		reply(fd, "fel ange FIL");
		return;
	}
	/*
	 * Barnet får ytorna som de är nu (kopia vid skrivning) och gör allt tunga; skalet gör bara
	 * fork. Barnet svarar själv, så skalet släpper anslutningen.
	 */
	pid_t pid = fork();
	if (pid < 0) {
		reply(fd, "fel fork: %s", strerror(errno));
		return;
	}
	if (pid == 0) {
		/* Inget av skalets (drm, pekskärm, klienter) i barnet utom svaret. */
		if (fd > 3)
			close_range(3, (unsigned)fd - 1, 0);
		close_range((unsigned)fd + 1, ~0U, 0);
		setpriority(PRIO_PROCESS, 0, PK_CTL_SHOT_NICE);
		shot_child(c, fd, path, cmd->ppm);
		_exit(0);
	}
	c->last_shot = pid;
	drop_client(c, fd);
}

/* --- resten --- */

static int app_by_name(const struct pk_app *a, const char *name)
{
	for (int i = 0; i < PK_APP_MAX; i++)
		if (a->e[i].used && !strcmp(a->e[i].name, name))
			return i;
	for (int i = 0; i < PK_APP_MAX; i++)
		if (a->e[i].used && !strcasecmp(a->e[i].name, name))
			return i;
	return -1;
}

static void show(struct pk_ctl *c, int fd, const char *name)
{
	struct pk_app *a = c->app;
	int i = app_by_name(a, name);
	if (i < 0) {
		reply(fd, "fel ingen app heter '%s'", name);
		return;
	}
	struct pk_app_entry *e = &a->e[i];
	if (a->cur != i) {
		/* Som ett tryck på rutan: visa, starta, vänta på fönstret, eller stäng en process utan klient. */
		struct pk_home *h = &a->ui->home;
		if (h->on_app)
			h->on_app(h->app_data, i);
	}
	if (a->cur == i)
		reply(fd, "ok visas %s", e->name);
	else if (e->launching)
		reply(fd, "ok startar %s", e->name);
	else if (a->loading == i)
		reply(fd, "ok väntar på fönster från %s", e->name);
	else if (e->closing)
		reply(fd, "fel %s visade inget och stängs", e->name);
	else
		reply(fd, "fel %s gick inte att starta", e->name);
}

/* Är appen som close väntar på borta (rutan tömd eller bytt app räknas också)? */
static bool close_done(const struct pk_ctl *c, int k)
{
	const struct pk_app_entry *e = &c->app->e[c->closing[k].app];
	return !e->used || strcmp(e->name, c->closing[k].name) || (!e->client && !e->pid && !e->closing);
}

static void arm_close(struct pk_ctl *c, bool on)
{
	struct itimerspec it = { .it_value = { 0, on ? PK_CTL_CLOSE_POLL_MS * 1000000L : 0 },
				 .it_interval = { 0, on ? PK_CTL_CLOSE_POLL_MS * 1000000L : 0 } };
	timerfd_settime(c->cfd, 0, &it, NULL);
}

/* Svara dem vars app gått eller vars tid är ute; timern går så länge någon väntar. */
static void on_close_timer(void *data, int fd, short revents)
{
	(void)revents;
	struct pk_ctl *c = data;
	uint64_t n, now = pk_now_us();
	if (read(fd, &n, sizeof(n)) != sizeof(n))
		return;
	bool waiting = false;
	for (int k = 0; k < PK_CTL_CLIENTS; k++) {
		int cfd = c->closing[k].fd;
		if (cfd < 0)
			continue;
		if (close_done(c, k))
			reply(cfd, "ok stängd %s", c->closing[k].name);
		else if (now >= c->closing[k].end_us)
			reply(cfd, "fel %s har inte stängt på %.1f s", c->closing[k].name, c->close_ms / 1000.0);
		else {
			waiting = true;
			continue;
		}
		c->closing[k].fd = -1;
	}
	if (!waiting)
		arm_close(c, false);
}

/* close NAMN: som × i raden; svaret när appen gått (on_close_timer). */
static void close_app(struct pk_ctl *c, int fd, const char *name)
{
	struct pk_app *a = c->app;
	int i = app_by_name(a, name);
	if (i < 0) {
		reply(fd, "fel ingen app heter '%s'", name);
		return;
	}
	struct pk_app_entry *e = &a->e[i];
	char nm[sizeof(c->closing[0].name)];
	snprintf(nm, sizeof(nm), "%s", e->name);
	if (!e->client && !e->pid && !e->closing) {
		reply(fd, "ok %s kör inte", nm);
		return;
	}
	pk_app_close(a, i);
	int k = 0;
	while (k < PK_CTL_CLIENTS && c->closing[k].fd >= 0 && c->closing[k].fd != fd)
		k++;
	if (k == PK_CTL_CLIENTS) { /* kan inte hända: en per anslutning */
		reply(fd, "fel för många som väntar");
		return;
	}
	c->closing[k].fd = fd;
	c->closing[k].app = i;
	memcpy(c->closing[k].name, nm, sizeof(nm));
	c->closing[k].end_us = pk_now_us() + (uint64_t)c->close_ms * 1000;
	if (close_done(c, k)) { /* startade bara, utan process och klient */
		reply(fd, "ok stängd %s", nm);
		c->closing[k].fd = -1;
		return;
	}
	arm_close(c, true);
}

static void apps(struct pk_ctl *c, int fd)
{
	const struct pk_app *a = c->app;
	char buf[PK_CTL_REPLY_MAX];
	int n = 0, count = 0;
	for (int i = 0; i < PK_APP_MAX; i++)
		count += a->e[i].used;
	n += snprintf(buf + n, sizeof(buf) - n, "ok %d", count);
	for (int i = 0; i < PK_APP_MAX && n < (int)sizeof(buf); i++) {
		const struct pk_app_entry *e = &a->e[i];
		if (!e->used)
			continue;
		const char *st = e->closing ? "stängs" : e->launching ? "startar" : e->client || e->pid ? "kör" : "av";
		n += snprintf(buf + n, sizeof(buf) - n, "\n%s\t%s%s", e->name, st, a->cur == i ? " visas" : "");
		if (e->pid && n < (int)sizeof(buf))
			n += snprintf(buf + n, sizeof(buf) - n, " pid=%d", (int)e->pid);
		int rank = e->unknown ? -1 : pk_recent_rank(&a->recent, e->name);
		if (rank >= 0 && n < (int)sizeof(buf))
			n += snprintf(buf + n, sizeof(buf) - n, " senast=%d", rank + 1);
		char cat[PK_HOME_NAME_MAX];
		pk_home_cat_title(e->cat, cat, sizeof(cat));
		if (n < (int)sizeof(buf))
			n += snprintf(buf + n, sizeof(buf) - n, " kat=%s", cat);
	}
	reply(fd, "%s", buf);
}

static long rss_kb(void)
{
	long size, res = -1;
	FILE *f = fopen("/proc/self/statm", "re");
	if (f && fscanf(f, "%ld %ld", &size, &res) != 2)
		res = -1;
	if (f)
		fclose(f);
	return res < 0 ? -1 : res * (sysconf(_SC_PAGESIZE) / 1024);
}

static void state(struct pk_ctl *c, int fd)
{
	const struct pk_app *a = c->app;
	char vol[16] = "ingen";
	if (c->vol && pk_volume_active(c->vol)) {
		if (c->vol->muted)
			snprintf(vol, sizeof(vol), "tyst");
		else
			snprintf(vol, sizeof(vol), "%d%%", c->vol->pct);
	}
	reply(fd, "ok vol=%s rss=%ldkB visad=%s", vol, rss_kb(), a->cur >= 0 ? a->e[a->cur].name : "hem");
}

static void key(struct pk_ctl *c, int fd, const char *text)
{
	int n = 0;
	for (const char *s = text; *s;) {
		if (*s == PK_CTL_SPECIAL) {
			/* Bara till den visade appen: hemmets textrad har ingen användning för dem. */
			const char *name = s + 1, *end = strchr(name, '}');
			uint32_t sym, mods;
			pk_ctl_special(name, (size_t)(end - name), &sym, &mods);
			if (c->app->cur < 0 || !pk_wl_mapped(c->app->wl) || pk_wl_send_key(c->app->wl, sym, mods)) {
				reply(fd, "fel \\{%.*s} efter %d tecken: ingen app visas", (int)(end - name), name, n);
				return;
			}
			s = end + 1;
			n++;
			continue;
		}
		const char *start = s;
		if (pk_utf8_next(&s) == 0xfffd) {
			reply(fd, "fel ogiltig utf-8 efter %d tecken", n);
			return;
		}
		char ch[8];
		snprintf(ch, sizeof(ch), "%.*s", (int)(s - start), start);
		pk_kbd_send(&c->app->ui->kbd, ch);
		n++;
	}
	reply(fd, "ok %d tecken", n);
}

static void power(struct pk_ctl *c, int fd, bool long_press)
{
	struct pk_power *p = c->power;
	if (!p) {
		reply(fd, "fel ingen strömknapp");
		return;
	}
	bool menu = p->menu;
	pk_power_action(p, long_press ? PK_POWER_LONG : PK_POWER_SHORT, pk_now_us());
	if (p->menu)
		reply(fd, "ok meny");
	else if (menu)
		reply(fd, "ok meny stängd");
	else
		reply(fd, "ok skärm %s", pk_power_screen_on(p) ? "på" : "av");
}

static void restart_shell(struct pk_ctl *c, int fd)
{
	if (!c->power)
		reply(fd, "fel ingen strömmeny");
	else if (pk_power_restart_shell(c->power, pk_now_us()))
		reply(fd, "fel ett val i strömmenyn pågår redan");
	else
		reply(fd, "ok startar om skalet");
}

/* Skärmen, de frysta apparna och sömnens governor och suspend. */
static void sleep_state(struct pk_ctl *c, int fd)
{
	char frozen[PK_APP_MAX * PK_APP_NAME_MAX] = "", rest[512] = "governor=orörd suspend=- suspends=0 pek=-";
	size_t n = 0;
	for (int i = 0; i < PK_APP_MAX && n < sizeof(frozen); i++)
		if (c->app->e[i].used && c->app->e[i].frozen)
			n += snprintf(frozen + n, sizeof(frozen) - n, "%s%s", n ? "," : "", c->app->e[i].name);
	if (c->power && c->power->sleep)
		pk_sleep_describe(c->power->sleep, pk_now_us(), rest, sizeof(rest));
	reply(fd, "ok skärm=%s frysta=%s %s", !c->power || pk_power_screen_on(c->power) ? "på" : "av", n ? frozen : "-",
	      rest);
}

/* Wifi-vaktens senaste svar och steg, läget och länken (wifi.h). */
static void wifi_state(struct pk_ctl *c, int fd)
{
	char rest[PK_WIFI_TEXT_MAX];
	if (!c->wifi) {
		reply(fd, "ok wifi=av");
		return;
	}
	pk_wifi_describe(c->wifi, pk_now_us(), rest, sizeof(rest));
	reply(fd, "ok wifi=%s %s", c->wifi->watching ? "på" : "av", rest);
}

/* Labbläget på (1), av (0) eller bara läst (2). */
static void lab(struct pk_ctl *c, int fd, int how)
{
	struct pk_sleep *z = c->power ? c->power->sleep : NULL;
	if (!z) {
		reply(fd, "fel ingen sömn");
		return;
	}
	bool saved = how == 2 || !pk_power_set_lab(c->power, how, pk_now_us());
	reply(fd, "ok labbläge %s%s", z->lab ? "på" : "av", saved ? "" : " (sparas inte)");
}

/* Rotationen auto (-1), låst (0..3) eller bara läst (4). */
static void rotate(struct pk_ctl *c, int fd, int how)
{
	struct pk_orient *o = c->power ? c->power->orient : NULL;
	if (!o) {
		reply(fd, "fel ingen rotation");
		return;
	}
	bool saved = how == 4 || !pk_power_set_rotation(c->power, how, pk_now_us());
	reply(fd, "ok rotation=%s läge=%d skärm=%d%s", o->lock < 0 ? "auto" : "låst", pk_orient_get(o) * 90,
	      c->app->ui->comp->rot * 90, saved ? "" : " (sparas inte)");
}

static void restart_audio(struct pk_ctl *c, int fd)
{
	if (!c->power || !c->power->audio)
		reply(fd, "fel inget ljud att starta om");
	else if (pk_power_restart_audio(c->power, pk_now_us(), PK_POWER_AUDIO_MANUAL))
		reply(fd, "fel ett val i strömmenyn pågår redan");
	else
		reply(fd, "ok startar om ljudet");
}

static void wake(struct pk_ctl *c, int fd, const char *id, bool high)
{
	if (!c->wake) {
		reply(fd, "fel ingen väckning");
		return;
	}
	int i;
	enum pk_wake_result r = pk_wake(c->wake, id, high, pk_now_us(), &i);
	const char *name = i >= 0 ? c->app->e[i].name : "";
	switch (r) {
	case PK_WAKE_NO_APP: reply(fd, "fel ingen app med push=%s", id); break;
	case PK_WAKE_RUNNING: reply(fd, "ok kör %s", name); break;
	case PK_WAKE_STARTED: reply(fd, "ok startar %s", name); break;
	case PK_WAKE_FAILED: reply(fd, "fel %s gick inte att starta", name); break;
	}
}

static void open_url(struct pk_ctl *c, int fd, const char *url)
{
	if (!c->wake) {
		reply(fd, "fel ingen väckning");
		return;
	}
	int i;
	enum pk_open_result r = pk_wake_open(c->wake, url, pk_now_us(), &i);
	const char *name = i >= 0 ? c->app->e[i].name : "";
	switch (r) {
	case PK_OPEN_NO_APP: reply(fd, "fel ingen app med |länk"); break;
	case PK_OPEN_STARTED: reply(fd, "ok startar %s", name); break;
	case PK_OPEN_RESTART: reply(fd, "ok startar om %s", name); break;
	case PK_OPEN_FAILED: reply(fd, "fel %s gick inte att starta", name); break;
	}
}

static void notify(struct pk_ctl *c, int fd, const struct pk_ctl_cmd *cmd)
{
	if (!c->wake) {
		reply(fd, "fel ingen väckning");
		return;
	}
	int i;
	const char *app = cmd->arg;
	enum pk_notify_result r = pk_wake_notify(c->wake, app, cmd->arg + cmd->n[0], cmd->arg + cmd->n[1], pk_now_us(), &i);
	const char *name = i >= 0 ? c->app->e[i].name : "";
	switch (r) {
	case PK_NOTIFY_NO_APP: reply(fd, "fel ingen app %s", app); break;
	case PK_NOTIFY_SHOWN: reply(fd, "ok visas %s", name); break;
	case PK_NOTIFY_HELD: reply(fd, "ok väntar %s", name); break;
	case PK_NOTIFY_QUIET: reply(fd, "ok tyst %s", name); break;
	case PK_NOTIFY_VISIBLE: reply(fd, "ok syns redan %s", name); break;
	case PK_NOTIFY_FAILED: reply(fd, "fel slut på minne"); break;
	}
}

static void run(struct pk_ctl *c, int fd, const char *line, bool wake_only)
{
	struct pk_ctl_cmd cmd;
	const char *err;
	if (pk_ctl_parse(line, &cmd, &err)) {
		reply(fd, "fel %s", err);
		return;
	}
	if (wake_only && cmd.op != PK_CTL_WAKE && cmd.op != PK_CTL_OPEN && cmd.op != PK_CTL_NOTIFY) {
		reply(fd, "fel bara wake, open och notify på väckningssocketen");
		return;
	}
	/* Texten i key loggas aldrig: den kan vara ett lösenord (pkctl key -). Inte heller notisens
	 * text (pk_wake_notify loggar app och rubrik). */
	if (cmd.op == PK_CTL_KEY)
		fprintf(c->log, "pekskal: ctl: key (%zu byte, texten loggas inte)\n", strlen(cmd.arg));
	else if (cmd.op != PK_CTL_NOTIFY && cmd.op != PK_CTL_STATE && cmd.op != PK_CTL_APPS && cmd.op != PK_CTL_SCREEN &&
		 !(cmd.op == PK_CTL_LAB && cmd.n[0] == 2) && !(cmd.op == PK_CTL_ROTATE && cmd.n[0] == 4))
		fprintf(c->log, "pekskal: ctl: %s\n", line);
	switch (cmd.op) {
	case PK_CTL_SHOT: shot(c, fd, &cmd); break;
	case PK_CTL_TAP: tap(c, fd, &cmd); break;
	case PK_CTL_DRAG: gesture(c, fd, cmd.n[0], cmd.n[1], cmd.n[2], cmd.n[3], cmd.n[4], true); break;
	case PK_CTL_KEY: key(c, fd, cmd.arg); break;
	case PK_CTL_VOL:
		if (!c->vol || pk_volume_set(c->vol, cmd.n[0], pk_now_us()))
			reply(fd, "fel ingen mixer");
		else
			reply(fd, "ok %d%%", cmd.n[0] < 0 ? 0 : cmd.n[0] > 100 ? 100 : cmd.n[0]);
		break;
	case PK_CTL_BACK:
		pk_app_show(c->app, -1);
		reply(fd, "ok hem");
		break;
	case PK_CTL_SHOW: show(c, fd, cmd.arg); break;
	case PK_CTL_CLOSE: close_app(c, fd, cmd.arg); break;
	case PK_CTL_APPS: apps(c, fd); break;
	case PK_CTL_STATE: state(c, fd); break;
	case PK_CTL_POWER: power(c, fd, cmd.n[0]); break;
	case PK_CTL_RESTART_SHELL: restart_shell(c, fd); break;
	case PK_CTL_RESTART_AUDIO: restart_audio(c, fd); break;
	case PK_CTL_SLEEP_STATE: sleep_state(c, fd); break;
	case PK_CTL_WIFI_STATE: wifi_state(c, fd); break;
	case PK_CTL_META: {
		enum pk_app_meta m = pk_app_meta(c->app, pk_now_us());
		reply(fd, "ok %s", m == PK_APP_META_BAR ? "rad" : m == PK_APP_META_HOME ? "hem" : "inget");
		break;
	}
	case PK_CTL_WAKE: wake(c, fd, cmd.arg, cmd.n[0]); break;
	case PK_CTL_OPEN: open_url(c, fd, cmd.arg); break;
	case PK_CTL_NOTIFY: notify(c, fd, &cmd); break;
	case PK_CTL_LAB: lab(c, fd, cmd.n[0]); break;
	case PK_CTL_ROTATE: rotate(c, fd, cmd.n[0]); break;
	case PK_CTL_SCREEN:
		if (c->power)
			reply(fd, "ok %s", pk_power_screen_on(c->power) ? "on" : "off");
		else
			reply(fd, "fel ingen strömknapp");
		break;
	}
}

static void on_client(void *data, int fd, short revents)
{
	struct pk_ctl *c = data;
	bool wake_only = false;
	for (int i = 0; i < PK_CTL_CLIENTS; i++) {
		if (c->cl[i] == fd && c->rejected[i]) {
			discard(fd);
			drop_client(c, fd);
			return;
		}
		if (c->cl[i] == fd)
			wake_only = c->wake_only[i];
	}
	char line[PK_CTL_LINE_MAX + 1];
	ssize_t n = recv(fd, line, sizeof(line) - 1, MSG_DONTWAIT);
	if (n < 0 && (errno == EAGAIN || errno == EINTR) && !(revents & (POLLHUP | POLLERR)))
		return;
	if (n <= 0) {
		drop_client(c, fd);
		return;
	}
	if (n == (ssize_t)sizeof(line) - 1) { /* resten av paketet är slängt */
		reply(fd, "fel för lång rad");
		return;
	}
	line[n] = 0;
	if (memchr(line, 0, (size_t)n)) {
		reply(fd, "fel NUL i raden");
		return;
	}
	run(c, fd, line, wake_only);
}
