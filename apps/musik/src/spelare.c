/*
 * pkspelare: musikens uppspelning i en egen process, utan Wayland, så att musiken spelar vidare
 * när skalet eller pkmusik startas om. Äger libmpv (player.c), spellistan, positionen, pausen och
 * volymen. Styrs över en unix-socket (proto.h), bara av samma användare (SO_PEERCRED).
 *
 * Senaste spellistan och indexet sparas i ~/.local/state/pkspelare.json (0600), positionen också
 * utom för radio. Vid start läses den in pausad: inget spelar förrän någon säger resume/toggle,
 * och mpv laddas först då.
 *
 * Pausad håller pkspelare inte ljudkortet (andra program väntar annars i open på det): paus
 * stoppar mpv, så att ljudutgången stängs, och resume laddar spåret igen från positionen. Radio
 * börjar om strömmen, en direktsändning kan ändå inte fortsätta där den var.
 *
 * libmpv och ffmpeg (~54 MB) går inte att lämna tillbaka utan att processen slutar. Därför
 * avslutar pkspelare sig (status 0, tillståndet sparat pausat) på 'release' (en annan app vill ha
 * ljudet) och när mpv varit laddad utan att spela i --release-after s. Nästa anslutning startar en
 * ny (systemd, eller pkmusik), som fortsätter pausad utan libmpv.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

#include "player.h"
#include "proto.h"

#define CLIENTS 8
#define SAVE_EVERY_S 30 /* positionen sparas så här ofta medan något spelar */
#define AO_RETRY_S 4     /* ljudutgången föll: försök igen efter så här många s … */
#define AO_RETRIES 3     /* … högst så här många gånger, sedan först vid resume */
#define RELEASE_AFTER_S 60 /* mpv laddad men inte spelat så här länge: avsluta (--release-after) */

struct spelare {
	struct mu_player *player;
	struct mu_playlist list;
	int index;       /* spåret som spelar eller väntar, -1 = inget */
	bool started;    /* mpv har listan */
	bool parked;     /* inte startad efter en paus: now (längd, titel) gäller fortfarande */
	double at;       /* inte startad: position att börja från */
	struct mu_now now; /* senaste från mpv; titel och artist pekar på de egna kopiorna nedan */
	char *media_title, *artist; /* mpv:s frigörs när mpv stoppas (paus), de här står kvar */
	int volume;
	long last_sec;   /* positionen (hela s) i senaste rapporten */
	int ticks;
	bool ticking;
	int begin_index;   /* senaste start(): spåret och positionen */
	double begin_at;
	/* Ljudutgången gick inte att öppna (ljudkortet upptaget): felet står i tillståndet tills
	 * något spelat ett par sekunder. "" = inget. */
	char stall[160];
	int retries;

	int release_after; /* s, 0 = aldrig */
	bool idle_armed;

