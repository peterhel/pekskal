#include "audio.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MS 1000ULL

static const char *const step_names[] = { "vila", "release", "SIGTERM", "SIGKILL", "modprobe -r", "unbind",
					  "bind", "modprobe", "kortet", "alsactl restore" };

void pk_audio_init(struct pk_audio *a, const struct pk_audio_ops *ops, void *data, FILE *log)
{
	memset(a, 0, sizeof(*a));
	a->ops = ops;
	a->data = data;
	a->log = log;
	a->ifd = -1;
	snprintf(a->module, sizeof(a->module), "%s", PK_AUDIO_MODULE);
}

void pk_audio_finish(struct pk_audio *a)
{
	if (a->ifd >= 0)
		close(a->ifd);
	a->ifd = -1;
}

void pk_audio_set_card(struct pk_audio *a, const char *dir, uint64_t now_us)
{
	a->npcm = 0;
	a->glob[0] = 0;
	if (dir && snprintf(a->glob, sizeof(a->glob), "%s/pcm*p/sub*/status", dir) >= (int)sizeof(a->glob))
		a->glob[0] = 0;
	/* Det som redan spelar (skalet startades om under musik) har inte öppnats nu: läs direkt. */
	a->active = a->glob[0];
	a->next_read = now_us;
}

int pk_audio_watch(struct pk_audio *a, const char *dir)
{
	snprintf(a->snd_dir, sizeof(a->snd_dir), "%s", dir);
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0 || inotify_add_watch(fd, dir, IN_OPEN) < 0) {
		if (a->log)
			fprintf(a->log, "pekskal: inotify på %s: %s, ljudet läses var %d ms\n", dir, strerror(errno),
				PK_AUDIO_IDLE_MS);
		if (fd >= 0)
			close(fd);
		return -1;
	}
	a->watching = true;
	return a->ifd = fd;
}

/* Lägg tillbaka bevakningen om katalogen försvunnit och finns igen. true = den bevakas. */
static bool rewatch(struct pk_audio *a)
{
	if (a->ifd < 0 || a->watching)
		return a->watching;
	a->watching = inotify_add_watch(a->ifd, a->snd_dir, IN_OPEN) >= 0;
	if (a->watching && a->log)
		fprintf(a->log, "pekskal: ljudet: %s bevakas igen\n", a->snd_dir);
	return a->watching;
}

void pk_audio_inotify(struct pk_audio *a, uint64_t now_us)
{
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	while ((n = read(a->ifd, buf, sizeof(buf))) > 0) {
		for (char *p = buf; p < buf + n;) {
			const struct inotify_event *ev = (const struct inotify_event *)p;
			size_t len = ev->len ? strlen(ev->name) : 0;
			if (ev->mask & (IN_IGNORED | IN_Q_OVERFLOW)) {
				/* Katalogen borta (kortet laddas ur) eller händelser tappade: läs allt nu. */
				if (ev->mask & IN_IGNORED) {
					a->watching = false;
					rewatch(a);
				}
				a->active = a->glob[0];
				a->next_read = now_us;
			}
			/* pcmC0D0p: uppspelning; pcmC0D0c (inspelning) och controlC0 väcker inget. */
			if (len > 4 && !strncmp(ev->name, "pcm", 3) && ev->name[len - 1] == 'p') {
				if (a->mixer_retry)
					a->mixer_retry = now_us; /* kortet kan vara tillbaka: mixern nu */
				if (!a->active) {
					a->active = true;
					a->next_read = now_us + PK_AUDIO_POLL_MS * MS;
				}
			}
			p += sizeof(*ev) + ev->len;
		}
	}
}

enum pk_audio_pcm_state pk_audio_parse_status(const char *text, unsigned long *hw)
{
	*hw = 0;
	if (!strncmp(text, "closed", 6))
		return PK_PCM_CLOSED;
	enum pk_audio_pcm_state st = PK_PCM_OPEN;
	for (const char *l = text; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
		char word[32];
		if (sscanf(l, "state: %31s", word) == 1 && !strcmp(word, "RUNNING"))
			st = PK_PCM_RUNNING;
		else
			sscanf(l, " hw_ptr : %lu", hw);
	}
	return st;
}

