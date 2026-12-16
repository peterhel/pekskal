/*
 * Värdtester för pkmusik: konfig, Jellyfin-svar (inspelade, påhittade id:n), lokala mappar,
 * tryck mot drag, layout, vyernas logik och rendering, pkspelares protokoll. Inget nät, ingen
 * Wayland, ingen mpv.
 * argv[1] = katalogen med fixtures/. Vyerna dumpas som PPM i build/.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"
#include "conf.h"
#include "gesture.h"
#include "jf.h"
#include "json.h"
#include "localdir.h"
#include "proto.h"
#include "ui.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

static int failed, checks;
static const char *testdir = "../tests";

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

#define CHECK_STR(a, b)                                                                    \
	do {                                                                               \
		const char *_a = (a), *_b = (b);                                           \
		checks++;                                                                  \
		if (!_a || strcmp(_a, _b)) {                                               \
			failed++;                                                          \
			fprintf(stderr, "%s:%d: FEL: %s = \"%s\", väntade \"%s\"\n", __FILE__, \
				__LINE__, #a, _a ? _a : "(null)", _b);                     \
		}                                                                          \
	} while (0)

static char *slurp(const char *name, size_t *len)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/fixtures/%s", testdir, name);
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "saknas: %s\n", path);
		exit(2);
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	rewind(f);
	char *s = malloc(n + 1);
	*len = fread(s, 1, n, f);
	s[*len] = 0;
	fclose(f);
	return s;
}

static void touch_file(const char *dir, const char *name)
{
	char p[512];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	FILE *f = fopen(p, "w");
	if (f)
		fclose(f);
}

static void mkdir_in(const char *dir, const char *name)
{
	char p[512];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	mkdir(p, 0755);
}

static char tmp[256];

static void make_tmp(void)
{
	const char *t = getenv("TMPDIR");
	snprintf(tmp, sizeof(tmp), "%s/pkmusik-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmp)) {
		perror("mkdtemp");
		exit(2);
	}
	mkdir_in(tmp, "Musik");
	mkdir_in(tmp, "Musik/b-album");
	mkdir_in(tmp, "Musik/A-album");
	mkdir_in(tmp, "Musik/.dold");
	mkdir_in(tmp, "Musik/A-album/CD2"); /* undermappar i ett album räknas inte som spår */
	touch_file(tmp, "Musik/A-album/02 Två.flac");
	touch_file(tmp, "Musik/A-album/01 Ett.mp3");
	touch_file(tmp, "Musik/A-album/10 Tio.OGG");
	touch_file(tmp, "Musik/A-album/omslag.jpg");
	touch_file(tmp, "Musik/A-album/.dold.mp3");
	touch_file(tmp, "Musik/A-album/noter.txt");
	touch_file(tmp, "Musik/lös.opus");
	touch_file(tmp, "Musik/lista.m3u");
}

static void rm_tmp(void)
{
	char cmd[300];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmp);
	if (system(cmd))
		fprintf(stderr, "kunde inte ta bort %s\n", tmp);
}

/* ---- konfig ---- */

static void test_conf(void)
{
	struct mu_conf c = { 0 };
	CHECK_EQ(mu_conf_parse(&c, "", "/home/x"), 0);
	CHECK_STR(c.music_dir, "/home/x/Musik");
	CHECK(!mu_conf_jellyfin_ok(&c));
	CHECK_EQ(c.radio.n, 0);
	mu_conf_free(&c);

	const char *text =
		"# kommentar\n"
		"  jellyfin_url =  http://jf.example:8096//  \n"
		"jellyfin_user_id=0123abcd\n"
		"jellyfin_token = tok\r\n"
		"music_dir = ~/Ljud\n"
		"okänd = x\n"
		"radio = P1 | https://radio.example/p1.mp3\n"
		"radio = trasig rad utan streck\n"
		"radio = |https://utan.namn\n"
		"radio=P3|https://radio.example/p3.mp3";
	CHECK_EQ(mu_conf_parse(&c, text, "/home/x"), 0);
	CHECK_STR(c.jellyfin_url, "http://jf.example:8096");
	CHECK_STR(c.jellyfin_user_id, "0123abcd");
	CHECK_STR(c.jellyfin_token, "tok");
	CHECK_STR(c.music_dir, "/home/x/Ljud");
	CHECK(mu_conf_jellyfin_ok(&c));
	CHECK_EQ(c.radio.n, 2);
	if (c.radio.n == 2) {
		CHECK_STR(c.radio.v[0].title, "P1");
		CHECK_STR(c.radio.v[0].id, "https://radio.example/p1.mp3");
		CHECK_STR(c.radio.v[1].title, "P3");
	}
	mu_conf_free(&c);

	/* # mitt i ett värde hör till värdet; bara # först på raden (efter blanksteg) är kommentar. */
	CHECK_EQ(mu_conf_parse(&c, "jellyfin_token = ab#cd\n   # jellyfin_url = http://bort\n"
				   "radio = Fragment|https://r.example/s.mp3#ljud\n#radio = X|http://x\n", "/h"), 0);
	CHECK_STR(c.jellyfin_token, "ab#cd");
	CHECK(c.jellyfin_url == NULL);
	CHECK_EQ(c.radio.n, 1);
	if (c.radio.n == 1)
		CHECK_STR(c.radio.v[0].id, "https://r.example/s.mp3#ljud");
	mu_conf_free(&c);

	/* spelare_start = nej: pkmusik startar aldrig pkspelare själv. Standard: får starta. */
	CHECK_EQ(mu_conf_parse(&c, "spelare_start = ja\n", "/h"), 0);
	CHECK(!c.no_spawn);
	mu_conf_free(&c);
	CHECK_EQ(mu_conf_parse(&c, "spelare_start = nej\n", "/h"), 0);
	CHECK(c.no_spawn);
	mu_conf_free(&c);
	CHECK_EQ(mu_conf_parse(&c, "spelare_start = nej\nspelare_start = ja\n", "/h"), 0);
	CHECK(!c.no_spawn);
	mu_conf_free(&c);

	/* ~användare expanderas inte; absoluta sökvägar lämnas. */
	CHECK_EQ(mu_conf_parse(&c, "music_dir = ~annan/m", "/home/x"), 0);
	CHECK_STR(c.music_dir, "~annan/m");
	mu_conf_free(&c);

	/* Saknad fil = standardvärden; exempelfilen går att läsa. */
	CHECK_EQ(mu_conf_load(&c, "/finns/inte", "/h"), 0);
	CHECK_STR(c.music_dir, "/h/Musik");
	mu_conf_free(&c);
	/* Läsbar för andra: varning (flaggan); bara ägaren: ingen. */
	char cf[300];
	snprintf(cf, sizeof(cf), "%s/musik.conf", tmp);
	FILE *f = fopen(cf, "w");
	fputs("jellyfin_token = hemlig\n", f);
	fclose(f);
	chmod(cf, 0644);
	CHECK_EQ(mu_conf_load(&c, cf, "/h"), 0);
	CHECK(c.readable_by_others);
	CHECK_STR(c.jellyfin_token, "hemlig"); /* läses ändå */
	mu_conf_free(&c);
	chmod(cf, 0640);
	CHECK_EQ(mu_conf_load(&c, cf, "/h"), 0);
	CHECK(c.readable_by_others);
	mu_conf_free(&c);
	chmod(cf, 0600);
	CHECK_EQ(mu_conf_load(&c, cf, "/h"), 0);
	CHECK(!c.readable_by_others);
	mu_conf_free(&c);

	char ex[512];
	snprintf(ex, sizeof(ex), "%s/../musik.conf.example", testdir);
	CHECK_EQ(mu_conf_load(&c, ex, "/h"), 0);
	CHECK(c.radio.n >= 3);
	CHECK(!mu_conf_jellyfin_ok(&c)); /* platshållarna är bortkommenterade */
	mu_conf_free(&c);
}