	int lfd, tfd, sfd, rfd, ifd;
	struct {
		int fd; /* -1 = ledig */
		bool sub;
	} cl[CLIENTS];
	char sock[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char *statefile;
	bool quit;
};

static bool radio(const struct spelare *s)
{
	return s->index >= 0 && s->index < s->list.n && !strcmp(s->list.v[s->index].src, "radio");
}

static double position(struct spelare *s)
{
	return s->started ? mu_player_time(s->player) : s->at;
}

/* ---- tillståndsfilen ---- */

/* mkdir -p för katalogerna i path (inte sista ledet), 0700. */
static void make_dirs(const char *path)
{
	char *p = strdup(path);
	for (char *q = p ? p + 1 : NULL; q && (q = strchr(q, '/')); q++) {
		*q = 0;
		mkdir(p, 0700);
		*q = '/';
	}
	free(p);
}

static void save(struct spelare *s)
{
	if (!s->statefile)
		return;
	if (s->index < 0 || !s->list.n) {
		unlink(s->statefile);
		return;
	}
	char *js = mu_saved_json(&s->list, s->index, radio(s) ? 0 : position(s));
	char tmp[600];
	if (!js || snprintf(tmp, sizeof(tmp), "%s.tmp", s->statefile) >= (int)sizeof(tmp)) {
		free(js);
		return;
	}
	make_dirs(s->statefile);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	size_t len = strlen(js);
	/* Filen kan innehålla Jellyfins nyckel: bara ägaren, också om den fanns med andra rättigheter. */
	if (fd < 0 || fchmod(fd, 0600) || write(fd, js, len) != (ssize_t)len) {
		fprintf(stderr, "pkspelare: kan inte skriva %s: %s\n", tmp, strerror(errno));
		if (fd >= 0) {
			close(fd);
			unlink(tmp);
		}
	} else {
		close(fd);
		if (rename(tmp, s->statefile))
			fprintf(stderr, "pkspelare: kan inte skriva %s: %s\n", s->statefile, strerror(errno));
	}
	free(js);
}

static void restore(struct spelare *s)
{
	if (!s->statefile)
		return;
	FILE *f = fopen(s->statefile, "re");
	if (!f)
		return;
	char *buf = malloc(MU_MSG_MAX);
	size_t n = buf ? fread(buf, 1, MU_MSG_MAX, f) : 0;
	fclose(f);
	if (n && n < MU_MSG_MAX && !mu_saved_parse(buf, n, &s->list, &s->index, &s->at)) {
		s->now.paused = true;
		fprintf(stderr, "pkspelare: fortsätter pausad i en spellista med %d spår\n", s->list.n);
	} else if (n) {
		fprintf(stderr, "pkspelare: kan inte läsa %s\n", s->statefile);
	}
	free(buf);
}

/* ---- tillståndet ut ---- */

static void build(struct spelare *s, struct mu_state *st, const struct mu_now *now)
{
	*st = (struct mu_state){ .index = -1, .count = s->list.n, .volume = s->volume };
	if (s->index >= 0 && s->index < s->list.n) {
		const struct mu_entry *e = &s->list.v[s->index];
		st->index = s->index;
		st->title = e->name;
		st->sub = e->sub;
		st->src = e->src;
		st->paused = s->started ? now->paused : true;
		bool live = s->started || s->parked;
		/* Radio: mpv:s längd är det buffrade och växer; en direktsändning har ingen längd. */
		st->dur = live && !radio(s) ? now->dur : 0;
		st->pos = position(s);
		if (live) {
			/* Utan taggar är mpv:s titel filnamnet ur adressen, och där kan nyckeln stå. */
			const char *mt = now->media_title;
			st->media_title = mt && !strstr(e->url, mt) ? (char *)mt : NULL;
			st->artist = (char *)now->artist;
		}
	}
	if (now->error) {
		st->error = (char *)now->error;
		st->error_title = now->error_pos >= 0 && now->error_pos < s->list.n ? s->list.v[now->error_pos].name : "";
	} else if (s->stall[0]) {
		st->error = s->stall;
		st->error_title = st->index >= 0 ? st->title : "";
	}
}

static void drop(struct spelare *s, int i)
{
	close(s->cl[i].fd);
	s->cl[i].fd = -1;
	s->cl[i].sub = false;
}

static void reply(struct spelare *s, int i, const char *msg)
{
	if (send(s->cl[i].fd, msg, strlen(msg), MSG_NOSIGNAL | MSG_DONTWAIT) < 0 && errno != EAGAIN)
		drop(s, i);
}

static void push(struct spelare *s, const struct mu_now *now)
{
	struct mu_state st;
	build(s, &st, now);
	s->last_sec = (long)st.pos;
	char *js = mu_state_json(&st);
	for (int i = 0; js && i < CLIENTS; i++)
		if (s->cl[i].fd >= 0 && s->cl[i].sub)
			reply(s, i, js); /* full kö: den här rapporten hoppas över, nästa kommer */
	free(js);
}

/* Sekundtimern går bara medan något spelar. */
static void set_ticking(struct spelare *s)
{
	bool on = s->started && s->index >= 0 && !s->now.paused;
	if (on == s->ticking)
		return;
	struct itimerspec it = { 0 };
	if (on)
		it.it_interval.tv_sec = it.it_value.tv_sec = 1;
	timerfd_settime(s->tfd, 0, &it, NULL);
	s->ticking = on;
	s->ticks = 0;
}

static void retry_in(struct spelare *s, int sec)
{
	struct itimerspec it = { .it_value.tv_sec = sec };
	timerfd_settime(s->rfd, 0, &it, NULL);
}

/* Tomgångstimern går medan mpv är laddad men inte spelar (pausad, stoppad, ljudet upptaget). */
static void set_idle(struct spelare *s)
{
	bool on = s->release_after > 0 && !s->started && mu_player_loaded(s->player);
	if (on == s->idle_armed)
		return;
	struct itimerspec it = { .it_value.tv_sec = on ? s->release_after : 0 };
	timerfd_settime(s->ifd, 0, &it, NULL);
	s->idle_armed = on;
}

static void clear_stall(struct spelare *s)
{
	s->stall[0] = 0;
	s->retries = 0;
	retry_in(s, 0);
}

/* ---- mpv ---- */

/* Ljudutgången gick inte att öppna: stanna pausad på spåret (mpv är stoppad), med felet i
 * tillståndet, och försök igen om en stund. */
static void ao_failed(struct spelare *s, const struct mu_now *now)
{
	int i = now->error_pos >= 0 && now->error_pos < s->list.n ? now->error_pos : s->index;
	if (i < 0 || i >= s->list.n)
		i = 0;
	s->started = false;
	s->index = i;
	s->at = i == s->begin_index ? s->begin_at : 0;
	snprintf(s->stall, sizeof(s->stall), "ljudet är upptaget: %s", now->error);
	fprintf(stderr, "pkspelare: kan inte spela \"%s\": %s\n", s->list.v[i].name, s->stall);
	s->now = (struct mu_now){ .pos = -1, .idle = true, .error_pos = -1 };
	save(s);
	push(s, &s->now);
	if (s->retries < AO_RETRIES) {
		s->retries++;
		retry_in(s, AO_RETRY_S);
	}
	set_ticking(s);
	set_idle(s);
}

/* now in i s->now, med egna kopior av strängarna: mpv:s gäller bara till nästa
 * mu_player_events. */
static void keep_now(struct spelare *s, const struct mu_now *now)
{
	char *mt = now->media_title ? strdup(now->media_title) : NULL;
	char *ar = now->artist ? strdup(now->artist) : NULL;
	free(s->media_title);
	free(s->artist);
	s->media_title = mt;
	s->artist = ar;
	s->now = *now;
	s->now.media_title = mt;
	s->now.artist = ar;
}

static void player_events(struct spelare *s)
{
	struct mu_now now;
	if (!mu_player_events(s->player, &now))
		return;
	if (!s->started)
		return; /* det sista från mpv efter stop eller ett fel i ljudutgången */
	if (s->list.n && now.ao_failed) {
		ao_failed(s, &now);
		return;
	}
	keep_now(s, &now);
	int index = now.idle || now.pos < 0 || now.pos >= s->list.n ? -1 : now.pos;
	if (now.error)
		fprintf(stderr, "pkspelare: kunde inte spela \"%s\": %s\n",
			now.error_pos >= 0 && now.error_pos < s->list.n ? s->list.v[now.error_pos].name : "", now.error);
	bool moved = index != s->index;
	s->index = index;
	if (moved || now.paused)
		save(s);
	push(s, &now);
	s->now.error = NULL; /* rapporteras en gång */
	set_ticking(s);
	set_idle(s);
}

static int start(struct spelare *s, int index, double at)
{
	char **urls = calloc(s->list.n, sizeof(*urls));
	if (!urls)
		return -1;
	for (int i = 0; i < s->list.n; i++)
		urls[i] = s->list.v[i].url;
	int r = mu_player_play(s->player, urls, s->list.n, index, at);
	free(urls);
	s->started = r == 0;
	s->parked = false;
	s->begin_index = s->index = index;
	s->begin_at = at;
	s->at = 0;
	s->now = (struct mu_now){ .pos = index, .error_pos = -1 };
	if (r) {
		/* Inget kan spelas: listan är kvar, så att ett nytt försök (resume) går. */
		s->at = at;
		s->now = (struct mu_now){ .pos = -1, .idle = true, .error = "libmpv saknas eller startar inte",
					  .error_pos = index };
		fprintf(stderr, "pkspelare: kan inte spela: %s\n", s->now.error);
	}
	return r;
}

/* Paus: stoppa mpv, så att ljudkortet släpps, och stå kvar på spåret och positionen. */
static void park(struct spelare *s)
{
	double at = radio(s) ? 0 : position(s);
	if (at <= 0 && !radio(s) && s->index == s->begin_index)
		at = s->begin_at; /* pausad innan spåret laddats: dit det skulle */
	mu_player_stop(s->player);
	s->started = false;
	s->parked = true;
	s->at = at;
	s->now.paused = true;
	s->now.error = NULL;
	save(s);
}

/* ---- kommandon ---- */

static void command(struct spelare *s, int i, const char *line)
{
	struct mu_cmd c;
	const char *err;
	if (mu_cmd_parse(line, &c, &err)) {
		char msg[128];
		snprintf(msg, sizeof(msg), "err %s", err);
		reply(s, i, msg);
		return;
	}
	bool changed = true, have = s->index >= 0 && s->index < s->list.n;
	switch (c.op) {
	case MU_OP_PLAY:
		clear_stall(s);
		mu_playlist_clear(&s->list);
		s->list = c.list;
		c.list = (struct mu_playlist){ 0 };
		start(s, c.index, 0);
		save(s);
		break;
	case MU_OP_RESUME:
	case MU_OP_TOGGLE:
		if (s->started) {
			if (c.op == MU_OP_TOGGLE && !s->now.paused)
				park(s);
			else
				mu_player_pause(s->player, false);
		} else if (have) {
			clear_stall(s); /* faller ljudutgången igen kommer felet direkt */
			start(s, s->index, s->at);
		}
		else
			changed = false;
		break;
	case MU_OP_PAUSE:
		retry_in(s, 0); /* pausad efter ett ljudfel: inga fler försök */
		if (s->started)
			park(s);
		else
			changed = false;
		break;
	case MU_OP_NEXT:
	case MU_OP_PREV:
		if (s->started) {
			(c.op == MU_OP_NEXT ? mu_player_next : mu_player_prev)(s->player);
			changed = false;
		} else if (have) {
			/* Inte startad: flytta i listan, utan att börja spela. */
			int to = s->index + (c.op == MU_OP_NEXT ? 1 : -1);
			if (to >= 0 && to < s->list.n) {
				s->index = to;
				s->at = 0;
				s->parked = false;
				save(s);
			}
		}
		break;
	case MU_OP_SEEK:
		if (radio(s))
			break;
		if (s->started)
			mu_player_seek_to(s->player, c.num);
		else if (have)
			s->at = c.num;
		break;
	case MU_OP_STOP:
		clear_stall(s);
		mu_player_stop(s->player);
		mu_playlist_clear(&s->list);
		s->started = false;
		s->parked = false;
		s->index = -1;
		s->at = 0;
		s->now = (struct mu_now){ .pos = -1, .idle = true, .error_pos = -1 };
		save(s);
		break;
	case MU_OP_RELEASE:
		if (s->started)
			park(s);
		retry_in(s, 0);
		fprintf(stderr, "pkspelare: en annan app vill ha ljudet: avslutar (fortsätter pausad nästa gång)\n");
		s->quit = true;
		changed = false;
		break;
	case MU_OP_VOLUME:
		s->volume = (int)c.num;
		mu_player_volume(s->player, s->volume);
		break;
	case MU_OP_SUBSCRIBE:
		s->cl[i].sub = true;
		/* fallthrough */
	case MU_OP_STATE: {
		struct mu_now now = s->now;
		now.error = NULL; /* fel rapporteras bara när de händer */
		struct mu_state st;
		build(s, &st, &now);
		char *js = mu_state_json(&st);
		reply(s, i, js ? js : "err slut på minne");
		free(js);
		return;
	}
	}
	if (s->cl[i].fd >= 0)
		reply(s, i, "ok");
	if (changed) {
		push(s, &s->now);
		s->now.error = NULL;
	}
	set_ticking(s);
	set_idle(s);
}

static void client_readable(struct spelare *s, int i)
{
	int fd = s->cl[i].fd;
	ssize_t n = recv(fd, NULL, 0, MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT);
	if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
		drop(s, i);
		return;
	}
	if (n < 0)
		return;
	char *buf = n < MU_MSG_MAX ? malloc(n + 1) : NULL;
	if (!buf) {
		char dummy;
		recv(fd, &dummy, 1, MSG_DONTWAIT); /* paketet kastas */
		reply(s, i, n < MU_MSG_MAX ? "err slut på minne" : "err för långt");
		return;
	}
	n = recv(fd, buf, n, MSG_DONTWAIT);
	if (n <= 0) {
		free(buf);
		if (n == 0)
			drop(s, i);
		return;
	}
	buf[n] = 0;
	for (char *line = buf, *next; line && s->cl[i].fd >= 0; line = next) {
		next = strchr(line, '\n');
		if (next)
			*next++ = 0;
		if (*line)
			command(s, i, line);
	}
	free(buf);
}

