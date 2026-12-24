#include "applist.h"
#include "wl_server.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Ta bort blanktecken runt [s, e) och kopiera till dst. false om det inte ryms. */
static bool copy_trimmed(char *dst, size_t size, const char *s, const char *e)
{
	while (s < e && isspace((unsigned char)*s))
		s++;
	while (e > s && isspace((unsigned char)e[-1]))
		e--;
	if ((size_t)(e - s) >= size)
		return false;
	memcpy(dst, s, e - s);
	dst[e - s] = 0;
	return true;
}

static bool parse_color(const char *s, uint32_t *out)
{
	if (s[0] != '#' || strlen(s) != 7)
		return false;
	for (int i = 1; i < 7; i++)
		if (!isxdigit((unsigned char)s[i]))
			return false;
	*out = (uint32_t)strtoul(s + 1, NULL, 16);
	return true;
}

/* push=: pkpush:s appid, utan tecken som behöver citeras i protokollet. */
static bool push_id_ok(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '.' && *s != '_' && *s != '-')
			return false;
	return true;
}

/* Samma namn ersätts på sin plats, annars sist. false om listan är full. */
static bool add(struct pk_applist *l, const struct pk_app_def *d)
{
	for (int i = 0; i < l->n; i++) {
		if (!strcmp(l->a[i].name, d->name)) {
			l->a[i] = *d;
			return true;
		}
	}
	if (l->n == PK_APPLIST_MAX)
		return false;
	l->a[l->n++] = *d;
	return true;
}

#define BAD_FIELD "fälten efter kommandot ska vara #rrggbb, landscape, stående, ljud, mus, mus=…, bakgrund, vaken, väck, utantgb, autostart, länk, tyst, icon=…, kat=…, skala=… eller push=…"