/* ---- Jellyfin ---- */

static void test_jf(void)
{
	size_t len;
	char *js = slurp("jf_albums.json", &len);
	struct mu_list l = { 0 };
	CHECK_EQ(mu_jf_parse_albums(js, len, &l), 0);
	CHECK_EQ(l.n, 3); /* utan id och med farligt id hoppas över */
	if (l.n == 3) {
		CHECK_STR(l.v[0].title, "Abbey Road");
		CHECK_STR(l.v[0].sub, "The Beatles");
		CHECK_STR(l.v[0].id, "a1b2c3d4e5f60718293a4b5c6d7e8f90");
		CHECK_STR(l.v[1].title, "Här kommer \"Pippi\" \\ igen \xf0\x9f\x8e\xb5");
		CHECK_STR(l.v[1].sub, "Astrid L");
		CHECK_STR(l.v[1].id, "22222222-3333-4444-5555-666666666666");
		CHECK_STR(l.v[2].title, "Ingen artist");
		CHECK_STR(l.v[2].sub, "");
	}
	mu_list_clear(&l);
	free(js);

	js = slurp("jf_tracks.json", &len);
	CHECK_EQ(mu_jf_parse_tracks(js, len, &l), 0);
	CHECK_EQ(l.n, 3);
	if (l.n == 3) {
		CHECK_STR(l.v[0].title, "1. Come Together");
		CHECK_STR(l.v[0].sub, "The Beatles");
		CHECK_STR(l.v[1].title, "2. Something");
		CHECK_STR(l.v[1].sub, "George Harrison, The Beatles");
		CHECK_STR(l.v[2].title, "Utan nummer");
		CHECK_STR(l.v[2].sub, "Någon"); /* tom Artists: AlbumArtist */
	}
	mu_list_clear(&l);
	/* Avklippt svar, inget Items, inte JSON. */
	CHECK_EQ(mu_jf_parse_tracks(js, len / 2, &l), -1);
	free(js);
	const char *bad[] = { "", "[]", "{\"Items\":{}}", "{\"Items\":[}", "<html>", "{\"Total\":1}" };
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		CHECK_EQ(mu_jf_parse_albums(bad[i], strlen(bad[i]), &l), -1);
	CHECK_EQ(l.n, 0);
	CHECK_EQ(mu_jf_parse_albums("{\"Items\":[]}", 12, &l), 0);
	CHECK_EQ(l.n, 0);

	struct mu_conf c = { 0 };
	mu_conf_parse(&c, "jellyfin_url=http://jf:8096/\njellyfin_user_id=u1\njellyfin_token=t1", "/h");
	char *u = mu_jf_albums_url(&c);
	CHECK(!strncmp(u, "http://jf:8096/Items?userId=u1&", 31));
	CHECK(strstr(u, "IncludeItemTypes=MusicAlbum") && strstr(u, "SortBy=SortName"));
	free(u);
	u = mu_jf_tracks_url(&c, "abc");
	CHECK(strstr(u, "ParentId=abc&") && strstr(u, "IncludeItemTypes=Audio"));
	free(u);
	u = mu_jf_stream_url(&c, "abc");
	CHECK(!strncmp(u, "http://jf:8096/Audio/abc/universal?", 35));
	CHECK(strstr(u, "api_key=t1") && strstr(u, "MaxStreamingBitrate=192000"));
	CHECK(strstr(u, "TranscodingContainer=mp3"));
	free(u);
	u = mu_jf_auth_header(&c);
	CHECK(!strncmp(u, "Authorization: MediaBrowser ", 28) && strstr(u, "Token=\"t1\""));
	free(u);
	mu_conf_free(&c);
}

/* ---- lokala filer ---- */

static void test_local(void)
{
	CHECK(mu_local_is_audio("a.mp3") && mu_local_is_audio("a.FLAC") && mu_local_is_audio("x.y.opus"));
	CHECK(!mu_local_is_audio("a.jpg") && !mu_local_is_audio(".mp3") && !mu_local_is_audio("mp3"));

	char dir[300];
	snprintf(dir, sizeof(dir), "%s/Musik", tmp);
	struct mu_list l = { 0 };
	CHECK_EQ(mu_local_albums(dir, &l), 0);
	CHECK_EQ(l.n, 3);
	if (l.n == 3) {
		CHECK_STR(l.v[0].title, MU_LOCAL_LOOSE);
		CHECK_STR(l.v[0].id, dir);
		CHECK_STR(l.v[1].title, "A-album");
		CHECK_STR(l.v[2].title, "b-album"); /* skiftlägesokänsligt */
	}
	char album[400];
	snprintf(album, sizeof(album), "%s/A-album", dir);
	mu_list_clear(&l);
	CHECK_EQ(mu_local_tracks(album, &l), 0);
	CHECK_EQ(l.n, 3);
	if (l.n == 3) {
		CHECK_STR(l.v[0].title, "01 Ett");
		CHECK_STR(l.v[1].title, "02 Två");
		CHECK_STR(l.v[2].title, "10 Tio");
		char want[500];
		snprintf(want, sizeof(want), "%s/01 Ett.mp3", album);
		CHECK_STR(l.v[0].id, want);
	}
	mu_list_clear(&l);
	CHECK_EQ(mu_local_tracks(dir, &l), 0);
	CHECK_EQ(l.n, 1); /* lös.opus; lista.m3u är ingen ljudfil */
	mu_list_clear(&l);
	CHECK_EQ(mu_local_albums("/finns/inte", &l), -1);
	CHECK_EQ(l.n, 0);
}

/* ---- tryck och drag ---- */

