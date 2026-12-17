#include "orient.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const deg[4] = { "0", "90", "180", "270" };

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
	int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
	ssize_t n = fd < 0 ? -1 : write(fd, text, strlen(text));
	if (fd >= 0 && close(fd))
		n = -1;
	return n == (ssize_t)strlen(text) ? 0 : -1;
}

/* dir/name i out; true om filen finns. */
static bool sysfs(const struct pk_orient *o, const char *name, char *out, size_t size)
{
	return snprintf(out, size, "%s/%s", o->dir, name) < (int)size && !access(out, F_OK);
}

int pk_orient_parse_matrix(const char *s, double m[9])
{
	for (int i = 0; i < 9; i++) {
		char *end;
		s += strspn(s, " \t");
		if (i && (*s == ',' || *s == ';'))
			s++;
		m[i] = strtod(s, &end);
		if (end == s)
			return -1;
		s = end;
	}
	return *(s + strspn(s, " \t\n")) ? -1 : 0;
}

void pk_orient_mount(const struct pk_orient *o, const double raw[3], double out[3])
{
	for (int i = 0; i < 3; i++)
		out[i] = o->mount[3 * i] * raw[0] + o->mount[3 * i + 1] * raw[1] + o->mount[3 * i + 2] * raw[2];
}

int pk_orient_pick_freq(const char *avail, double hz, char *out, size_t size)
{
	double best = -1, max = -1;
	char best_s[32] = "", max_s[32] = "";
	for (const char *p = avail; *(p += strspn(p, " \t\n"));) {
		size_t n = strcspn(p, " \t\n");
		char tok[32], *end;
		snprintf(tok, sizeof(tok), "%.*s", (int)(n < sizeof(tok) ? n : sizeof(tok) - 1), p);
		double v = strtod(tok, &end);
		p += n;
		if (end == tok)
			continue;
		if (v > max) {
			max = v;
			snprintf(max_s, sizeof(max_s), "%s", tok);
		}
		if (v >= hz && (best < 0 || v < best)) {
			best = v;
			snprintf(best_s, sizeof(best_s), "%s", tok);
		}
	}
	if (max < 0)
		return -1;
	snprintf(out, size, "%s", best >= 0 ? best_s : max_s);
	return 0;
}

static void find(struct pk_orient *o, const char *root)
{
	DIR *d = root && *root ? opendir(root) : NULL;
	if (!d)
		return;
	struct dirent *e;
	while (!o->dir[0] && (e = readdir(d))) {
		char path[PK_ORIENT_PATH_MAX + 32];
		if (strncmp(e->d_name, "iio:device", 10) ||
		    snprintf(o->dir, sizeof(o->dir), "%s/%s", root, e->d_name) >= (int)sizeof(o->dir) ||
		    !sysfs(o, "in_accel_x_raw", path, sizeof(path)))
			o->dir[0] = 0;
	}
	closedir(d);
	if (!o->dir[0])
		return;
	char path[PK_ORIENT_PATH_MAX + 32], v[128];
	double m[9];
	if (sysfs(o, "in_accel_mount_matrix", path, sizeof(path)) || sysfs(o, "mount_matrix", path, sizeof(path))) {
		if (!read_line(path, v, sizeof(v)) && !pk_orient_parse_matrix(v, m))
			memcpy(o->mount, m, sizeof(m));
		else if (o->log)
			fprintf(o->log, "pekskal: %s går inte att läsa, sensorns axlar används som de är\n", path);
	}
	if (!sysfs(o, "in_accel_sampling_frequency", o->freq_path, sizeof(o->freq_path)) &&
	    !sysfs(o, "sampling_frequency", o->freq_path, sizeof(o->freq_path)))
		o->freq_path[0] = 0;
	if (o->log)
		fprintf(o->log, "pekskal: accelerometern %s (mount_matrix %g %g %g; %g %g %g; %g %g %g)\n", o->dir,
			o->mount[0], o->mount[1], o->mount[2], o->mount[3], o->mount[4], o->mount[5], o->mount[6],
			o->mount[7], o->mount[8]);
}

static int lock_parse(const char *v)
{
	for (int q = 0; q < 4; q++)
		if (!strcmp(v, deg[q]))
			return q;
	return -1;
}

void pk_orient_init(struct pk_orient *o, const char *root, const char *lock_path, FILE *log)
{
	*o = (struct pk_orient){ .mount = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, .lock = -1, .cand = -1, .log = log };
	find(o, root);
	char v[16];
	if (lock_path && snprintf(o->lock_path, sizeof(o->lock_path), "%s", lock_path) < (int)sizeof(o->lock_path) &&
	    !read_line(lock_path, v, sizeof(v)))
		o->lock = lock_parse(v);
	if (log)
		fprintf(log, "pekskal: rotation %s%s\n", o->lock < 0 ? "auto" : "låst ", o->lock < 0 ? "" : deg[o->lock]);
	if (log && !o->dir[0])
		fprintf(log, "pekskal: ingen accelerometer, skärmen vrids bara med låset\n");
}

void pk_orient_finish(struct pk_orient *o)
{
	if (o->freq_saved[0] && write_str(o->freq_path, o->freq_saved) && o->log)
		fprintf(o->log, "pekskal: %s: %s, frekvensen kunde inte återställas\n", o->freq_path, strerror(errno));
	o->freq_saved[0] = 0;
}

int pk_orient_get(const struct pk_orient *o)
{
	return o->lock >= 0 ? o->lock : o->cur;
}

