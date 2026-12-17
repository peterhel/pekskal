/*
 * pkpush: UnifiedPush-distributören i pekskal. En process, en nätanslutning (ntfy, stream.h) för
 * alla appar; appar registrerar sig och lyssnar över /run/pkpush.sock (srv.h). En app som inte
 * lyssnar väcks via skalet (wake.h).
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "conf.h"
#include "srv.h"
#include "state.h"
#include "stream.h"
#include "wake.h"

static uint64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

/* Tid i viloläge hittills: BOOTTIME räknar den, MONOTONIC inte. */
static int64_t slept_us(void)
{
	struct timespec b, m;
	clock_gettime(CLOCK_BOOTTIME, &b);
	clock_gettime(CLOCK_MONOTONIC, &m);
	return ((int64_t)b.tv_sec - m.tv_sec) * 1000000 + (b.tv_nsec - m.tv_nsec) / 1000;
}

/*
 * Väckning ur s2idle: poll:s tid står still under viloläget, och TCP-förbindelsen är troligen död
 * (NAT, wifi som kopplats ned). En timerfd med TFD_TIMER_CANCEL_ON_SET blir läsbar (ECANCELED)
 * när kärnan säger att klockan hoppat, vilket den också gör vid resume; ingen kostnad annars.
 * -1 om det inte går (då märks det vid keepalive-tiden).
 */
static int resume_fd(void)
{
	int fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
	struct itimerspec it = { .it_value = { .tv_sec = INT32_MAX } };
	if (fd >= 0 && timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, NULL)) {
		close(fd);
		fd = -1;
	}
	return fd;
}

struct pkpush {
	struct pp_conf conf;
	struct pp_state st;
	struct pp_srv srv;
	struct pp_stream stream;
};

static void on_msg(void *data, const char *topic, int prio, const char *body, size_t len)
{
	struct pkpush *p = data;
	pp_srv_message(&p->srv, topic, prio, body, len, now_us());
}

static int on_wake(void *data, const char *app, bool high)
{
	struct pkpush *p = data;
	return pp_wake_send(p->conf.wake_sock, app, high, stderr);
}

static void on_topics(void *data)
{
	pp_stream_topics(data);
}

static const char *on_state(void *data)
{
	return pp_stream_state(data);
}

/* systemd-socketaktivering (som pkspelare): fd 3, LISTEN_PID är vi. 3, -1 = inte, -2 = fel. */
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
		fprintf(stderr, "pkpush: LISTEN_FDS: fd 3 är ingen lyssnande SOCK_SEQPACKET-socket\n");
		return -2;
	}
	fcntl(3, F_SETFD, FD_CLOEXEC);
	fcntl(3, F_SETFL, fcntl(3, F_GETFL) | O_NONBLOCK);
	return 3;
}

/* Egen socket (utan systemd): en gammal tas bort, den nya är 0600. */
static int listen_on(const char *path)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(a.sun_path)) {
		fprintf(stderr, "pkpush: %s: för lång sökväg\n", path);
		return -1;
	}
	strcpy(a.sun_path, path);
	unlink(path);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	mode_t old = umask(0077);
	int r = fd < 0 ? -1 : bind(fd, (struct sockaddr *)&a, sizeof(a));
	umask(old);
	if (r || listen(fd, 8)) {
		fprintf(stderr, "pkpush: %s: %s\n", path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return -1;
	}
	return fd;
}

static void usage(void)
{
	fprintf(stderr, "användning: pkpush [--conf FIL (~/" PP_CONF_FILE ")] [--state FIL (~/" PP_STATE_FILE ")]\n"
			"              [--socket SÖKVÄG (om inte socketaktiverad; $XDG_RUNTIME_DIR/pkpush)]\n"
			"              [--fd N (en redan ansluten klient) …]\n");
}