static void test_gesture(void)
{
	struct mu_gesture g;
	mu_gesture_init(&g, 8.0); /* 3 mm = 24 px */
	double dy = 0;
	mu_gesture_down(&g, 1, 100, 100);
	CHECK_EQ(mu_gesture_motion(&g, 1, 110, 115, &dy), MU_G_NONE); /* 18 px: fortfarande tryck */
	CHECK_EQ(mu_gesture_up(&g, 1), MU_G_TAP);
	CHECK_EQ((int)g.x0, 100);

	mu_gesture_down(&g, 1, 100, 100);
	CHECK_EQ(mu_gesture_motion(&g, 1, 100, 130, &dy), MU_G_DRAG);
	CHECK_EQ((int)dy, 30);
	CHECK_EQ(mu_gesture_motion(&g, 1, 100, 120, &dy), MU_G_DRAG); /* tillbaka nära: fortfarande drag */
	CHECK_EQ((int)dy, -10);
	CHECK_EQ(mu_gesture_up(&g, 1), MU_G_DRAG);

	/* Ett andra finger ignoreras; släpps det första efter cancel blir det inget. */
	mu_gesture_down(&g, 1, 50, 50);
	mu_gesture_down(&g, 2, 300, 300);
	CHECK_EQ(mu_gesture_motion(&g, 2, 300, 500, &dy), MU_G_NONE);
	CHECK_EQ(mu_gesture_up(&g, 2), MU_G_NONE);
	CHECK_EQ(mu_gesture_up(&g, 1), MU_G_TAP);
	CHECK_EQ((int)g.x0, 50);
	mu_gesture_down(&g, 1, 50, 50);
	mu_gesture_cancel(&g);
	CHECK_EQ(mu_gesture_up(&g, 1), MU_G_NONE);
}

/* ---- layout ---- */

static bool overlaps(struct pk_rect a, struct pk_rect b)
{
	return !pk_rect_empty(pk_rect_intersect(a, b));
}

static struct pk_font *font;

static void check_layout(struct pk_metrics m, int w, int h)
{
	struct mu_ui ui = { 0 };
	CHECK_EQ(mu_ui_layout(&ui, &m, font, w, h), 0);
	struct pk_rect all = { 0, 0, w, h };
	struct pk_rect parts[] = { ui.header, ui.list, ui.seek, ui.info, ui.ctrl };
	int sum = 0;
	for (int i = 0; i < 5; i++) {
		CHECK(pk_rect_contains(all, parts[i]));
		CHECK_EQ(parts[i].w, w);
		sum += parts[i].h;
		for (int j = 0; j < i; j++)
			CHECK(!overlaps(parts[i], parts[j]));
	}
	CHECK_EQ(sum, h); /* delarna täcker ytan utan glapp */
	CHECK_EQ(ui.ctrl.y + ui.ctrl.h, h);  /* spelaren längst ned */
	double ppm_y = (double)m.h_px / m.h_mm;
	CHECK(ui.row_h >= 10.0 * ppm_y - 0.5);
	CHECK(ui.list.h >= 2 * ui.row_h - 1);
	CHECK_EQ(ui.zones.n, 5);
	for (int i = 0; i < ui.zones.n; i++) {
		const struct pk_zone *z = &ui.zones.z[i];
		CHECK(z->w_mm >= PK_ZONE_MIN_MM && z->h_mm >= PK_ZONE_MIN_MM);
		CHECK(pk_rect_contains(all, z->px));
		for (int j = 0; j < i; j++)
			CHECK(!overlaps(z->px, ui.zones.z[j].px));
	}
	/* Texten ryms på höjden i en rad och i spelarens inforad. */
	int asc, desc, sasc, sdesc;
	pk_font_vmetrics(font, ui.text_px, &asc, &desc);
	pk_font_vmetrics(font, ui.sub_px, &sasc, &sdesc);
	CHECK(asc + desc + sasc + sdesc <= ui.row_h);
	CHECK(asc + desc + sasc + sdesc <= ui.info.h);
}

static void test_layout(void)
{
	struct pk_metrics tablet = { 800, 1280, 107, 172 }, def = { 800, 1280, PK_DEFAULT_W_MM, PK_DEFAULT_H_MM };
	check_layout(tablet, 800, 840);
	check_layout(tablet, 800, 1280);
	check_layout(def, 800, 840);
	check_layout(def, 800, 560); /* 66 mm: precis över MU_MIN_H_MM */
	check_layout(def, 400, 600);
	struct mu_ui ui = { 0 };
	CHECK_EQ(mu_ui_layout(&ui, &def, font, 800, 540), -1);
	CHECK_EQ(mu_ui_layout(&ui, &def, font, 300, 840), -1);
}

/* ---- vyerna ---- */

static struct {
	int fetches, cancels, plays, toggles, prevs, nexts, seeks;
	unsigned gen;
	char url[1024], hdr[256];
	char *urls[16], *srcs[16];
	int n, start;
	double frac;
	bool play_fails;
} rec;

static void f_fetch(void *d, unsigned gen, const char *url, const char *hdr)
{
	(void)d;
	rec.fetches++;
	rec.gen = gen;
	snprintf(rec.url, sizeof(rec.url), "%s", url);
	snprintf(rec.hdr, sizeof(rec.hdr), "%s", hdr);
}

static void f_cancel(void *d) { (void)d; rec.cancels++; }

static int f_play(void *d, const struct mu_playlist *l, int start)
{
	(void)d;
	rec.plays++;
	for (int i = 0; i < 16; i++) {
		free(rec.urls[i]);
		free(rec.srcs[i]);
		rec.urls[i] = i < l->n ? strdup(l->v[i].url) : NULL;
		rec.srcs[i] = i < l->n ? strdup(l->v[i].src) : NULL;
	}
	rec.n = l->n;
	rec.start = start;
	return rec.play_fails ? -1 : 0;
}

static void f_toggle(void *d) { (void)d; rec.toggles++; }
static void f_prev(void *d) { (void)d; rec.prevs++; }
static void f_next(void *d) { (void)d; rec.nexts++; }
static void f_seek(void *d, double f) { (void)d; rec.seeks++; rec.frac = f; }

static const struct mu_ops fake = { NULL, f_fetch, f_cancel, f_play, f_toggle, f_prev, f_next, f_seek };

static int cx(struct pk_rect r) { return r.x + r.w / 2; }
static int cy(struct pk_rect r) { return r.y + r.h / 2; }

static void tap_row(struct mu_app *a, int i)
{
	struct mu_ui *ui = a->ui;
	mu_app_tap(a, ui->list.x + 20, ui->list.y + i * ui->row_h - ui->scroll + ui->row_h / 2);
}

