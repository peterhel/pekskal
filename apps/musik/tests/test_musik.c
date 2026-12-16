/*
 * Värdtester för pkmusik: konfig, Jellyfin-svar (inspelade, påhittade id:n), lokala mappar och
 * tryck mot drag. Inget nät, ingen Wayland, ingen mpv.
 * argv[1] = katalogen med fixtures/. Vyerna dumpas som PPM i build/.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "conf.h"
#include "gesture.h"
#include "jf.h"
#include "localdir.h"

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
		"jellyfin_user_id=0123abcd # efter värdet\n"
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

	/* ~användare expanderas inte; absoluta sökvägar lämnas. */
	CHECK_EQ(mu_conf_parse(&c, "music_dir = ~annan/m", "/home/x"), 0);
	CHECK_STR(c.music_dir, "~annan/m");
	mu_conf_free(&c);

	/* Saknad fil = standardvärden; exempelfilen går att läsa. */
	CHECK_EQ(mu_conf_load(&c, "/finns/inte", "/h"), 0);
	CHECK_STR(c.music_dir, "/h/Musik");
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

int main(int argc, char **argv)
{
	if (argc > 1)
		testdir = argv[1];
	make_tmp();
	test_conf();
	test_jf();
	test_local();
	test_gesture();
	rm_tmp();
	printf("test_musik: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