/* En ansluten klient: från accept, eller ärvd (--fd). Bara samma användare. */
static void add_client(struct spelare *s, int fd)
{
	struct ucred cr;
	socklen_t len = sizeof(cr);
	/* root också: skalet säger 'release' när en app med ljud startas. */
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) || (cr.uid != getuid() && cr.uid != 0)) {
		close(fd);
		return;
	}
	for (int i = 0; i < CLIENTS; i++) {
		if (s->cl[i].fd < 0) {
			s->cl[i].fd = fd;
			s->cl[i].sub = false;
			return;
		}
	}
	static const char full[] = "err för många klienter";
	send(fd, full, strlen(full), MSG_NOSIGNAL | MSG_DONTWAIT);
	close(fd);
}

static void accept_client(struct spelare *s)
{
	int fd = accept4(s->lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (fd >= 0)
		add_client(s, fd);
}

/* ---- socketen ---- */

static int listen_on(struct spelare *s, const char *path)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(a.sun_path)) {
		fprintf(stderr, "pkspelare: för lång sökväg: %s\n", path);
		return -1;
	}
	strcpy(a.sun_path, path);
	s->lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (s->lfd < 0) {
		fprintf(stderr, "pkspelare: socket: %s\n", strerror(errno));
		return -1;
	}
	/* Finns socketen och någon svarar spelar en annan pkspelare redan; annars är den gammal. */
	int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof(a)) == 0) {
		close(probe);
		fprintf(stderr, "pkspelare: kör redan (%s)\n", path);
		return 1;
	}
	if (probe >= 0)
		close(probe);
	unlink(path);
	mode_t old = umask(077); /* socketen blir 0600 direkt */
	int r = bind(s->lfd, (struct sockaddr *)&a, sizeof(a));
	umask(old);
	if (r || chmod(path, 0600) || listen(s->lfd, 4)) {
		fprintf(stderr, "pkspelare: %s: %s\n", path, strerror(errno));
		return -1;
	}
	snprintf(s->sock, sizeof(s->sock), "%s", path);
	return 0;
}