static void tap_zone(struct mu_app *a, int id)
{
	for (int i = 0; i < a->ui->zones.n; i++)
		if (a->ui->zones.z[i].id == id)
			mu_app_tap(a, cx(a->ui->zones.z[i].px), cy(a->ui->zones.z[i].px));
}

static uint32_t *px;
static struct pk_fb fb;

static void dump(struct mu_ui *ui, const char *name)
{
	mu_ui_render(ui, &fb);
	ui->damage = (struct pk_rect){ 0 };
	CHECK_EQ(pk_fb_write_ppm(&fb, name), 0);
}

static void test_app(void)
{
	struct pk_metrics m = { 800, 1280, 107, 172 };
	enum { W = 800, H = 840 };
	px = calloc(W * H, 4);
	fb = (struct pk_fb){ px, W, H, W };

	char text[512];
	snprintf(text, sizeof(text), "music_dir=%s/Musik\nradio=P1|https://r/p1\nradio=P2|https://r/p2\n", tmp);
	struct mu_conf c = { 0 };
	mu_conf_parse(&c, text, "/h");
	struct mu_ui ui = { 0 };
	CHECK_EQ(mu_ui_layout(&ui, &m, font, W, H), 0);
	struct mu_app a;
	CHECK_EQ(mu_app_init(&a, &c, &ui, fake), 0);
	mu_app_show(&a);
	CHECK_EQ(a.view, MU_V_SOURCES);
	CHECK_EQ(ui.items->n, 3);
	CHECK(!ui.back);
	dump(&ui, "musik_kallor.ppm");

	/* Ingen Tillbaka-knapp i källvyn; inget spelas: spelarknapparna gör inget. */
	tap_zone(&a, MU_HIT_BACK);
	tap_zone(&a, MU_HIT_PLAY);
	tap_zone(&a, MU_HIT_NEXT);
	tap_zone(&a, MU_HIT_SEEK);
	CHECK_EQ(a.view, MU_V_SOURCES);
	CHECK_EQ(rec.toggles + rec.nexts + rec.seeks, 0);

	/* Jellyfin utan konfig. */
	tap_row(&a, 0);
	CHECK_EQ(a.view, MU_V_ALBUMS);
	CHECK_EQ(rec.fetches, 0);
	CHECK(strstr(ui.status, "inte konfigurerad") != NULL);
	dump(&ui, "musik_ej_konfigurerad.ppm");
	tap_zone(&a, MU_HIT_BACK);
	CHECK_EQ(a.view, MU_V_SOURCES);

	/* Lokalt: album → spår → spela från spår 2. */
	tap_row(&a, 1);
	CHECK_EQ(a.view, MU_V_ALBUMS);
	CHECK_EQ(ui.items->n, 3);
	tap_row(&a, 1);
	CHECK_EQ(a.view, MU_V_TRACKS);
	CHECK_STR(ui.title, "A-album");
	CHECK_EQ(ui.items->n, 3);
	tap_row(&a, 1);
	CHECK_EQ(rec.plays, 1);
	CHECK_EQ(rec.n, 3);
	CHECK_EQ(rec.start, 1);
	CHECK(rec.urls[1] && strstr(rec.urls[1], "/A-album/02 Två.flac"));
	CHECK_STR(rec.srcs[1], "local");
	CHECK(ui.active);
	CHECK_STR(ui.now_title, "02 Två");
	/* pkspelare: spelar spår 2 med artist i taggarna; tidslinjen och knapparna. */
	struct mu_state now = { .index = 1, .dur = 200, .title = "02 Två", .sub = "", .src = "local",
				.artist = "Artisten" };
	mu_app_player(&a, &now);
	CHECK_STR(ui.now_sub, "Artisten");
	mu_app_time(&a, 50);
	mu_ui_render(&ui, &fb);
	ui.damage = (struct pk_rect){ 0 };
	mu_app_time(&a, 50.05); /* samma sekund, samma stapel: ingen skada */
	CHECK(pk_rect_empty(ui.damage));
	mu_app_time(&a, 51);
	CHECK(pk_rect_contains(ui.seek, ui.damage) && !pk_rect_empty(ui.damage));
	dump(&ui, "musik_spar.ppm");
	tap_zone(&a, MU_HIT_PLAY);
	tap_zone(&a, MU_HIT_NEXT);
	tap_zone(&a, MU_HIT_PREV);
	CHECK_EQ(rec.toggles, 1);
	CHECK_EQ(rec.nexts, 1);
	CHECK_EQ(rec.prevs, 1);
	/* Tidslinjen: vänstra kanten av stapeln = 0, högra = 1, mitten ~ 0.5. */
	mu_app_tap(&a, 1, cy(ui.seek));
	CHECK_EQ(rec.seeks, 1);
	CHECK(rec.frac == 0);
	mu_app_tap(&a, W - 1, cy(ui.seek));
	CHECK(rec.frac == 1);
	mu_app_tap(&a, W / 2, cy(ui.seek));
	CHECK(rec.frac > 0.49 && rec.frac < 0.51);
	/* Paus: knappen byts (bara kontrollraden skadas). */
	mu_ui_render(&ui, &fb);
	ui.damage = (struct pk_rect){ 0 };
	now.paused = true;
	mu_app_player(&a, &now);
	CHECK(ui.paused);
	CHECK(pk_rect_contains(ui.ctrl, ui.damage));

	/* Tillbaka till albumen, med samma rullning. */
	tap_zone(&a, MU_HIT_BACK);
	CHECK_EQ(a.view, MU_V_ALBUMS);
	tap_zone(&a, MU_HIT_BACK);
	CHECK_EQ(a.view, MU_V_SOURCES);

	/* Radio: tryck spelar kanalen, låten ur strömmen som underrad. */
	tap_row(&a, 2);
	CHECK_EQ(a.view, MU_V_TRACKS);
	CHECK_EQ(ui.items->n, 2);
	tap_row(&a, 1);
	CHECK_EQ(rec.n, 2);
	CHECK_EQ(rec.start, 1);
	CHECK_STR(rec.urls[1], "https://r/p2");
	CHECK_STR(rec.srcs[1], "radio");
	now = (struct mu_state){ .index = 1, .dur = 0, .title = "P2", .src = "radio", .media_title = "Låt - Artist" };
	mu_app_player(&a, &now);
	CHECK_STR(ui.now_title, "P2");
	CHECK_STR(ui.now_sub, "Låt - Artist");
	mu_app_tap(&a, W / 2, cy(ui.seek)); /* radio: ingen tidslinje att trycka i */
	CHECK_EQ(rec.seeks, 3);
	/* mpv rapporterar en längd för radio som växer med bufferten: ingen tidslinje, ingen sökning,
	 * och positionen skadar inget. Bara "Direkt" och låten ur strömmen. */
	now = (struct mu_state){ .index = 1, .dur = 21, .pos = 14, .title = "P2", .src = "radio",
				 .media_title = "Låt - Artist" };
	mu_app_player(&a, &now);
	CHECK(ui.active && ui.dur == 0);
	CHECK_STR(ui.now_sub, "Låt - Artist");
	mu_app_tap(&a, W / 2, cy(ui.seek));
	CHECK_EQ(rec.seeks, 3);
	mu_ui_render(&ui, &fb);
	ui.damage = (struct pk_rect){ 0 };
	mu_app_time(&a, 15);
	now.dur = 22;
	mu_app_player(&a, &now);
	CHECK(pk_rect_empty(ui.damage));
	dump(&ui, "musik_radio.ppm");
	/* Vänstra fjärdedelen av raden (där tiden och stapeln annars börjar) är bara bakgrund. */
	bool plain = true;
	for (int y = ui.seek.y; y < ui.seek.y + ui.seek.h; y++)
		for (int x = ui.seek.x; x < ui.seek.x + ui.seek.w / 4; x++)
			plain &= px[y * W + x] == px[ui.seek.y * W + ui.seek.x];
	CHECK(plain);
	/* Slut på spellistan. */
	now = (struct mu_state){ .index = -1 };
	mu_app_player(&a, &now);
	CHECK(!ui.active);
	CHECK_STR(ui.now_title, "");
	/* pkspelare nås inte: spelaren förblir inaktiv och säger varför; knapparna gör inget. */
	rec.play_fails = true;
	int toggles = rec.toggles;
	tap_row(&a, 0);
	CHECK(!ui.active);
	CHECK_STR(ui.now_title, MU_CANT_PLAY);
	CHECK(strstr(ui.now_sub, "svarar inte") != NULL);
	tap_zone(&a, MU_HIT_PLAY);
	CHECK_EQ(rec.toggles, toggles);
	dump(&ui, "musik_kan_inte_spela.ppm");
	rec.play_fails = false;
	/* Förbindelsen bryts medan något spelar: raden säger det, spelaren blir inaktiv. */
	now = (struct mu_state){ .index = 0, .dur = 10, .title = "P1", .src = "radio" };
	mu_app_player(&a, &now);
	CHECK(ui.active);
	mu_app_lost(&a);
	CHECK(!ui.active);
	CHECK_STR(ui.now_title, MU_NO_PLAYER);
	/* Och tillbaka: det pkspelare säger gäller igen. */
	mu_app_player(&a, &now);
	CHECK(ui.active);
	CHECK_STR(ui.now_title, "P1");
	tap_zone(&a, MU_HIT_BACK);
	mu_app_finish(&a);
	mu_conf_free(&c);

	/* Jellyfin med konfig och inspelade svar. */
	mu_conf_parse(&c, "jellyfin_url=http://jf\njellyfin_user_id=u\njellyfin_token=t", "/h");
	CHECK_EQ(mu_ui_layout(&ui, &m, font, W, H), 0);
	CHECK_EQ(mu_app_init(&a, &c, &ui, fake), 0);
	mu_app_show(&a);
	tap_row(&a, 0);
	CHECK_EQ(rec.fetches, 1);
	CHECK(strstr(rec.url, "IncludeItemTypes=MusicAlbum") != NULL);
	CHECK(strstr(rec.hdr, "Token=\"t\"") != NULL);
	CHECK(strstr(ui.status, "Laddar") != NULL);
	dump(&ui, "musik_laddar.ppm");
	unsigned albums_gen = rec.gen;
	size_t len;
	char *js = slurp("jf_albums.json", &len);
	mu_app_fetched(&a, albums_gen + 7, js, len, NULL); /* fel gen: ignoreras */
	CHECK_EQ(a.albums.n, 0);
	mu_app_fetched(&a, albums_gen, js, len, NULL);
	free(js);
	CHECK_EQ(ui.items->n, 3);
	dump(&ui, "musik_album.ppm");
	tap_row(&a, 0);
	CHECK_EQ(rec.fetches, 2);
	CHECK(strstr(rec.url, "ParentId=a1b2c3d4e5f60718293a4b5c6d7e8f90&") != NULL);
	CHECK_STR(ui.title, "Abbey Road");
	/* Tillbaka innan svaret kom: det sena svaret får inte skriva över albumen. */
	unsigned tracks_gen = rec.gen;
	int cancels = rec.cancels;
	tap_zone(&a, MU_HIT_BACK);
	CHECK_EQ(rec.cancels, cancels + 1); /* den övergivna hämtningen avbryts */
	js = slurp("jf_tracks.json", &len);
	mu_app_fetched(&a, tracks_gen, js, len, NULL);
	CHECK_EQ(a.view, MU_V_ALBUMS);
	CHECK_EQ(ui.items->n, 3);
	/* Snabba byten: varje ny hämtning avbryter den förra, ingen staplas. */
	cancels = rec.cancels;
	tap_row(&a, 1);
	tap_zone(&a, MU_HIT_BACK);
	tap_row(&a, 2);
	tap_zone(&a, MU_HIT_BACK);
	CHECK_EQ(rec.cancels, cancels + 2);
	tap_row(&a, 0);
	mu_app_fetched(&a, rec.gen, js, len, NULL);
	free(js);
	/* Ingen hämtning pågår: Tillbaka har inget att avbryta. */
	cancels = rec.cancels;
	CHECK_EQ(ui.items->n, 3);
	CHECK_STR(ui.items->v[1].title, "2. Something");
	CHECK_EQ(rec.cancels, cancels);
	tap_row(&a, 2);
	CHECK_EQ(rec.start, 2);
	CHECK(!strncmp(rec.urls[0], "http://jf/Audio/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa1/universal?", 59));
	now = (struct mu_state){ .index = 2, .dur = 125, .title = "3. Maxwell", .src = "jellyfin" };
	mu_app_player(&a, &now);
	CHECK_STR(rec.srcs[0], "jellyfin");
	mu_app_time(&a, 61);
	dump(&ui, "musik_jellyfin_spar.ppm");
	/* Nätfel visas i listan. */
	tap_zone(&a, MU_HIT_BACK);
	tap_row(&a, 1);
	mu_app_fetched(&a, rec.gen, NULL, 0, "HTTP 401");
	CHECK(strstr(ui.status, "HTTP 401") != NULL);
	CHECK_EQ(ui.items->n, 0);
	dump(&ui, "musik_fel.ppm");
	mu_app_finish(&a);
	mu_conf_free(&c);
	for (int i = 0; i < 16; i++) {
		free(rec.urls[i]);
		free(rec.srcs[i]);
		rec.urls[i] = rec.srcs[i] = NULL;
	}
	free(px);
}

