#include "chime.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "audio.h"
#include "wl_launch.h"

#define ATTACK_MS 5 /* upp till full nivå */
#define FADE_MS 15  /* ned till noll i slutet av varje ton */
#define TAU_MS 90.0 /* tonens avklingning */
#define TONE1_MS 120

static int read_line(const char *path, char *out, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n = fd < 0 ? -1 : read(fd, out, size - 1);
	if (fd >= 0)
		close(fd);
	if (n < 0)
		return -1;
	out[n] = 0;
	out[strcspn(out, "\n")] = 0;
	return 0;
}

/* En ton i out: sinus från fas 0, upp på ATTACK_MS, avklingning, ned till 0 på FADE_MS. */
static void tone(int16_t *out, size_t n, double hz)
{
	size_t attack = PK_CHIME_RATE * ATTACK_MS / 1000, fade = PK_CHIME_RATE * FADE_MS / 1000;
	for (size_t i = 0; i < n; i++) {
		double t = (double)i / PK_CHIME_RATE, env = exp(-t * 1000.0 / TAU_MS);
		if (i < attack)
			env *= (double)i / attack;
		if (n - i < fade)
			env *= (double)(n - i - 1) / fade;
		out[i] = (int16_t)lrint(32767.0 * PK_CHIME_LEVEL * env * sin(2 * M_PI * hz * t));
	}
}

size_t pk_chime_gen(int16_t *out, size_t max)
{
	size_t n = max < PK_CHIME_SAMPLES ? max : PK_CHIME_SAMPLES;
	size_t n1 = PK_CHIME_RATE * TONE1_MS / 1000;
	if (n1 > n)
		n1 = n;
	tone(out, n1, PK_CHIME_HZ1);
	tone(out + n1, n - n1, PK_CHIME_HZ2);
	return n;
}

int pk_chime_memfd(void)
{
	int16_t *buf = malloc(PK_CHIME_SAMPLES * sizeof(*buf));
	int fd = buf ? memfd_create("notisljud", MFD_CLOEXEC) : -1;
	size_t bytes = buf ? pk_chime_gen(buf, PK_CHIME_SAMPLES) * sizeof(*buf) : 0;
	if (fd >= 0 && (write(fd, buf, bytes) != (ssize_t)bytes || lseek(fd, 0, SEEK_SET))) {
		close(fd);
		fd = -1;
	}
	free(buf);
	return fd;
}

bool pk_chime_in_call(const char *pattern)
{
	glob_t g;
	if (!pattern[0] || glob(pattern, 0, NULL, &g))
		return false;
	bool busy = false;
	for (size_t i = 0; i < g.gl_pathc && !busy; i++) {
		char text[512];
		unsigned long hw;
		int fd = open(g.gl_pathv[i], O_RDONLY | O_CLOEXEC);
		ssize_t n = fd < 0 ? -1 : read(fd, text, sizeof(text) - 1);
		if (fd >= 0)
			close(fd);
		if (n < 0)
			continue;
		text[n] = 0;
		busy = pk_audio_parse_status(text, &hw) != PK_PCM_CLOSED;
	}
	globfree(&g);
	return busy;
}

/* I barnet: skriv orsaken och avbryt (rakt på fd 2, som wl_launch). */
static void die(const char *what)
{
	dprintf(STDERR_FILENO, "pekskal: notisljudet: %s: %s\n", what, strerror(errno));
	_exit(127);
}

