#include "sleep.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define MS 1000ULL

void pk_sleep_init(struct pk_sleep *s, const struct pk_sleep_ops *ops, void *data, FILE *log)
{
	memset(s, 0, sizeof(*s));
	s->ops = ops;
	s->data = data;
	s->log = log;
	snprintf(s->gov, sizeof(s->gov), "%s", PK_SLEEP_GOVERNOR);
	s->suspend_ms = PK_SLEEP_SUSPEND_MS;
}

/* Första raden i path utan radslut. -1 om den inte gick att läsa. */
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

static int write_str(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC); /* som echo >: sysfs bryr sig inte */
	if (fd < 0)
		return -1;
	size_t len = strlen(text);
	int ret = write(fd, text, len) == (ssize_t)len ? 0 : -1;
	int e = errno;
	close(fd);
	errno = e;
	return ret;
}

/* word finns som ett ord i list (mellanslag emellan). */
static bool has_word(const char *list, const char *word)
{
	size_t n = strlen(word);
	for (const char *p = list; (p = strstr(p, word)); p += n)
		if ((p == list || p[-1] == ' ') && (p[n] == 0 || p[n] == ' ' || p[n] == '\n'))
			return true;
	return false;
}

static int gov_path(const struct pk_sleep *s, int pol, const char *file, char *out, size_t size)
{
	return snprintf(out, size, "%s/policy%d/%s", s->cpufreq, pol, file) < (int)size ? 0 : -1;
}

/* De gamla till state, en rad 'policyN governor' per policy. */
static void save_state(struct pk_sleep *s)
{
	if (!s->state[0])
		return;
	FILE *f = fopen(s->state, "we");
	if (!f) {
		if (s->log)
			fprintf(s->log, "pekskal: %s: %s (governorerna återställs inte om skalet dör)\n", s->state,
				strerror(errno));
		return;
	}
	for (int i = 0; i < s->npol; i++)
		fprintf(f, "policy%d %s\n", s->pol[i], s->prev[i]);
	fclose(f);
}

static void gov_set(struct pk_sleep *s)
{
	if (!s->cpufreq[0] || !s->gov[0] || s->npol)
		return;
	DIR *d = opendir(s->cpufreq);
	if (!d) {
		if (s->log)
			fprintf(s->log, "pekskal: %s: %s, governor rörs inte\n", s->cpufreq, strerror(errno));
		return;
	}
	char path[PK_SLEEP_PATH_MAX + 64], cur[PK_SLEEP_GOV_MAX], avail[512];
	for (struct dirent *de; (de = readdir(d)) && s->npol < PK_SLEEP_POLICIES;) {
		int pol;
		if (sscanf(de->d_name, "policy%d", &pol) != 1)
			continue;
		if (gov_path(s, pol, "scaling_governor", path, sizeof(path)) || read_line(path, cur, sizeof(cur)))
			continue;
		if (!strcmp(cur, s->gov))
			continue;
		char apath[PK_SLEEP_PATH_MAX + 64];
		if (!gov_path(s, pol, "scaling_available_governors", apath, sizeof(apath)) &&
		    !read_line(apath, avail, sizeof(avail)) && !has_word(avail, s->gov)) {
			if (s->log)
				fprintf(s->log, "pekskal: policy%d har ingen %s (%s)\n", pol, s->gov, avail);
			continue;
		}
		if (write_str(path, s->gov)) {
			if (s->log)
				fprintf(s->log, "pekskal: %s: %s\n", path, strerror(errno));
			continue;
		}
		s->pol[s->npol] = pol;
		snprintf(s->prev[s->npol], sizeof(s->prev[0]), "%s", cur);
		s->npol++;
		if (s->log)
			fprintf(s->log, "pekskal: policy%d: %s → %s\n", pol, cur, s->gov);
	}
	closedir(d);
	if (s->npol)
		save_state(s);
}

static void gov_restore(struct pk_sleep *s)
{
	char path[PK_SLEEP_PATH_MAX + 64];
	for (int i = 0; i < s->npol; i++) {
		if (gov_path(s, s->pol[i], "scaling_governor", path, sizeof(path)) || write_str(path, s->prev[i])) {
			if (s->log)
				fprintf(s->log, "pekskal: policy%d: %s går inte att sätta tillbaka: %s\n", s->pol[i], s->prev[i],
					strerror(errno));
		} else if (s->log) {
			fprintf(s->log, "pekskal: policy%d: tillbaka till %s\n", s->pol[i], s->prev[i]);
		}
	}
	if (s->npol && s->state[0])
		unlink(s->state);
	s->npol = 0;
}