/* ---- uppspelningsfel (mpv:s END_FILE med fel) ---- */

static void test_play_error(void)
{
	struct pk_metrics m = { 800, 1280, 107, 172 };
	enum { W = 800, H = 840 };
	px = calloc(W * H, 4);
	fb = (struct pk_fb){ px, W, H, W };
	char text[512];
	snprintf(text, sizeof(text), "music_dir=%s/Musik\nradio=P1|https://r/p1?api_key=HEMLIG\n", tmp);
	struct mu_conf c = { 0 };
	mu_conf_parse(&c, text, "/h");
	struct mu_ui ui = { 0 };
	CHECK_EQ(mu_ui_layout(&ui, &m, font, W, H), 0);
	struct mu_app a;
	CHECK_EQ(mu_app_init(&a, &c, &ui, fake), 0);
	mu_app_show(&a);

	/* stderr till en fil under testet. */
	char logp[300];
	snprintf(logp, sizeof(logp), "%s/stderr.log", tmp);
	fflush(stderr);
	int saved = dup(2);
	FILE *log = fopen(logp, "w+");
	dup2(fileno(log), 2);

	/* Album: spår 2 faller, mpv går vidare till spår 3. Felet står kvar på raden ändå. */
	tap_row(&a, 1);
	tap_row(&a, 1);
	tap_row(&a, 0);
	struct mu_state now = { .index = 0, .dur = 100, .title = "01 Ett", .src = "local" };
	mu_app_player(&a, &now);
	CHECK_STR(ui.now_title, "01 Ett");
	CHECK(!mu_app_error_shown(&a));
	now = (struct mu_state){ .index = 2, .dur = 100, .title = "10 Tio", .src = "local", .error = "loading failed",
				 .error_title = "02 Två" };
	mu_app_player(&a, &now);
	CHECK(mu_app_error_shown(&a));
	CHECK_STR(ui.now_title, MU_ERROR_PREFIX "loading failed");
	CHECK_STR(ui.now_sub, "02 Två");
	CHECK(ui.active); /* spår 3 spelar */
	now.error = NULL;
	mu_app_player(&a, &now);
	CHECK_STR(ui.now_title, MU_ERROR_PREFIX "loading failed");
	dump(&ui, "musik_spelfel.ppm");
	/* Efter MU_ERROR_HOLD_S tar main bort felet: raden visar det som spelas. */
	mu_app_clear_error(&a);
	CHECK(!mu_app_error_shown(&a));
	CHECK_STR(ui.now_title, "10 Tio");
	CHECK(pk_rect_contains(ui.info, ui.damage) && !pk_rect_empty(ui.damage)); /* bara inforaden */
	tap_zone(&a, MU_HIT_BACK);
	tap_zone(&a, MU_HIT_BACK);

	/* Radio: strömmen går inte att öppna och mpv blir stilla. Felet står kvar, spelaren inaktiv. */
	tap_row(&a, 2);
	tap_row(&a, 0);
	now = (struct mu_state){ .index = -1, .error = "audio output initialization failed", .error_title = "P1" };
	mu_app_player(&a, &now);
	CHECK(!ui.active);
	CHECK_STR(ui.now_title, MU_ERROR_PREFIX "audio output initialization failed");
	CHECK_STR(ui.now_sub, "P1");
	/* Ett nytt tryck på en kanal ersätter felet direkt. */
	tap_row(&a, 0);
	CHECK(!mu_app_error_shown(&a));
	CHECK_STR(ui.now_title, "P1");
	mu_app_clear_error(&a); /* sen timer: gör inget */
	CHECK_STR(ui.now_title, "P1");

	/* Ljudkortet upptaget: pkspelare står pausad på kanalen och rapporterar felet tills det är
	 * över. Det står kvar efter MU_ERROR_HOLD_S, och försvinner när rapporten inte har det. */
	now = (struct mu_state){ .index = 0, .paused = true, .title = "P1", .src = "radio",
				 .error = "ljudet är upptaget: audio output initialization failed", .error_title = "P1" };
	mu_app_player(&a, &now);
	CHECK(ui.active);
	CHECK_STR(ui.now_title, MU_ERROR_PREFIX "ljudet är upptaget: audio output initialization failed");
	mu_app_clear_error(&a); /* timern: felet står kvar */
	CHECK(mu_app_error_shown(&a));
	CHECK_STR(ui.now_title, MU_ERROR_PREFIX "ljudet är upptaget: audio output initialization failed");
	dump(&ui, "musik_upptaget.ppm");
	now.error = NULL;
	now.paused = false;
	mu_app_player(&a, &now);
	CHECK(!mu_app_error_shown(&a));
	CHECK_STR(ui.now_title, "P1");

	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	char buf[2048] = "";
	rewind(log);
	size_t n = fread(buf, 1, sizeof(buf) - 1, log);
	buf[n] = 0;
	fclose(log);
	CHECK(strstr(buf, "pkmusik: kunde inte spela \"02 Två\": loading failed\n") != NULL);
	CHECK(strstr(buf, "pkmusik: kunde inte spela \"P1\": audio output initialization failed\n") != NULL);
	CHECK(strstr(buf, "HEMLIG") == NULL && strstr(buf, "api_key") == NULL && strstr(buf, "https://") == NULL);
	CHECK(strstr(buf, tmp) == NULL); /* inga sökvägar heller */

	mu_app_finish(&a);
	mu_conf_free(&c);
	for (int i = 0; i < 16; i++) {
		free(rec.urls[i]);
		free(rec.srcs[i]);
		rec.urls[i] = rec.srcs[i] = NULL;
	}
	free(px);
}