int pk_orient_set_lock(struct pk_orient *o, int lock)
{
	if (lock < -1 || lock > 3)
		return -1;
	if (o->lock >= 0 && lock < 0)
		o->cur = o->lock; /* sensorn tar över därifrån */
	o->lock = lock;
	o->cand = -1;
	if (o->active && lock >= 0) {
		o->active = false;
		o->next_at = 0;
	}
	if (o->log)
		fprintf(o->log, "pekskal: rotation %s%s\n", lock < 0 ? "auto" : "låst ", lock < 0 ? "" : deg[lock]);
	if (!o->lock_path[0])
		return 0;
	char dir[PK_ORIENT_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s", o->lock_path);
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = 0;
		mkdir(dir, 0755);
	}
	FILE *f = fopen(o->lock_path, "we");
	int ret = !f || fprintf(f, "%s\n", lock < 0 ? "auto" : deg[lock]) < 0 ? -1 : 0;
	if (f && fclose(f))
		ret = -1;
	if (ret && o->log)
		fprintf(o->log, "pekskal: %s: %s, rotationslåset sparas inte\n", o->lock_path, strerror(errno));
	return ret;
}

/* Lägsta frekvens som räcker för PK_ORIENT_HZ; den gamla sparas till pk_orient_finish. */
static void set_freq(struct pk_orient *o)
{
	o->freq_done = true;
	char path[PK_ORIENT_PATH_MAX + 48], avail[256], cur[32], want[32];
	if (!o->freq_path[0] || read_line(o->freq_path, cur, sizeof(cur)))
		return;
	if ((!sysfs(o, "in_accel_sampling_frequency_available", path, sizeof(path)) &&
	     !sysfs(o, "sampling_frequency_available", path, sizeof(path))) ||
	    read_line(path, avail, sizeof(avail)) || pk_orient_pick_freq(avail, PK_ORIENT_HZ, want, sizeof(want)))
		return;
	if (strtod(cur, NULL) == strtod(want, NULL))
		return;
	if (write_str(o->freq_path, want)) {
		if (o->log)
			fprintf(o->log, "pekskal: %s: %s, frekvensen står kvar på %s\n", o->freq_path, strerror(errno), cur);
		return;
	}
	snprintf(o->freq_saved, sizeof(o->freq_saved), "%s", cur);
	if (o->log)
		fprintf(o->log, "pekskal: accelerometern på %s Hz (var %s)\n", want, cur);
}

void pk_orient_set_active(struct pk_orient *o, bool screen_on, uint64_t now_us)
{
	bool on = screen_on && o->dir[0] && o->lock < 0;
	if (on == o->active)
		return;
	o->active = on;
	o->cand = -1;
	o->next_at = on ? now_us : 0;
	if (on && !o->freq_done)
		set_freq(o);
}

uint64_t pk_orient_deadline(const struct pk_orient *o)
{
	return o->active ? o->next_at : 0;
}

static int read_raw(const struct pk_orient *o, double raw[3])
{
	static const char *const name[3] = { "in_accel_x_raw", "in_accel_y_raw", "in_accel_z_raw" };
	for (int i = 0; i < 3; i++) {
		char path[PK_ORIENT_PATH_MAX + 32], v[32], *end;
		if (!sysfs(o, name[i], path, sizeof(path)) || read_line(path, v, sizeof(v)))
			return -1;
		raw[i] = strtod(v, &end);
		if (end == v)
			return -1;
	}
	return 0;
}

bool pk_orient_tick(struct pk_orient *o, uint64_t now_us)
{
	if (!o->active || now_us < o->next_at)
		return false;
	o->next_at = now_us + PK_ORIENT_POLL_US;
	double raw[3], v[3];
	if (read_raw(o, raw)) {
		if (!o->read_failed && o->log)
			fprintf(o->log, "pekskal: accelerometern %s går inte att läsa\n", o->dir);
		o->read_failed = true;
		return false;
	}
	o->read_failed = false;
	pk_orient_mount(o, raw, v);
	return pk_orient_decide(o, v[0], v[1], v[2], now_us);
}

bool pk_orient_decide(struct pk_orient *o, double x, double y, double z, uint64_t now_us)
{
	double plane = sqrt(x * x + y * y), all = sqrt(x * x + y * y + z * z);
	if (all <= 0 || plane < all * sin(PK_ORIENT_TILT_DEG * M_PI / 180)) {
		o->cand = -1; /* nästan plant: vinkeln i planet säger inget */
		return false;
	}
	/* Upprätt stående ger y < 0 på Laminan (SMO8500, identitetsmatris): -y pekar uppåt. */
	double a = atan2(x, -y) * 180 / M_PI;
	int k = (((int)lround(a / 90)) % 4 + 4) % 4;
	/* Avståndet från det nuvarande lägets mitt, 0..180. */
	double d = fmod(fabs(a - o->cur * 90.0), 360);
	if (d > 180)
		d = 360 - d;
	if (k == o->cur || d < 45 + PK_ORIENT_HYST_DEG) {
		o->cand = -1;
		return false;
	}
	if (o->cand != k) {
		o->cand = k;
		o->cand_since = now_us;
	}
	if (now_us - o->cand_since < PK_ORIENT_STABLE_US)
		return false;
	int before = pk_orient_get(o);
	o->cur = k;
	o->cand = -1;
	if (o->log && o->lock < 0)
		fprintf(o->log, "pekskal: plattan vriden: läge %d°\n", k * 90);
	return pk_orient_get(o) != before;
}