int main(int argc, char **argv)
{
	const char *conf = NULL, *state = NULL, *sock = NULL;
	int inherited[PP_CLIENTS], ninh = 0;
	static const struct option opts[] = {
		{ "conf", required_argument, NULL, 'c' }, { "state", required_argument, NULL, 's' },
		{ "socket", required_argument, NULL, 'S' }, { "fd", required_argument, NULL, 'F' },
		{ "help", no_argument, NULL, 'h' },       { 0 },
	};
	for (int c; (c = getopt_long(argc, argv, "", opts, NULL)) != -1;) {
		switch (c) {
		case 'c': conf = optarg; break;
		case 's': state = optarg; break;
		case 'S': sock = optarg; break;
		case 'F':
			if (ninh == PP_CLIENTS || sscanf(optarg, "%d", &inherited[ninh]) != 1 || inherited[ninh] < 3) {
				usage();
				return 2;
			}
			ninh++;
			break;
		default: usage(); return c == 'h' ? 0 : 2;
		}
	}
	setvbuf(stderr, NULL, _IOLBF, 0);
	const char *home = getenv("HOME");
	struct passwd *pw = home ? NULL : getpwuid(getuid());
	if (!home)
		home = pw ? pw->pw_dir : "/";
	char conf_path[512], state_path[512], dir[512];
	if (!conf) {
		snprintf(conf_path, sizeof(conf_path), "%s/" PP_CONF_FILE, home);
		conf = conf_path;
	}
	if (!state) {
		snprintf(dir, sizeof(dir), "%s/.local", home);
		mkdir(dir, 0700);
		snprintf(dir, sizeof(dir), "%s/.local/state", home);
		mkdir(dir, 0700);
		snprintf(state_path, sizeof(state_path), "%s/" PP_STATE_FILE, home);
		state = state_path;
	}

	static struct pkpush p;
	pp_conf_load(&p.conf, conf, home, stderr);
	if (!p.conf.server[0])
		fprintf(stderr, "pkpush: ingen server i %s: ingen ström, register går inte\n", conf);
	pp_state_load(&p.st, state, stderr);
	pp_srv_init(&p.srv, &p.st, p.conf.server, stderr);
	if (pp_stream_init(&p.stream, &p.conf, &p.st, on_msg, &p, stderr))
		return 1;
	p.srv.wake = on_wake;
	p.srv.wake_data = &p;
	p.srv.topics = on_topics;
	p.srv.topics_data = &p.stream;
	p.srv.stream_state = on_state;
	p.srv.stream_data = &p.stream;

	int lfd = activated();
	if (lfd == -2)
		return 1;
	char def[256];
	if (lfd < 0 && !sock) {
		const char *rt = getenv("XDG_RUNTIME_DIR");
		snprintf(def, sizeof(def), "%s/pkpush", rt ? rt : "/tmp");
		sock = def;
	}
	if (lfd < 0 && *sock && (lfd = listen_on(sock)) < 0)
		return 1;
	for (int i = 0; i < ninh; i++) {
		fcntl(inherited[i], F_SETFD, FD_CLOEXEC);
		pp_srv_add(&p.srv, inherited[i]);
	}

	sigset_t sigs;
	sigemptyset(&sigs);
	sigaddset(&sigs, SIGTERM);
	sigaddset(&sigs, SIGINT);
	sigprocmask(SIG_BLOCK, &sigs, NULL);
	signal(SIGPIPE, SIG_IGN);
	int sfd = signalfd(-1, &sigs, SFD_CLOEXEC | SFD_NONBLOCK);
	int rfd = resume_fd();
	int64_t slept = slept_us();
	fprintf(stderr, "pkpush: %d appar registrerade, server %s\n", p.st.n, p.conf.server[0] ? "satt" : "saknas");

	for (bool quit = false; !quit;) {
		struct curl_waitfd w[PP_CLIENTS + 3];
		unsigned n = 0;
		if (sfd >= 0)
			w[n++] = (struct curl_waitfd){ .fd = sfd, .events = CURL_WAIT_POLLIN };
		if (lfd >= 0)
			w[n++] = (struct curl_waitfd){ .fd = lfd, .events = CURL_WAIT_POLLIN };
		if (rfd >= 0)
			w[n++] = (struct curl_waitfd){ .fd = rfd, .events = CURL_WAIT_POLLIN };
		for (int i = 0; i < PP_CLIENTS; i++)
			if (p.srv.cl[i].fd >= 0)
				w[n++] = (struct curl_waitfd){ .fd = p.srv.cl[i].fd, .events = CURL_WAIT_POLLIN };
		int t = pp_stream_timeout_ms(&p.stream, now_us());
		pp_stream_poll(&p.stream, w, n, t < 0 ? 3600 * 1000 : t);
		uint64_t now = now_us();
		for (unsigned i = 0; i < n; i++) {
			if (!w[i].revents)
				continue;
			if (w[i].fd == sfd) {
				quit = true;
			} else if (w[i].fd == rfd) {
				/* Klockan hoppade (eller resume): sätt om timern; har vi sovit, koppla upp igen. */
				close(rfd);
				rfd = resume_fd();
				int64_t z = slept_us();
				if (z - slept > 1000000) {
					fprintf(stderr, "pkpush: vaken efter %.0f s viloläge, strömmen kopplas upp igen\n",
						(z - slept) / 1e6);
					pp_stream_topics(&p.stream);
				}
				slept = z;
			} else if (w[i].fd == lfd) {
				for (int c; (c = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0;)
					pp_srv_add(&p.srv, c);
			} else {
				pp_srv_ready(&p.srv, w[i].fd, now);
			}
		}
		pp_stream_step(&p.stream, now);
	}
	fprintf(stderr, "pkpush: avslutar\n");
	pp_srv_finish(&p.srv);
	pp_stream_finish(&p.stream);
	if (lfd >= 0 && sock && *sock && lfd != 3)
		unlink(sock);
	return 0;
}