/* ---- rullning och rendering ---- */

static void test_scroll_render(void)
{
	struct pk_metrics m = { 800, 1280, 107, 172 };
	enum { W = 800, H = 840 };
	uint32_t *p = calloc(W * H, 4);
	struct pk_fb f = { p, W, H, W };
	struct mu_ui ui = { 0 };
	CHECK_EQ(mu_ui_layout(&ui, &m, font, W, H), 0);
	struct mu_list l = { 0 };
	for (int i = 0; i < 40; i++) {
		char t[64];
		snprintf(t, sizeof(t), "Album %02d med ett namn som är alldeles för långt för en rad", i);
		mu_list_add(&l, t, i % 2 ? "Artist" : "", "x");
	}
	mu_ui_set_list(&ui, "Lång lista", true, &l, "", 0);
	mu_ui_render(&ui, &f);
	ui.damage = (struct pk_rect){ 0 };

	/* Uppåt förbi början: ingenting händer. Nedåt: bara listan skadas. */
	mu_ui_scroll(&ui, 50);
	CHECK_EQ(ui.scroll, 0);
	CHECK(pk_rect_empty(ui.damage));
	mu_ui_scroll(&ui, -3 * ui.row_h - 5);
	CHECK_EQ(ui.scroll, 3 * ui.row_h + 5);
	CHECK(!memcmp(&ui.damage, &ui.list, sizeof(ui.list)));
	int row, hit;
	double frac;
	hit = mu_ui_hit(&ui, 10, ui.list.y + 1, &row, &frac);
	CHECK_EQ(hit, MU_HIT_ROW);
	CHECK_EQ(row, 3);
	mu_ui_scroll(&ui, -100000);
	CHECK_EQ(ui.scroll, 40 * ui.row_h - ui.list.h);
	hit = mu_ui_hit(&ui, 10, ui.list.y + ui.list.h - 1, &row, &frac);
	CHECK_EQ(row, 39);

	/* Bara listan ritas om: rubriken (som en markör) lämnas orörd. */
	p[ui.header.y * W + 5] = 0x123456;
	mu_ui_render(&ui, &f);
	CHECK_EQ(p[ui.header.y * W + 5], 0x123456);
	ui.damage = (struct pk_rect){ 0 };
	CHECK_EQ(pk_fb_write_ppm(&f, "musik_rullad.ppm"), 0);
	/* Långa rader kortas: inget tecken ritas i högermarginalen. */
	int pad = pk_mm_to_px_x(&m, MU_PAD_MM), stray = 0;
	for (int y = ui.list.y; y < ui.list.y + ui.list.h; y++)
		for (int x = W - pad + 1; x < W; x++)
			stray += p[y * W + x] != p[ui.list.y * W + W - 1];
	CHECK_EQ(stray, 0);
	/* Tom lista visar statusraderna. */
	struct mu_list empty = { 0 };
	mu_ui_set_list(&ui, "Tom", true, &empty, "Rad ett\nRad två", 0);
	mu_ui_render(&ui, &f);
	int text = 0;
	for (int y = ui.list.y; y < ui.list.y + ui.list.h; y++)
		for (int x = 0; x < W; x++)
			text += p[y * W + x] != p[ui.list.y * W];
	CHECK(text > 0);
	mu_list_clear(&l);
	free(p);
}