static void inhibit(struct pk_sleep *s, bool on)
{
	if (!s->inhibit[0])
		return;
	if (write_str(s->inhibit, on ? "1" : "0")) {
		if (s->log)
			fprintf(s->log, "pekskal: %s: %s, pekskärmen stängs inte av\n", s->inhibit, strerror(errno));
		s->inhibit[0] = 0;
	}
}

int pk_sleep_recover(struct pk_sleep *s)
{
	/* Pekskärmen kan ha stängts av av ett skal som dog med skärmen av. */
	inhibit(s, false);
	if (!s->state[0] || !s->cpufreq[0])
		return 0;
	FILE *f = fopen(s->state, "re");
	if (!f)
		return 0;
	char line[128], gov[PK_SLEEP_GOV_MAX];
	int pol, n = 0;
	while (fgets(line, sizeof(line), f) && s->npol < PK_SLEEP_POLICIES) {
		if (sscanf(line, "policy%d %31s", &pol, gov) != 2)
			continue;
		s->pol[s->npol] = pol;
		snprintf(s->prev[s->npol], sizeof(s->prev[0]), "%s", gov);
		s->npol++;
		n++;
	}
	fclose(f);
	if (s->log)
		fprintf(s->log, "pekskal: %s finns (skalet dog med skärmen av): governorerna tillbaka\n", s->state);
	gov_restore(s);
	unlink(s->state);
	return n;
}

void pk_sleep_lab_load(struct pk_sleep *s)
{
	char v[16];
	if (!s->lab_path[0])
		return;
	s->lab = read_line(s->lab_path, v, sizeof(v)) || strcmp(v, "av");
	if (s->log)
		fprintf(s->log, "pekskal: labbläge %s (%s)\n", s->lab ? "på: ingen suspend" : "av", s->lab_path);
}

int pk_sleep_set_lab(struct pk_sleep *s, bool on, uint64_t now_us)
{
	if (s->lab != on && s->log)
		fprintf(s->log, "pekskal: labbläge %s\n", on ? "på: ingen suspend" : "av");
	if (s->lab && !on && s->quiet_since)
		s->quiet_since = now_us; /* tystnaden räknas från nu, inte från när skärmen släcktes */
	s->lab = on;
	if (!s->lab_path[0])
		return 0;
	char dir[PK_SLEEP_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s", s->lab_path);
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = 0;
		mkdir(dir, 0755);
	}
	FILE *f = fopen(s->lab_path, "we");
	int ret = !f || fprintf(f, "%s\n", on ? "på" : "av") < 0 ? -1 : 0;
	if (f && fclose(f))
		ret = -1;
	if (ret && s->log)
		fprintf(s->log, "pekskal: %s: %s, labbläget sparas inte\n", s->lab_path, strerror(errno));
	return ret;
}

void pk_sleep_screen(struct pk_sleep *s, bool on, uint64_t now_us)
{
	if (s->off == !on)
		return;
	s->off = !on;
	if (s->ops && s->ops->freeze)
		s->ops->freeze(s->data, !on);
	inhibit(s, !on);
	if (on) {
		gov_restore(s);
		s->quiet_since = 0;
		s->held[0] = 0; /* nästa gång skärmen släcks loggas skälet igen */
		return;
	}
	gov_set(s);
	s->quiet_since = s->ops && s->ops->playing && s->ops->playing(s->data) ? 0 : now_us;
}

void pk_sleep_audio(struct pk_sleep *s, bool playing, uint64_t now_us)
{
	if (!s->off)
		return;
	if (playing)
		s->quiet_since = 0;
	else if (!s->quiet_since)
		s->quiet_since = now_us;
}

uint64_t pk_sleep_deadline(const struct pk_sleep *s)
{
	return s->off && s->suspend_ms && !s->lab && s->quiet_since ? s->quiet_since + s->suspend_ms * MS : 0;
}

bool pk_sleep_tick(struct pk_sleep *s, uint64_t now_us)
{
	uint64_t d = pk_sleep_deadline(s);
	if (!d || now_us < d || !s->ops)
		return false;
	if (s->ops->playing && s->ops->playing(s->data)) {
		s->quiet_since = 0; /* ljudvakten säger till när det slutar */
		return false;
	}
	const char *why = s->ops->hold ? s->ops->hold(s->data) : NULL;
	if (why) {
		if (s->log && strcmp(why, s->held))
			fprintf(s->log, "pekskal: ingen suspend: %s; nytt försök om %llu s\n", why,
				(unsigned long long)(s->suspend_ms / 1000));
		snprintf(s->held, sizeof(s->held), "%s", why);
		s->quiet_since = now_us;
		return false;
	}
	s->held[0] = 0;
	if (s->log)
		fprintf(s->log, "pekskal: inget har spelat på %llu s med skärmen av: suspend\n",
			(unsigned long long)(s->suspend_ms / 1000));
	if (!s->ops->suspend || s->ops->suspend(s->data)) {
		if (s->log)
			fprintf(s->log, "pekskal: suspend gick inte, nytt försök om %llu s\n",
				(unsigned long long)(s->suspend_ms / 1000));
		s->quiet_since = now_us;
		return false;
	}
	s->suspends++;
	s->quiet_since = 0;
	if (s->log)
		fprintf(s->log, "pekskal: vaknade (suspend %d)\n", s->suspends);
	return true;
}