static enum pk_audio_pcm_state read_status(const char *path, unsigned long *hw)
{
	char buf[1024];
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof(buf) - 1);
	if (fd >= 0)
		close(fd);
	*hw = 0;
	if (n <= 0)
		return PK_PCM_CLOSED;
	buf[n] = 0;
	return pk_audio_parse_status(buf, hw);
}

/* Något spelar (hw_ptr rör sig): den senaste omstarten hjälpte, räkningen börjar om. */
static void playing(struct pk_audio *a)
{
	if ((a->fails || a->auto_off) && a->log)
		fprintf(a->log, "pekskal: ljudet spelar igen, automatisk omstart på igen\n");
	a->fails = 0;
	a->auto_off = a->unproven = false;
	a->auto_after = 0;
}

/* En omstart hjälpte inte: backoff, eller ingen automatik efter PK_AUDIO_AUTO_MAX i rad. */
static void failure(struct pk_audio *a, uint64_t now_us)
{
	a->unproven = false;
	if (++a->fails >= PK_AUDIO_AUTO_MAX) {
		a->auto_off = true;
		if (a->log)
			fprintf(a->log, "pekskal: ljudet: %d misslyckade omstarter i rad, ingen automatisk omstart förrän "
					"något spelat eller restart-audio\n", a->fails);
		return;
	}
	int ms = a->fails == 1 ? PK_AUDIO_BACKOFF1_MS : PK_AUDIO_BACKOFF2_MS;
	a->auto_after = now_us + ms * MS;
	if (a->log)
		fprintf(a->log, "pekskal: ljudet: omstarten hjälpte inte (%d i rad), nästa automatiska tidigast om %d s\n",
			a->fails, ms / 1000);
}

/* verbose: pcm:ens hw_params (filen bredvid status) på en rad. false om de inte är satta än. */
static bool log_params(struct pk_audio *a, const char *status)
{
	char path[PK_AUDIO_PATH_MAX + 16], buf[512];
	const char *slash = strrchr(status, '/');
	int dir = slash ? (int)(slash - status) : 0;
	snprintf(path, sizeof(path), "%.*s/hw_params", dir, status);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof(buf) - 1);
	if (fd >= 0)
		close(fd);
	if (n <= 0)
		return false;
	buf[n] = 0;
	if (!strncmp(buf, "closed", 6))
		return false;
	while (n > 0 && buf[n - 1] == '\n')
		buf[--n] = 0;
	for (char *c = buf; *c; c++)
		if (*c == '\n')
			*c = ',';
	if (a->log)
		fprintf(a->log, "pekskal: ljudet: %.*s: %s\n", dir, status, buf);
	return true;
}

/* Läs alla status-filer. Den som stått RUNNING med samma hw_ptr för länge, annars -1. */
static int read_all(struct pk_audio *a, uint64_t now_us)
{
	glob_t g;
	struct pk_audio_pcm pcm[PK_AUDIO_PCMS];
	int n = 0, hung = -1;
	bool any = false;
	if (glob(a->glob, 0, NULL, &g) == 0) {
		for (size_t i = 0; i < g.gl_pathc && n < PK_AUDIO_PCMS; i++) {
			struct pk_audio_pcm *p = &pcm[n++];
			snprintf(p->path, sizeof(p->path), "%s", g.gl_pathv[i]);
			p->state = read_status(p->path, &p->hw);
			p->since = now_us;
			p->params = false;
			for (int j = 0; j < a->npcm; j++) {
				if (!strcmp(a->pcm[j].path, p->path) && p->state != PK_PCM_CLOSED)
					p->params = a->pcm[j].params;
				if (strcmp(a->pcm[j].path, p->path) || a->pcm[j].state != PK_PCM_RUNNING ||
				    p->state != PK_PCM_RUNNING)
					continue;
				if (a->pcm[j].hw == p->hw)
					p->since = a->pcm[j].since;
				else
					playing(a);
			}
			any |= p->state != PK_PCM_CLOSED;
			if (a->verbose && p->state != PK_PCM_CLOSED && !p->params)
				p->params = log_params(a, p->path);
			if (p->state == PK_PCM_RUNNING && now_us - p->since > PK_AUDIO_HANG_MS * MS && hung < 0)
				hung = n - 1;
		}
		globfree(&g);
	}
	memcpy(a->pcm, pcm, n * sizeof(pcm[0]));
	a->npcm = n;
	a->active = any;
	return hung;
}