/*
 * systemd-socketaktivering (sd_listen_fds utan libsystemd): LISTEN_PID är vi och LISTEN_FDS >= 1,
 * då är fd 3 socketen. Den äger systemd: den lyssnar redan, och tas inte bort när vi slutar, så
 * anslutningar under en omstart väntar i kön. 3 = aktiverad, -1 = inte, -2 = fel på fd 3.
 */
static int activated(void)
{
	const char *pid = getenv("LISTEN_PID"), *n = getenv("LISTEN_FDS");
	bool mine = pid && n && strtol(pid, NULL, 10) == (long)getpid() && atoi(n) >= 1;
	unsetenv("LISTEN_PID");
	unsetenv("LISTEN_FDS");
	unsetenv("LISTEN_FDNAMES");
	if (!mine)
		return -1;
	int type = 0, listening = 0;
	socklen_t len = sizeof(type);
	getsockopt(3, SOL_SOCKET, SO_TYPE, &type, &len);
	len = sizeof(listening);
	getsockopt(3, SOL_SOCKET, SO_ACCEPTCONN, &listening, &len);
	if (type != SOCK_SEQPACKET || !listening) {
		fprintf(stderr, "pkspelare: LISTEN_FDS: fd 3 är ingen lyssnande SOCK_SEQPACKET-socket\n");
		return -2;
	}
	fcntl(3, F_SETFD, FD_CLOEXEC);
	fcntl(3, F_SETFL, fcntl(3, F_GETFL) | O_NONBLOCK);
	return 3;
}