void pk_sleep_finish(struct pk_sleep *s)
{
	gov_restore(s);
	if (s->off)
		inhibit(s, false);
}

void pk_sleep_describe(const struct pk_sleep *s, uint64_t now_us, char *out, size_t size)
{
	char gov[PK_SLEEP_POLICIES * (PK_SLEEP_GOV_MAX + 16)] = "", susp[PK_SLEEP_HELD_MAX + 16];
	const char *why;
	size_t n = 0;
	for (int i = 0; i < s->npol && n < sizeof(gov); i++)
		n += snprintf(gov + n, sizeof(gov) - n, "%spolicy%d:%s(var %s)", i ? "," : "", s->pol[i], s->gov, s->prev[i]);
	uint64_t d = pk_sleep_deadline(s);
	if (s->lab)
		snprintf(susp, sizeof(susp), "av (labbläge)");
	else if (!s->off)
		snprintf(susp, sizeof(susp), "-");
	else if (!s->suspend_ms)
		snprintf(susp, sizeof(susp), "aldrig");
	else if (!d)
		snprintf(susp, sizeof(susp), "spelar");
	else if (s->ops && s->ops->hold && (why = s->ops->hold(s->data)))
		snprintf(susp, sizeof(susp), "hålls (%s)", why);
	else
		snprintf(susp, sizeof(susp), "om %llu s", (unsigned long long)(d > now_us ? (d - now_us + 999999) / 1000000 : 0));
	snprintf(out, size, "governor=%s suspend=%s suspends=%d pek=%s", s->npol ? gov : "orörd", susp, s->suspends,
		 !s->inhibit[0] ? "-" : s->off ? "avstängd" : "på");
}

int pk_sleep_ssh_sessions(const char *proc)
{
	DIR *d = opendir(proc);
	if (!d)
		return 0;
	int n = 0;
	char path[300], buf[256];
	for (struct dirent *de; (de = readdir(d));) {
		if (de->d_name[0] < '0' || de->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "%s/%s/comm", proc, de->d_name);
		if (read_line(path, buf, sizeof(buf)))
			continue;
		if (!strcmp(buf, "sshd-session")) {
			n++;
			continue;
		}
		if (strcmp(buf, "sshd"))
			continue;
		/* cmdline: argument med NUL emellan; proctitle står i det första. */
		snprintf(path, sizeof(path), "%s/%s/cmdline", proc, de->d_name);
		if (!read_line(path, buf, sizeof(buf)) && !strncmp(buf, "sshd: ", 6) && strchr(buf, '@'))
			n++;
	}
	closedir(d);
	return n;
}

int pk_sleep_input_sysfs(int fd, const char *rel, char *out, size_t size)
{
	struct stat st;
	if (fstat(fd, &st) || !S_ISCHR(st.st_mode))
		return -1;
	int n = snprintf(out, size, "/sys/dev/char/%u:%u/%s", major(st.st_rdev), minor(st.st_rdev), rel);
	return n < (int)size ? 0 : -1;
}

int pk_sleep_wakeup(const char *path, FILE *log)
{
	char v[32];
	if (read_line(path, v, sizeof(v))) {
		if (log)
			fprintf(log, "pekskal: %s: %s (väcker strömknappen plattan?)\n", path, strerror(errno));
		return -1;
	}
	if (!strcmp(v, "enabled")) {
		if (log)
			fprintf(log, "pekskal: strömknappen väcker plattan (%s)\n", path);
		return 0;
	}
	if (write_str(path, "enabled")) {
		if (log)
			fprintf(log, "pekskal: %s är '%s' och går inte att ändra (%s): strömknappen väcker kanske inte "
				     "plattan\n", path, v, strerror(errno));
		return -1;
	}
	if (log)
		fprintf(log, "pekskal: %s: '%s' → 'enabled'\n", path, v);
	return 0;
}

int pk_sleep_suspend_default(const char *path, FILE *log)
{
	if (write_str(path, "freeze")) {
		if (log)
			fprintf(log, "pekskal: freeze till %s: %s\n", path, strerror(errno));
		return -1;
	}
	return 0;
}