static void step(struct pk_audio *a, enum pk_audio_step s, uint64_t now_us);

/* Skanna efter hållare (en gång per steg). Antalet. */
static int scan(struct pk_audio *a)
{
	int n = a->ops->holders(a->data, a->held, PK_AUDIO_HELD);
	a->nheld = n < 0 ? 0 : n > PK_AUDIO_HELD ? PK_AUDIO_HELD : n;
	return a->nheld;
}

/* Behåll bara de kända hållare som lever. Antalet. */
static int alive(struct pk_audio *a)
{
	int n = 0;
	for (int i = 0; i < a->nheld; i++)
		if (a->ops->alive(a->data, a->held[i].pid))
			a->held[n++] = a->held[i];
	return a->nheld = n;
}

static uint64_t soon(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

/* Barnet pid för steget s är startat; gick det inte (pid ≤ 0) tas nästa steg direkt. */
static void started(struct pk_audio *a, enum pk_audio_step s, pid_t pid, const char *what, uint64_t now_us)
{
	a->child = pid > 0 ? pid : 0;
	if (a->child)
		return;
	a->failed++;
	if (a->log)
		fprintf(a->log, "pekskal: ljudet: %s gick inte att starta\n", what);
	step(a, s + 1, now_us);
}

static void begin(struct pk_audio *a, enum pk_audio_step s, uint64_t now_us)
{
	a->step = s;
	a->step_end = now_us + PK_AUDIO_EXEC_MS * MS;
	a->wake = a->step_end;
	if (a->log)
		fprintf(a->log, "pekskal: ljudet: %s\n", step_names[s]);
}

static void spawn(struct pk_audio *a, enum pk_audio_step s, char *const argv[], uint64_t now_us)
{
	begin(a, s, now_us);
	started(a, s, a->ops->spawn(a->data, argv), argv[0], now_us);
}

/* SST: ljudprocessorns enhet till drivrutinens file (unbind eller bind). */
static void sysfs_write(struct pk_audio *a, enum pk_audio_step s, const char *file, uint64_t now_us)
{
	char path[PK_AUDIO_PATH_MAX + 16];
	snprintf(path, sizeof(path), "%s/%s", a->dsp_drv, file);
	begin(a, s, now_us);
	started(a, s, a->ops->write(a->data, path, a->dsp_dev), path, now_us);
}

/* Verktyget på sin vanliga plats, annars bara namnet (söks i PATH). */
static char *tool(const char *path)
{
	return (char *)(access(path, X_OK) ? strrchr(path, '/') + 1 : path);
}

/* Gå till steget s (det förra är klart eller gav upp). */
static void step(struct pk_audio *a, enum pk_audio_step s, uint64_t now_us)
{
	char *const rmmod[] = { tool(PK_AUDIO_MODPROBE_PATH), "-r", a->module, NULL };
	char *const modprobe[] = { tool(PK_AUDIO_MODPROBE_PATH), a->module, NULL };
	char *const restore[] = { tool(PK_AUDIO_ALSACTL_PATH), "restore", NULL };
	a->step = s;
	a->wake = now_us + PK_AUDIO_STEP_MS * MS;
	switch (s) {
	case PK_AUDIO_TERM:
	case PK_AUDIO_KILL: {
		int sig = s == PK_AUDIO_TERM ? SIGTERM : SIGKILL;
		/* De som fick SIGTERM och lever får SIGKILL även om skanningen inte tar med dem längre
		 * (appens första process dog av SIGTERM, skalet glömde appen och dess session). */
		struct pk_audio_holder term[PK_AUDIO_HELD];
		int nterm = s == PK_AUDIO_KILL ? alive(a) : 0;
		memcpy(term, a->held, nterm * sizeof(term[0]));
		int n = scan(a);
		for (int i = 0; i < nterm && n < PK_AUDIO_HELD; i++) {
			bool known = false;
			for (int j = 0; j < n; j++)
				known |= a->held[j].pid == term[i].pid;
			if (known)
				continue;
			a->held[n++] = term[i];
			if (a->log)
				fprintf(a->log, "pekskal: ljudet: pid %d lever efter SIGTERM, får SIGKILL\n", (int)term[i].pid);
		}
		a->nheld = n;
		if (!n) {
			step(a, PK_AUDIO_RMMOD, now_us);
			return;
		}
		for (int i = 0; i < n; i++)
			a->ops->signal(a->data, &a->held[i], sig);
		if (a->log)
			fprintf(a->log, "pekskal: ljudet: %s till %d som håller ljudkortet\n", step_names[s], n);
		a->step_end = now_us + (s == PK_AUDIO_TERM ? PK_AUDIO_TERM_MS : PK_AUDIO_KILL_MS) * MS;
		return;
	}
	/* SOF: modulen. SST: maskindrivrutinen (om den syns) runt unbind och bind av ljudprocessorn. */
	case PK_AUDIO_RMMOD:
	case PK_AUDIO_MODPROBE:
		if (!a->module[0])
			step(a, s + 1, now_us);
		else
			spawn(a, s, s == PK_AUDIO_RMMOD ? rmmod : modprobe, now_us);
		return;
	case PK_AUDIO_UNBIND:
	case PK_AUDIO_BIND:
		if (!a->dsp_dev[0] || !a->dsp_drv[0])
			step(a, PK_AUDIO_MODPROBE, now_us);
		else
			sysfs_write(a, s, s == PK_AUDIO_UNBIND ? "unbind" : "bind", now_us);
		return;
	case PK_AUDIO_CARD:
		a->step_end = now_us + PK_AUDIO_CARD_MS * MS;
		a->wake = now_us + PK_AUDIO_CARD_STEP_MS * MS;
		if (a->ops->card_ready(a->data))
			step(a, PK_AUDIO_RESTORE, now_us);
		return;
	case PK_AUDIO_RESTORE: spawn(a, s, restore, now_us); return;
	default:
		/* Efter alsactl restore: mixern igen, och vakten börjar om från noll. */
		a->step = PK_AUDIO_IDLE;
		a->mixer_retry = 0;
		if (!a->ops->mixer_open(a->data)) {
			a->failed++;
			a->mixer_retry = now_us + PK_AUDIO_MIXER_RETRY_MS * MS;
			if (a->log)
				fprintf(a->log, "pekskal: ljudet: mixern gick inte att öppna, försöker igen om %d s\n",
					PK_AUDIO_MIXER_RETRY_MS / 1000);
		}
		a->npcm = 0;
		a->active = a->glob[0];
		a->next_read = now_us + PK_AUDIO_POLL_MS * MS;
		if (a->log)
			fprintf(a->log, "pekskal: ljudet omstartat%s\n", a->failed ? " (med fel, se ovan)" : "");
		if (a->failed)
			failure(a, now_us);
		else
			a->unproven = true;
		return;
	}
}

int pk_audio_restart(struct pk_audio *a, uint64_t now_us)
{
	if (a->step != PK_AUDIO_IDLE)
		return -1;
	if (a->log)
		fprintf(a->log, "pekskal: startar om ljudet%s\n", a->in_hung ? "" : " (för hand)");
	if (!a->in_hung) {
		/* För hand: räkningen börjar om, och automatiken är på igen. */
		a->fails = 0;
		a->auto_off = false;
		a->auto_after = 0;
	}
	a->failed = 0;
	a->ops->mixer_close(a->data);
	a->ops->release(a->data);
	scan(a);
	a->step = PK_AUDIO_RELEASE;
	a->step_end = now_us + PK_AUDIO_RELEASE_MS * MS;
	a->wake = now_us + PK_AUDIO_STEP_MS * MS;
	return 0;
}

bool pk_audio_busy(const struct pk_audio *a)
{
	return a->step != PK_AUDIO_IDLE;
}

bool pk_audio_child(struct pk_audio *a, pid_t pid, int status, uint64_t now_us)
{
	if (!a->child || pid != a->child)
		return false;
	a->child = 0;
	if (!WIFEXITED(status) || WEXITSTATUS(status)) {
		a->failed++;
		if (a->log)
			fprintf(a->log, "pekskal: ljudet: %s gick fel (%s %d)\n", step_names[a->step],
				WIFEXITED(status) ? "status" : "signal", WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
	}
	step(a, a->step + 1, now_us);
	return true;
}

bool pk_audio_playing(const struct pk_audio *a)
{
	for (int i = 0; i < a->npcm; i++)
		if (a->pcm[i].state == PK_PCM_RUNNING)
			return true;
	return false;
}

uint64_t pk_audio_deadline(const struct pk_audio *a)
{
	if (a->step != PK_AUDIO_IDLE)
		return a->wake;
	uint64_t r = a->glob[0] && (a->active || !a->watching) ? a->next_read : 0;
	return !r || (a->mixer_retry && a->mixer_retry < r) ? a->mixer_retry : r;
}

void pk_audio_tick(struct pk_audio *a, uint64_t now_us)
{
	switch (a->step) {
	case PK_AUDIO_IDLE:
		if (a->mixer_retry && now_us >= a->mixer_retry) {
			bool ok = a->ops->mixer_open(a->data);
			a->mixer_retry = ok ? 0 : now_us + PK_AUDIO_MIXER_RETRY_MS * MS;
			if (a->log)
				fprintf(a->log, "pekskal: ljudet: mixern %s\n", ok ? "öppen igen" : "går fortfarande inte att öppna");
		}
		if (!a->glob[0] || now_us < a->next_read || (!a->active && rewatch(a)))
			return;
		int h = read_all(a, now_us);
		/* Var sekund bara medan något spelar: en öppen pcm som inte spelar (pausad) väcker skalet
		 * mer sällan, också med skärmen av. */
		a->next_read = now_us + (pk_audio_playing(a) ? PK_AUDIO_POLL_MS : PK_AUDIO_IDLE_MS) * MS;
		if (h < 0)
			return;
		struct pk_audio_pcm p = a->pcm[h];
		a->npcm = 0; /* inte samma häng igen direkt om omstarten inte blir av */
		if (a->unproven)
			failure(a, now_us); /* hängt igen utan att något spelat sedan omstarten */
		if (a->auto_off || now_us < a->auto_after)
			return;
		bool first = !a->fails;
		if (a->log && first)
			fprintf(a->log, "pekskal: ljudet har hängt sig: %s RUNNING, hw_ptr %lu stilla i %llu ms\n", p.path,
				p.hw, (unsigned long long)((now_us - p.since) / MS));
		else if (a->log)
			fprintf(a->log, "pekskal: ljudet har hängt sig igen, försök %d\n", a->fails + 1);
		a->in_hung = true;
		a->ops->hung(a->data, now_us, first);
		a->in_hung = false;
		return;
	case PK_AUDIO_RELEASE:
	case PK_AUDIO_TERM:
	case PK_AUDIO_KILL:
		if (now_us < a->wake)
			return;
		if (!alive(a)) {
			step(a, PK_AUDIO_RMMOD, now_us);
		} else if (now_us >= a->step_end) {
			if (a->step == PK_AUDIO_KILL) {
				a->failed++;
				if (a->log)
					fprintf(a->log, "pekskal: ljudet: kortet hålls fortfarande, modprobe -r ändå\n");
				step(a, PK_AUDIO_RMMOD, now_us);
			} else {
				step(a, a->step + 1, now_us);
			}
		} else {
			a->wake = soon(now_us + PK_AUDIO_STEP_MS * MS, a->step_end);
		}
		return;
	case PK_AUDIO_CARD:
		if (now_us < a->wake)
			return;
		if (a->ops->card_ready(a->data)) {
			step(a, PK_AUDIO_RESTORE, now_us);
		} else if (now_us >= a->step_end) {
			a->failed++;
			if (a->log)
				fprintf(a->log, "pekskal: ljudet: kortet kom inte tillbaka på %d ms\n", PK_AUDIO_CARD_MS);
			step(a, PK_AUDIO_RESTORE, now_us);
		} else {
			a->wake = soon(now_us + PK_AUDIO_CARD_STEP_MS * MS, a->step_end);
		}
		return;
	default:
		/* Ett barn som inte svarar: lämnas (det skördas när det går), nästa steg ändå. */
		if (now_us < a->step_end)
			return;
		a->failed++;
		if (a->log)
			fprintf(a->log, "pekskal: ljudet: %s svarar inte på %d ms (pid %d), går vidare\n",
				step_names[a->step], PK_AUDIO_EXEC_MS, (int)a->child);
		a->child = 0;
		step(a, a->step + 1, now_us);
		return;
	}
}

/* Modulnamnet för enheten dev (en sökväg i sysfs) om det börjar med pre: dev/driver/module pekar på
 * /sys/module/NAMN. */
static int module_with(const char *dev, const char *pre, char *out, size_t size)
{
	char path[PK_AUDIO_PATH_MAX * 2], *real;
	snprintf(path, sizeof(path), "%s/driver/module", dev);
	if (!(real = realpath(path, NULL)))
		return -1;
	const char *name = strrchr(real, '/');
	name = name ? name + 1 : real;
	int r = !strncmp(name, pre, strlen(pre)) && strlen(name) < size ? 0 : -1;
	if (!r)
		snprintf(out, size, "%s", name);
	free(real);
	return r;
}

/* Bara ljudprocessorns drivrutiner: inget annat ska laddas ur som root. */
static int dev_module(const char *dev, char *out, size_t size)
{
	return module_with(dev, "snd_sof_", out, size) && module_with(dev, "snd_intel_sst", out, size) ? -1 : 0;
}

int pk_audio_find_sst(const char *sys, char *dev, size_t dev_size, char *drv, size_t drv_size, char *machine,
		      size_t machine_size)
{
	char path[PK_AUDIO_PATH_MAX * 2], mod[PK_AUDIO_MODULE_MAX], *card, *driver = NULL;
	snprintf(path, sizeof(path), "%s/device", sys);
	if (!(card = realpath(path, NULL)))
		return -1;
	int r = -1;
	char *slash = strrchr(card, '/');
	if (slash && slash != card) {
		*slash = 0; /* föräldern: ljudprocessorn */
		const char *name = strrchr(card, '/') + 1;
		snprintf(path, sizeof(path), "%s/driver", card);
		if (!module_with(card, "snd_intel_sst", mod, sizeof(mod)) && (driver = realpath(path, NULL)) &&
		    strlen(name) < dev_size && strlen(driver) < drv_size) {
			snprintf(dev, dev_size, "%s", name);
			snprintf(drv, drv_size, "%s", driver);
			r = 0;
		}
		*slash = '/';
	}
	if (!r && module_with(card, "snd_soc_", machine, machine_size))
		machine[0] = 0;
	free(driver);
	free(card);
	return r;
}

int pk_audio_find_module(const char *sys, char *out, size_t size)
{
	char path[PK_AUDIO_PATH_MAX], *dev;
	snprintf(path, sizeof(path), "%s/device", sys);
	if (!(dev = realpath(path, NULL)))
		return -1;
	char *slash = strrchr(dev, '/');
	int r = -1;
	if (slash && slash != dev) {
		*slash = 0; /* föräldern: ljudprocessorn */
		r = dev_module(dev, out, size);
		*slash = '/';
	}
	if (r)
		r = dev_module(dev, out, size);
	free(dev);
	return r;
}

/* Har processen dir (/proc/PID) en fd mot kortets pcm (card -1 = vilket kort som helst)? */
static bool holds_pcm(const char *dir, int card)
{
	char want[32];
	if (card >= 0)
		snprintf(want, sizeof(want), "/dev/snd/pcmC%dD", card);
	else
		snprintf(want, sizeof(want), "/dev/snd/pcm");
	char path[PK_AUDIO_PATH_MAX + 32], link[64];
	snprintf(path, sizeof(path), "%s/fd", dir);
	DIR *d = opendir(path);
	if (!d)
		return false;
	bool found = false;
	for (struct dirent *e; !found && (e = readdir(d));) {
		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/fd/%.16s", dir, e->d_name); /* fd-numret */
		ssize_t n = readlink(path, link, sizeof(link) - 1);
		if (n > 0) {
			link[n] = 0;
			found = !strncmp(link, want, strlen(want));
		}
	}
	closedir(d);
	return found;
}

int pk_audio_holders(const char *proc, pid_t self, int card, uid_t player_uid, const pid_t *apps, int napps,
		     struct pk_audio_holder *out, int max, FILE *log)
{
	DIR *d = opendir(proc);
	if (!d)
		return 0;
	int n = 0;
	for (struct dirent *e; (e = readdir(d));) {
		char *end;
		long pid = strtol(e->d_name, &end, 10);
		if (*end || pid <= 1 || pid == self)
			continue;
		char dir[PK_AUDIO_PATH_MAX], path[PK_AUDIO_PATH_MAX + 8], buf[512];
		if (snprintf(dir, sizeof(dir), "%s/%ld", proc, pid) >= (int)sizeof(dir) || !holds_pcm(dir, card))
			continue;
		/* stat: 'PID (namn) S PPID PGRP SESSION …'; namnet kan innehålla ')' och mellanslag. */
		snprintf(path, sizeof(path), "%s/stat", dir);
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		ssize_t r = fd < 0 ? -1 : read(fd, buf, sizeof(buf) - 1);
		if (fd >= 0)
			close(fd);
		if (r <= 0)
			continue;
		buf[r] = 0;
		char *lp = strchr(buf, '('), *rp = strrchr(buf, ')');
		int ppid, pgrp, sid;
		if (!lp || !rp || sscanf(rp + 1, " %*c %d %d %d", &ppid, &pgrp, &sid) != 3)
			continue;
		*rp = 0;
		const char *comm = lp + 1;
		/* Ägarskapet avgörs av sessionen (appen startas med setsid), signalen går till gruppen. */
		bool app = false;
		for (int i = 0; i < napps; i++)
			app |= apps[i] > 1 && sid == apps[i];
		struct stat st;
		bool named = !strcmp(comm, "pkspelare"), statted = named && !stat(dir, &st);
		bool player = statted && (player_uid == (uid_t)-1 || st.st_uid == player_uid);
		if (!app && !player) {
			if (log && statted)
				fprintf(log, "pekskal: ljudet: %s (pid %ld) håller ljudkortet, rörs inte: uid %u, inte %u\n",
					comm, pid, (unsigned)st.st_uid, (unsigned)player_uid);
			else if (log)
				fprintf(log, "pekskal: ljudet: %s (pid %ld) håller ljudkortet, rörs inte: session %d är ingen app\n",
					comm, pid, sid);
			continue;
		}
		if (n < max)
			out[n++] = (struct pk_audio_holder){ (pid_t)pid, app && pgrp > 1 ? pgrp : 0 };
	}
	closedir(d);
	return n;
}

pid_t pk_audio_write(const char *path, const char *text, FILE *log)
{
	pid_t pid = fork();
	if (pid < 0) {
		if (log)
			fprintf(log, "pekskal: %s: fork: %s\n", path, strerror(errno));
		return -1;
	}
	if (pid == 0) {
		/* Barnet: unbind kan ta tid (eller hänga) i kärnan, skalet väntar inte på det. */
		int fd = open(path, O_WRONLY | O_CLOEXEC);
		size_t n = strlen(text);
		if (fd < 0 || write(fd, text, n) != (ssize_t)n) {
			dprintf(STDERR_FILENO, "%s: %s\n", path, strerror(errno));
			_exit(1);
		}
		_exit(close(fd) ? 1 : 0);
	}
	return pid;
}

pid_t pk_audio_spawn(char *const argv[], FILE *log)
{
	pid_t pid = fork();
	if (pid < 0) {
		if (log)
			fprintf(log, "pekskal: %s: fork: %s\n", argv[0], strerror(errno));
		return -1;
	}
	if (pid == 0) {
		/* Barnet: inget av skalets utom stdin/stdout/stderr, signalerna som vanligt. */
		dup2(STDERR_FILENO, STDOUT_FILENO);
		close_range(3, ~0U, 0);
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		execvp(argv[0], argv);
		dprintf(STDERR_FILENO, "%s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	return pid;
}