static void usage(void)
{
	fprintf(stderr, "användning: pkspelare [--socket SÖKVÄG ($XDG_RUNTIME_DIR/pkspelare, \"\" = ingen)]\n"
			"                 [--state FIL (~/.local/state/pkspelare.json, \"\" = ingen)]\n"
			"                 [--ao alsa|null] [--fd N (en redan ansluten klient) …]\n"
			"                 [--release-after SEK (%d, 0 = aldrig): mpv laddad utan att spela, avsluta]\n",
		RELEASE_AFTER_S);
}

int main(int argc, char **argv)
{
	const char *sock = NULL, *state = NULL, *ao = "alsa";
	int inherited[CLIENTS], ninh = 0, release_after = RELEASE_AFTER_S;
	static const struct option opts[] = {
		{ "socket", required_argument, NULL, 's' }, { "state", required_argument, NULL, 'S' },
		{ "ao", required_argument, NULL, 'a' },     { "fd", required_argument, NULL, 'F' },
		{ "release-after", required_argument, NULL, 'R' },
		{ "help", no_argument, NULL, 'h' },         { 0 },
	};
	for (int c; (c = getopt_long(argc, argv, "", opts, NULL)) != -1;) {
		switch (c) {
		case 's': sock = optarg; break;
		case 'S': state = optarg; break;
		case 'a': ao = optarg; break;
		case 'R':
			if (sscanf(optarg, "%d", &release_after) != 1 || release_after < 0) {
				usage();
				return 2;
			}
			break;
		case 'F':
			if (ninh == CLIENTS || sscanf(optarg, "%d", &inherited[ninh]) != 1 || inherited[ninh] < 3) {
				usage();
				return 2;
			}
			ninh++;
			break;
		default: usage(); return c == 'h' ? 0 : 2;
		}
	}
	static struct spelare s = { .index = -1, .volume = 100, .lfd = -1 };
	s.release_after = release_after;
	for (int i = 0; i < CLIENTS; i++)
		s.cl[i].fd = -1;
	s.now = (struct mu_now){ .pos = -1, .idle = true, .error_pos = -1 };

	int afd = activated();
	if (afd == -2)
		return 1;
	char path[sizeof(s.sock)];
	if (afd >= 0) {
		s.lfd = afd;
		sock = ""; /* systemd äger sökvägen */
	} else if (!sock) {
		if (mu_sock_path(path, sizeof(path))) {
			fprintf(stderr, "pkspelare: ingen katalog för socketen (XDG_RUNTIME_DIR)\n");
			return 1;
		}
		sock = path;
	}
	const char *home = getenv("HOME");
	if (!state && home && *home && asprintf(&s.statefile, "%s/.local/state/pkspelare.json", home) < 0)
		s.statefile = NULL;
	else if (state && *state)
		s.statefile = strdup(state);

	signal(SIGPIPE, SIG_IGN);
	sigset_t sigs;
	sigemptyset(&sigs);
	sigaddset(&sigs, SIGTERM);
	sigaddset(&sigs, SIGINT);
	sigaddset(&sigs, SIGHUP);
	sigprocmask(SIG_BLOCK, &sigs, NULL);
	s.sfd = signalfd(-1, &sigs, SFD_CLOEXEC | SFD_NONBLOCK);
	s.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	s.rfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	s.ifd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	s.player = mu_player_new(ao);
	if (s.sfd < 0 || s.tfd < 0 || s.rfd < 0 || s.ifd < 0 || !s.player) {
		fprintf(stderr, "pkspelare: kan inte starta\n");
		return 1;
	}
	int l = *sock ? listen_on(&s, sock) : 0;
	if (l)
		return l < 0 ? 1 : 0;
	for (int i = 0; i < ninh; i++) {
		fcntl(inherited[i], F_SETFD, FD_CLOEXEC);
		fcntl(inherited[i], F_SETFL, O_NONBLOCK);
		add_client(&s, inherited[i]);
	}
	restore(&s);

	struct pollfd fds[6 + CLIENTS];
	while (!s.quit) {
		int n = 0;
		fds[n++] = (struct pollfd){ .fd = s.lfd, .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = s.sfd, .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = s.tfd, .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = mu_player_fd(s.player), .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = s.rfd, .events = POLLIN };
		fds[n++] = (struct pollfd){ .fd = s.ifd, .events = POLLIN };
		for (int i = 0; i < CLIENTS; i++)
			fds[n++] = (struct pollfd){ .fd = s.cl[i].fd, .events = POLLIN };
		if (poll(fds, n, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (fds[1].revents & POLLIN)
			s.quit = true;
		if (fds[3].revents & POLLIN)
			player_events(&s);
		if (fds[2].revents & POLLIN) {
			uint64_t t;
			if (read(s.tfd, &t, sizeof(t)) > 0) {
				/* Ett par sekunder spelat efter ett ljudfel: ljudkortet är ledigt igen. */
				if (s.stall[0] && s.ticking && s.ticks >= 1)
					clear_stall(&s);
				if (s.ticking && (long)position(&s) != s.last_sec)
					push(&s, &s.now);
				if (++s.ticks % SAVE_EVERY_S == 0 && !radio(&s))
					save(&s);
			}
		}
		if (fds[4].revents & POLLIN) {
			uint64_t t;
			if (read(s.rfd, &t, sizeof(t)) > 0 && s.stall[0] && !s.started && s.index >= 0 &&
			    s.index < s.list.n) {
				fprintf(stderr, "pkspelare: försöker spela igen (%d av %d)\n", s.retries, AO_RETRIES);
				start(&s, s.index, s.at);
				push(&s, &s.now);
				s.now.error = NULL;
				set_ticking(&s);
				set_idle(&s);
			}
		}
		if (fds[5].revents & POLLIN) {
			uint64_t t;
			if (read(s.ifd, &t, sizeof(t)) > 0 && s.idle_armed && !s.started) {
				fprintf(stderr, "pkspelare: har inte spelat på %d s: avslutar, så att libmpv släpps\n",
					s.release_after);
				s.quit = true;
			}
		}
		for (int i = 0; i < CLIENTS; i++)
			if (fds[6 + i].fd >= 0 && s.cl[i].fd == fds[6 + i].fd && (fds[6 + i].revents & (POLLIN | POLLHUP | POLLERR)))
				client_readable(&s, i);
		if (fds[0].revents & POLLIN && !s.quit)
			accept_client(&s);
	}
	save(&s);
	for (int i = 0; i < CLIENTS; i++)
		if (s.cl[i].fd >= 0)
			close(s.cl[i].fd);
	if (s.lfd >= 0)
		close(s.lfd);
	if (*s.sock)
		unlink(s.sock);
	mu_player_free(s.player);
	mu_playlist_clear(&s.list);
	free(s.media_title);
	free(s.artist);
	free(s.statefile);
	return 0;
}