/* En rad (utan radslut). NULL = godtagen eller tyst överhoppad, annars orsaken. */
static const char *parse_line(struct pk_applist *l, const char *s, const char *e, int *added)
{
	const char *p = s;
	while (p < e && isspace((unsigned char)*p))
		p++;
	if (p == e || *p == '#')
		return NULL;
	const char *bar1 = memchr(s, '|', e - s);
	if (!bar1)
		return "saknar '|' (Namn|kommando)";
	const char *bar2 = memchr(bar1 + 1, '|', e - bar1 - 1);
	struct pk_app_def d = { 0 };
	if (!copy_trimmed(d.name, sizeof(d.name), s, bar1))
		return "för långt namn";
	if (!d.name[0])
		return "tomt namn";
	if (!copy_trimmed(d.cmd, sizeof(d.cmd), bar1 + 1, bar2 ? bar2 : e))
		return "för långt kommando";
	if (!d.cmd[0])
		return "tomt kommando";
	/* Resten: fält med '|' emellan, en färg, 'landscape', 'stående', 'ljud', 'mus' ('mus=drag', 'mus=höjd', 'mus=N', 'mus=styr', 'mus=styr:F'), 'bakgrund', 'vaken', 'väck', 'utantgb', 'autostart', 'länk', 'tyst', 'icon=VÄRDE',
	 * 'kat=TEXT', 'skala=N' och 'push=APPID' i valfri ordning. */
	for (const char *f = bar2; f;) {
		const char *next = memchr(f + 1, '|', e - f - 1);
		char opt[PK_APP_ICON_MAX + 8];
		if (!copy_trimmed(opt, sizeof(opt), f + 1, next ? next : e))
			return BAD_FIELD;
		if (!strcmp(opt, "landscape")) {
			d.landscape = true;
		} else if (!strcmp(opt, "stående")) {
			d.portrait = true;
		} else if (!strcmp(opt, "ljud")) {
			d.audio = true;
		} else if (!strcmp(opt, "mus")) {
			d.mouse = PK_MOUSE_HOVER;
		} else if (!strcmp(opt, "mus=drag")) {
			d.mouse = PK_MOUSE_DRAG;
		} else if (!strcmp(opt, "mus=höjd")) {
			d.mouse = PK_MOUSE_HOVER;
			d.mouse_arg = PK_WL_LIFT_MM;
		} else if (!strcmp(opt, "mus=styr")) {
			d.mouse = PK_MOUSE_PAD;
		} else if (!strncmp(opt, "mus=styr:", 9)) {
			/* Faktorn med högst en decimal, i tiondelar. */
			const char *f = opt + 9;
			int tenths = 0;
			for (; isdigit((unsigned char)*f) && tenths <= PK_WL_PAD_GAIN_MAX; f++)
				tenths = (tenths + *f - '0') * 10;
			if (f == opt + 9)
				tenths = -1;
			else if (*f == '.' && isdigit((unsigned char)f[1]))
				tenths += f[1] - '0', f += 2;
			if (*f || tenths < 1 || tenths > PK_WL_PAD_GAIN_MAX)
				return "mus=styr: ska ha en faktor 0.1-5.0";
			d.mouse = PK_MOUSE_PAD;
			d.mouse_arg = (uint8_t)tenths;
		} else if (!strncmp(opt, "mus=", 4)) {
			char *end;
			errno = 0;
			long mm = strtol(opt + 4, &end, 10);
			if (!isdigit((unsigned char)opt[4]) || *end || errno || mm > PK_WL_LIFT_MAX_MM)
				return "mus= ska vara drag, höjd, styr, styr:F eller 0-40 (mm)";
			d.mouse = PK_MOUSE_HOVER;
			d.mouse_arg = (uint8_t)mm;
		} else if (!strcmp(opt, "bakgrund")) {
			d.background = true;
		} else if (!strcmp(opt, "vaken")) {
			d.awake = true;
		} else if (!strcmp(opt, "väck")) {
			d.wake = true;
		} else if (!strcmp(opt, "utantgb")) {
			d.no_kbd = true;
		} else if (!strcmp(opt, "autostart")) {
			d.autostart = true;
		} else if (!strcmp(opt, "länk")) {
			d.link = true;
		} else if (!strcmp(opt, "tyst")) {
			d.quiet = true;
		} else if (!strncmp(opt, "icon=", 5)) {
			if (!copy_trimmed(d.icon, sizeof(d.icon), opt + 5, opt + strlen(opt)))
				return "för lång ikon";
			if (!d.icon[0])
				return "tom ikon (icon=)";
		} else if (!strncmp(opt, "kat=", 4)) {
			if (!copy_trimmed(d.cat, sizeof(d.cat), opt + 4, opt + strlen(opt)))
				return "för lång kategori";
			if (!d.cat[0])
				return "tom kategori (kat=)";
		} else if (!strncmp(opt, "skala=", 6)) {
			if (opt[6] < '1' || opt[6] > '4' || opt[7])
				return "skala= ska vara 1, 2, 3 eller 4";
			d.scale = opt[6] - '0';
		} else if (!strncmp(opt, "push=", 5)) {
			if (!copy_trimmed(d.push, sizeof(d.push), opt + 5, opt + strlen(opt)) || !push_id_ok(d.push))
				return "push= ska vara 1-63 tecken A-Z a-z 0-9 . _ -";
		} else if (parse_color(opt, &d.color)) {
			d.has_color = true;
		} else {
			return BAD_FIELD;
		}
		f = next;
	}
	if (d.landscape && d.portrait)
		return "landscape och stående samtidigt";
	if (!add(l, &d))
		return "listan är full";
	(*added)++;
	return NULL;
}

int pk_applist_parse(struct pk_applist *l, const char *text, const char *src, FILE *err)
{
	int added = 0, line = 0;
	for (const char *s = text; *s;) {
		const char *e = strchr(s, '\n');
		if (!e)
			e = s + strlen(s);
		line++;
		const char *why = parse_line(l, s, e, &added);
		if (why && err)
			fprintf(err, "pekskal: %s:%d: %s, raden hoppas över\n", src, line, why);
		s = *e ? e + 1 : e;
	}
	return added;
}