/* ---- pkspelares protokoll ---- */

/* Ogiltig UTF-8 (en ICY-titel i Latin-1, trasigt minne) skrivs som U+FFFD: JSON ut är alltid
 * giltig UTF-8. Giltiga tecken, också 4-byte, går igenom orörda. */
static char *put_str(const char *s)
{
	char *out = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&out, &n);
	mu_json_put_str(f, s);
	fclose(f);
	return out;
}

static void test_json_utf8(void)
{
	static const struct {
		const char *in, *out;
	} v[] = {
		{ "Låt – ☃ 😀", "\"Låt – ☃ 😀\"" },
		{ "R\xe4ksm\xf6rg\xe5s", "\"R\uFFFDksm\uFFFDrg\uFFFDs\"" }, /* Latin-1 */
		{ "1\x19\x89\x97\xbf[", "\"1\\u0019\uFFFD\uFFFD\uFFFD[\"" }, /* från plattan */
		{ "\xc3", "\"\uFFFD\"" },                     /* avklippt */
		{ "\xc3(", "\"\uFFFD(\"" },                   /* fortsättning saknas */
		{ "\xe2\x82", "\"\uFFFD\"" },               /* avklippt mitt i, en ersättning */
		{ "\xc0\xaf", "\"\uFFFD\uFFFD\"" },         /* överlång */
		{ "\xed\xa0\x80", "\"\uFFFD\uFFFD\uFFFD\"" }, /* surrogat */
		{ "\xf4\x90\x80\x80", "\"\uFFFD\uFFFD\uFFFD\uFFFD\"" }, /* över U+10FFFF */
		{ "\xff", "\"\uFFFD\"" },
	};
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		char *js = put_str(v[i].in);
		CHECK_STR(js, v[i].out);
		free(js);
	}
}