pid_t pk_chime_spawn_default(void *data, int fd)
{
	fflush(NULL);
	pid_t pid = fork();
	if (pid)
		return pid < 0 ? -1 : pid;
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	static const int sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGCHLD, SIGPIPE, SIGALRM };
	for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
		signal(sigs[i], SIG_DFL);
	if (dup2(fd, STDIN_FILENO) < 0)
		die("dup2");
	if (close_range(3, ~0U, 0)) {
		for (int i = 3; i < 1024; i++)
			close(i);
	}
	const char *why = pk_launch_drop(data);
	if (why)
		die(why);
	if (geteuid() == 0 && data)
		die("vägrar spela som root");
	/* Med pipewire/pulse bakom default behövs användarens runtime-katalog. */
	char run[64];
	snprintf(run, sizeof(run), "/run/user/%u", (unsigned)geteuid());
	if (!access(run, X_OK))
		setenv("XDG_RUNTIME_DIR", run, 1);
	alarm(PK_CHIME_MAX_S); /* gäller även efter exec */
	char rate[16];
	snprintf(rate, sizeof(rate), "%d", PK_CHIME_RATE);
	char *argv[] = { "aplay", "-q", "-t", "raw", "-f", "S16_LE", "-c", "1", "-r", rate, "-", NULL };
	execv(PK_CHIME_APLAY, argv);
	execvp("aplay", argv);
	die("aplay");
	return -1;
}

void pk_chime_init(struct pk_chime *c, const char *path, FILE *log)
{
	*c = (struct pk_chime){ .on = true, .spawn = pk_chime_spawn_default, .log = log };
	char v[16];
	if (path && snprintf(c->path, sizeof(c->path), "%s", path) < (int)sizeof(c->path) &&
	    !read_line(path, v, sizeof(v)))
		c->on = strcmp(v, "off") != 0;
	if (log)
		fprintf(log, "pekskal: notisljud %s\n", c->on ? "på" : "av");
}

int pk_chime_set(struct pk_chime *c, bool on)
{
	c->on = on;
	if (c->log)
		fprintf(c->log, "pekskal: notisljud %s\n", on ? "på" : "av");
	if (!c->path[0])
		return 0;
	int fd = open(c->path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	const char *text = on ? "on\n" : "off\n";
	ssize_t n = fd < 0 ? -1 : write(fd, text, strlen(text));
	if (fd >= 0 && close(fd))
		n = -1;
	if (n == (ssize_t)strlen(text))
		return 0;
	if (c->log)
		fprintf(c->log, "pekskal: %s: %s, notisljudet sparas inte\n", c->path, strerror(errno));
	return -1;
}

void pk_chime_set_card(struct pk_chime *c, const char *dir)
{
	if (!dir || snprintf(c->capture, sizeof(c->capture), "%s/pcm*c/sub*/status", dir) >= (int)sizeof(c->capture))
		c->capture[0] = 0;
}

enum pk_chime_result pk_chime_play(struct pk_chime *c, uint64_t now_us)
{
	enum pk_chime_result r;
	if (!c->on)
		r = PK_CHIME_OFF;
	else if (c->last && now_us - c->last < PK_CHIME_GAP_MS * 1000ULL)
		r = PK_CHIME_SOON;
	else if (c->child)
		r = PK_CHIME_PLAYING;
	else if (pk_chime_in_call(c->capture))
		r = PK_CHIME_CALL;
	else
		r = PK_CHIME_PLAYED;
	if (r == PK_CHIME_PLAYED) {
		c->last = now_us;
		int fd = pk_chime_memfd();
		pid_t pid = fd < 0 ? -1 : c->spawn(c->spawn_data, fd);
		if (fd >= 0)
			close(fd);
		if (pid < 0)
			r = PK_CHIME_FAILED;
		else
			c->child = pid;
	}
	static const char *const what[] = { "spelas", "av", "nyss spelad", "spelar redan", "samtal pågår",
					    "gick inte att starta" };
	if (c->log)
		fprintf(c->log, "pekskal: notisljud: %s\n", what[r]);
	return r;
}

bool pk_chime_child(struct pk_chime *c, pid_t pid, int status)
{
	if (!c->child || pid != c->child)
		return false;
	c->child = 0;
	if (c->log && WIFEXITED(status) && WEXITSTATUS(status))
		fprintf(c->log, "pekskal: notisljud: aplay slutade med status %d\n", WEXITSTATUS(status));
	else if (c->log && WIFSIGNALED(status))
		fprintf(c->log, "pekskal: notisljud: aplay dog av signal %d\n", WTERMSIG(status));
	return true;
}