int pk_applist_load(struct pk_applist *l, const char *path, FILE *err)
{
	FILE *f = fopen(path, "re");
	if (!f) {
		int e = errno;
		if (e != ENOENT && err)
			fprintf(err, "pekskal: %s: %s\n", path, strerror(e));
		errno = e;
		return -1;
	}
	/* Listan är liten: läs allt, högst PK_APPLIST_FILE_MAX. Större avvisas hellre än kapas. */
	char *buf = malloc(PK_APPLIST_FILE_MAX + 2);
	size_t n = buf ? fread(buf, 1, PK_APPLIST_FILE_MAX + 1, f) : 0;
	fclose(f);
	if (!buf) {
		errno = ENOMEM;
		return -1;
	}
	if (n > PK_APPLIST_FILE_MAX) {
		if (err)
			fprintf(err, "pekskal: %s: större än %d byte, läses inte\n", path, PK_APPLIST_FILE_MAX);
		free(buf);
		errno = EFBIG;
		return -1;
	}
	buf[n] = 0;
	int added = pk_applist_parse(l, buf, path, err);
	free(buf);
	return added;
}

int pk_applist_single(struct pk_applist *l, const char *cmd, FILE *err)
{
	l->n = 0;
	if (strlen(cmd) >= PK_APP_CMD_MAX) {
		if (err)
			fprintf(err, "pekskal: --app: kommandot är längre än %d byte, startas inte\n", PK_APP_CMD_MAX - 1);
		return -1;
	}
	struct pk_app_def d = { 0 };
	const char *s = cmd;
	while (isspace((unsigned char)*s))
		s++;
	const char *e = s;
	while (*e && !isspace((unsigned char)*e))
		e++;
	for (const char *p = s; p < e; p++)
		if (*p == '/')
			s = p + 1;
	if (!copy_trimmed(d.name, sizeof(d.name), s, e) || !d.name[0])
		snprintf(d.name, sizeof(d.name), "App");
	snprintf(d.cmd, sizeof(d.cmd), "%s", cmd);
	add(l, &d);
	return 0;
}

bool pk_applist_url_ok(const char *url)
{
	size_t n = strlen(url);
	if (!n || n >= PK_APP_URL_MAX || url[0] == '-')
		return false;
	for (; *url; url++)
		if ((unsigned char)*url <= ' ' || *url == 0x7f)
			return false;
	return true;
}

/* Lägg till [s, s+n) på out[*k]; false om det inte ryms (med nollan). */
static bool put(char *out, size_t size, size_t *k, const char *s, size_t n)
{
	if (*k + n >= size)
		return false;
	memcpy(out + *k, s, n);
	*k += n;
	out[*k] = 0;
	return true;
}

/* url inom '…' för sh; ett ' blir '\''. */
static bool put_quoted(char *out, size_t size, size_t *k, const char *url)
{
	if (!put(out, size, k, "'", 1))
		return false;
	for (; *url; url++)
		if (!(*url == '\'' ? put(out, size, k, "'\\''", 4) : put(out, size, k, url, 1)))
			return false;
	return put(out, size, k, "'", 1);
}

int pk_applist_cmd(char *out, size_t size, const char *cmd, const char *url)
{
	size_t k = 0;
	bool used = false;
	if (!size)
		return -1;
	out[0] = 0;
	for (const char *p = cmd; *p;) {
		const char *u = strstr(p, "%u");
		size_t n = u ? (size_t)(u - p) : strlen(p);
		if (!put(out, size, &k, p, n))
			return -1;
		if (!u)
			break;
		if (url && !put_quoted(out, size, &k, url))
			return -1;
		used = true;
		p = u + 2;
	}
	if (url && !used && !(put(out, size, &k, " ", 1) && put_quoted(out, size, &k, url)))
		return -1;
	return 0;
}

void pk_applist_default(struct pk_applist *l)
{
	l->n = 0;
	pk_applist_parse(l, "Terminal|foot", "standard", NULL);
}