static void test_proto(void)
{
	struct mu_playlist l = { 0 };
	CHECK_EQ(mu_playlist_add(&l, "Låt \"ett\"", "A\\B", "http://jf/Audio/1?api_key=K", "jellyfin"), 0);
	CHECK_EQ(mu_playlist_add(&l, "Två", NULL, "/hem/Musik/två.mp3", "local"), 0);
	char *js = mu_playlist_json(&l);
	CHECK_STR(js, "[{\"name\":\"Låt \\\"ett\\\"\",\"sub\":\"A\\\\B\",\"url\":\"http://jf/Audio/1?api_key=K\","
		      "\"src\":\"jellyfin\"},{\"name\":\"Två\",\"sub\":\"\",\"url\":\"/hem/Musik/två.mp3\",\"src\":\"local\"}]");
	struct mu_playlist back = { 0 };
	CHECK_EQ(mu_playlist_parse(js, strlen(js), &back), 0);
	CHECK_EQ(back.n, 2);
	CHECK_STR(back.v[0].name, "Låt \"ett\"");
	CHECK_STR(back.v[0].sub, "A\\B");
	CHECK_STR(back.v[0].url, "http://jf/Audio/1?api_key=K");
	CHECK_STR(back.v[1].src, "local");
	mu_playlist_clear(&back);
	free(js);
	/* Styrtecken skrivs som \u00XX och läses som mellanslag. */
	struct mu_playlist ctl = { 0 };
	mu_playlist_add(&ctl, "a\nb\tc", "", "u", "");
	js = mu_playlist_json(&ctl);
	CHECK(strstr(js, "a\\u000ab\\u0009c") != NULL);
	CHECK_EQ(mu_playlist_parse(js, strlen(js), &back), 0);
	CHECK_STR(back.v[0].name, "a b c");
	mu_playlist_clear(&back);
	mu_playlist_clear(&ctl);
	free(js);
	/* Rad utan url, eller inte en array: fel. */
	static const char *const bad_lists[] = { "[{\"name\":\"x\"}]", "[{\"name\":\"x\",\"url\":\"\"}]",
						 "{\"name\":\"x\",\"url\":\"u\"}", "[{\"url\":\"u\"}]", "[", "" };
	for (size_t i = 0; i < sizeof(bad_lists) / sizeof(bad_lists[0]); i++) {
		CHECK_EQ(mu_playlist_parse(bad_lists[i], strlen(bad_lists[i]), &back), -1);
		mu_playlist_clear(&back);
	}

	/* Kommandon. */
	struct mu_cmd c;
	const char *err = NULL;
	static const struct {
		const char *line;
		enum mu_op op;
	} simple[] = {
		{ "pause", MU_OP_PAUSE }, { "resume", MU_OP_RESUME }, { "toggle", MU_OP_TOGGLE },
		{ "next", MU_OP_NEXT },   { "prev", MU_OP_PREV },     { "stop", MU_OP_STOP },
		{ "state", MU_OP_STATE }, { "subscribe", MU_OP_SUBSCRIBE }, { "release", MU_OP_RELEASE },
	};
	for (size_t i = 0; i < sizeof(simple) / sizeof(simple[0]); i++) {
		CHECK_EQ(mu_cmd_parse(simple[i].line, &c, &err), 0);
		CHECK_EQ(c.op, simple[i].op);
	}
	CHECK_EQ(mu_cmd_parse("seek 12.5", &c, &err), 0);
	CHECK_EQ(c.op, MU_OP_SEEK);
	CHECK(c.num == 12.5);
	CHECK_EQ(mu_cmd_parse("volume 70", &c, &err), 0);
	CHECK(c.op == MU_OP_VOLUME && c.num == 70);
	static const char *const bad[] = {
		"", "spela", "pausex", "pause nu", "seek", "seek x", "seek -1", "seek 1x", "seek nan",
		"volume 101", "play", "play [] 0", "play [{\"name\":\"a\",\"url\":\"u\"}] 1",
		"play [{\"name\":\"a\",\"url\":\"u\"}] -1", "play [{\"name\":\"a\",\"url\":\"u\"}] 0.5",
		"play [{\"name\":\"a\",\"url\":\"u\"}]", "play [{\"name\":\"a\"}] 0", "state  ",
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		err = NULL;
		int r = mu_cmd_parse(bad[i], &c, &err);
		CHECK_EQ(r, -1);
		CHECK(err != NULL);
		if (r == 0)
			fprintf(stderr, "  tolkades: '%s'\n", bad[i]);
		mu_playlist_clear(&c.list);
	}
	/* play: det klienten skickar är det servern läser, också med mellanslag i namn och url. */
	struct mu_playlist sp = { 0 };
	mu_playlist_add(&sp, "Ett spår", "", "/a b/1 x.mp3", "local");
	mu_playlist_add(&sp, "P1", "", "http://r/p1", "radio");
	char *line = mu_cmd_play(&sp, 1);
	CHECK(line && !strncmp(line, "play [", 6));
	CHECK_EQ(mu_cmd_parse(line, &c, &err), 0);
	CHECK_EQ(c.op, MU_OP_PLAY);
	CHECK_EQ(c.index, 1);
	CHECK_EQ(c.list.n, 2);
	CHECK_STR(c.list.v[0].url, "/a b/1 x.mp3");
	CHECK_STR(c.list.v[1].src, "radio");
	mu_playlist_clear(&c.list);
	free(line);

	/* Tillståndet fram och tillbaka; utan fel finns inga felnycklar. */
	struct mu_state st = { .index = 1, .count = 2, .paused = true, .dur = 0, .pos = 12.25, .volume = 80,
			       .title = "P1", .sub = "", .src = "radio", .media_title = "Låt - \"Artist\"" };
	char *sj = mu_state_json(&st);
	CHECK(sj && !strstr(sj, "error") && !strchr(sj, '\n'));
	CHECK(strstr(sj, "\"artist\":null") != NULL);
	struct mu_state rs;
	CHECK_EQ(mu_state_parse(sj, strlen(sj), &rs), 0);
	CHECK_EQ(rs.index, 1);
	CHECK_EQ(rs.count, 2);
	CHECK(rs.paused);
	CHECK(rs.pos == 12.25);
	CHECK_EQ(rs.volume, 80);
	CHECK_STR(rs.title, "P1");
	CHECK_STR(rs.src, "radio");
	CHECK_STR(rs.media_title, "Låt - \"Artist\"");
	CHECK(rs.artist == NULL && rs.error == NULL);
	mu_state_clear(&rs);
	free(sj);
	st = (struct mu_state){ .index = -1, .error = "loading failed", .error_title = "P1" };
	sj = mu_state_json(&st);
	CHECK_EQ(mu_state_parse(sj, strlen(sj), &rs), 0);
	CHECK_EQ(rs.index, -1);
	CHECK(rs.title == NULL);
	CHECK_STR(rs.error, "loading failed");
	CHECK_STR(rs.error_title, "P1");
	mu_state_clear(&rs);
	free(sj);
	CHECK_EQ(mu_state_parse("ok", 2, &rs), -1);
	CHECK_EQ(mu_state_parse("[1]", 3, &rs), -1);
	mu_state_clear(&rs);

	/* Tillståndsfilen. */
	char *saved = mu_saved_json(&sp, 1, 0);
	struct mu_playlist sl = { 0 };
	int si = -1;
	double spos = -1;
	CHECK_EQ(mu_saved_parse(saved, strlen(saved), &sl, &si, &spos), 0);
	CHECK_EQ(sl.n, 2);
	CHECK_EQ(si, 1);
	CHECK(spos == 0);
	CHECK_STR(sl.v[1].url, "http://r/p1");
	mu_playlist_clear(&sl);
	free(saved);
	saved = mu_saved_json(&sp, 2, 0); /* index utanför */
	CHECK_EQ(mu_saved_parse(saved, strlen(saved), &sl, &si, &spos), -1);
	CHECK_EQ(sl.n, 0);
	free(saved);
	CHECK_EQ(mu_saved_parse("{\"index\":0}", 11, &sl, &si, &spos), -1);
	mu_playlist_clear(&sp);
	mu_playlist_clear(&l);

	/* Socketen. */
	char path[256], *old = getenv("XDG_RUNTIME_DIR") ? strdup(getenv("XDG_RUNTIME_DIR")) : NULL;
	setenv("XDG_RUNTIME_DIR", "/run/x", 1);
	CHECK_EQ(mu_sock_path(path, sizeof(path)), 0);
	CHECK_STR(path, "/run/x/pkspelare");
	CHECK_EQ(mu_sock_path(path, 10), -1);
	if (old)
		setenv("XDG_RUNTIME_DIR", old, 1);
	else
		unsetenv("XDG_RUNTIME_DIR");
	free(old);

	/* pkspelare.socket: enhetsfilen räcker; en vanlig fil på socketens plats gör det inte. */
	char unit[300], fake[300];
	snprintf(unit, sizeof(unit), "%s/pkspelare.socket", tmp);
	snprintf(fake, sizeof(fake), "%s/inte-socket", tmp);
	CHECK(!mu_unit_present(unit, fake));
	touch_file(tmp, "inte-socket");
	CHECK(!mu_unit_present(unit, fake));
	touch_file(tmp, "pkspelare.socket");
	CHECK(mu_unit_present(unit, fake));
}

int main(int argc, char **argv)
{
	if (argc > 1)
		testdir = argv[1];
	font = pk_font_open(FONT);
	if (!font)
		return 2;
	make_tmp();
	test_conf();
	test_jf();
	test_local();
	test_gesture();
	test_layout();
	test_app();
	test_play_error();
	test_scroll_render();
	test_json_utf8();
	test_proto();
	rm_tmp();
	pk_font_close(font);
	printf("test_musik: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
