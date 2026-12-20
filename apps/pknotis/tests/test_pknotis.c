/*
 * Värdtester för pknotis: namnet i applistan (PKNOTIS_MAP, PKNOTIS_APP, desktop-entry), raden till
 * skalet (styrtecken, '|', kapning i UTF-8), utbytet med skalet över en socketpair, D-Bus-metoderna
 * utan buss (meddelanden byggda med libdbus, skalet en socketpair), och sist hela pknotis på en
 * egen sessionsbuss (dbus-run-session, tests/dbus.sh) mot ett falskt skal på en unix-socket. Den
 * sista hoppas över om bussen eller socketen inte går att skapa (sandlådan).
 *
 *   test_pknotis TESTKATALOG PKNOTIS
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "notify.h"
#include "server.h"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

#define CHECK_STR(a, b)                                                                          \
	do {                                                                                     \
		const char *_a = (a), *_b = (b);                                                 \
		checks++;                                                                        \
		if (strcmp(_a, _b)) {                                                            \
			failed++;                                                                \
			fprintf(stderr, "%s:%d: FEL: '%s', väntade '%s'\n", __FILE__, __LINE__, _a, _b); \
		}                                                                                \
	} while (0)

static void test_map(void)
{
	char out[64];
	const char *map = "NeoChat=Chatt; org.kde.neochat=Chatt;Thunderbird=E-post";
	CHECK(pn_map(map, NULL, "neochat", NULL, out, sizeof(out)) == 0);
	CHECK_STR(out, "Chatt");
	CHECK(pn_map(map, "", "Thunderbird", NULL, out, sizeof(out)) == 0);
	CHECK_STR(out, "E-post");
	/* Bara första nyckeln i en post: ' org.kde.neochat' med mellanslaget träffar inte. */
	CHECK(pn_map(map, NULL, "", "org.kde.neochat", out, sizeof(out)) == 0);
	CHECK_STR(out, "org.kde.neochat");
	CHECK(pn_map("a=Chatt;org.kde.neochat=Chatt", NULL, "", "org.kde.neochat", out, sizeof(out)) == 0);
	CHECK_STR(out, "Chatt");
	/* app_name går före desktop-entry; utan träff är app_name namnet. */
	CHECK(pn_map("x=Post;y=Chatt", NULL, "x", "y", out, sizeof(out)) == 0);
	CHECK_STR(out, "Post");
	CHECK(pn_map(map, NULL, "Webb", "firefox", out, sizeof(out)) == 0);
	CHECK_STR(out, "Webb");
	CHECK(pn_map(NULL, NULL, NULL, "firefox", out, sizeof(out)) == 0);
	CHECK_STR(out, "firefox");
	/* PKNOTIS_APP tvingar. */
	CHECK(pn_map(map, "Chatt", "Thunderbird", NULL, out, sizeof(out)) == 0);
	CHECK_STR(out, "Chatt");
	CHECK(pn_map(map, NULL, "", NULL, out, sizeof(out)) == -1);
	CHECK(pn_map(NULL, NULL, NULL, NULL, out, sizeof(out)) == -1);
	CHECK(pn_map("a=", NULL, "a", NULL, out, sizeof(out)) == 0); /* tomt namn: som utan karta */
	CHECK_STR(out, "a");
	CHECK(pn_map(NULL, NULL, "en-mycket-lång-appnamn-som-inte-ryms-här-alls-nej", NULL, out, 16) == -1);
}

static void test_line(void)
{
	char out[PN_LINE_MAX];
	CHECK(pn_line(out, sizeof(out), "Chatt", "Anna", "Hej!") == 0);
	CHECK_STR(out, "notify Chatt|Anna|Hej!");
	/* '|' i APP och RUBRIK blir '/', i texten står det kvar; styrtecken blir mellanslag. */
	CHECK(pn_line(out, sizeof(out), "A|B", "x|y\tz", "rad 1\nrad 2 | b\x7f") == 0);
	CHECK_STR(out, "notify A/B|x/y z|rad 1 rad 2 | b ");
	CHECK(pn_line(out, sizeof(out), "Chatt", NULL, NULL) == 0);
	CHECK_STR(out, "notify Chatt||");
	/* Ogiltig UTF-8 blir '?'. */
	CHECK(pn_line(out, sizeof(out), "Chatt", "\xff", "a\xc3(b") == 0);
	CHECK_STR(out, "notify Chatt|?|a?(b");
	CHECK(pn_line(out, sizeof(out), "", "a", "b") == -1);
	/* För långt: texten kapas först, och aldrig mitt i ett tecken. */
	char body[1200] = "", title[1200] = "";
	for (int i = 0; i < 500; i++)
		strcat(body, "å");
	CHECK(pn_line(out, sizeof(out), "Chatt", "Anna", body) == 0);
	CHECK(strlen(out) <= PN_LINE_MAX - 1 && strlen(out) >= PN_LINE_MAX - 2);
	CHECK(!strncmp(out, "notify Chatt|Anna|åå", strlen("notify Chatt|Anna|åå")));
	CHECK(strlen(out) % 2 == 0); /* 'notify Chatt|Anna|' är 18 byte, sedan bara hela å (2 byte) */
	for (int i = 0; i < 500; i++)
		strcat(title, "ö");
	CHECK(pn_line(out, sizeof(out), "Chatt", title, body) == 0);
	CHECK(strlen(out) <= PN_LINE_MAX - 1 && out[strlen(out) - 1] == '|'); /* rubriken kapad, ingen text */
	char app[600];
	memset(app, 'a', sizeof(app) - 1);
	app[sizeof(app) - 1] = 0;
	CHECK(pn_line(out, sizeof(out), app, "x", "y") == -1);
}

static void test_exchange(void)
{
	int sv[2];
	char reply[128], got[PN_LINE_MAX];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) == 0);
	CHECK(send(sv[1], "ok visas Chatt", 14, 0) == 14); /* svaret ligger redan där */
	CHECK(pn_exchange(sv[0], "notify Chatt|a|b", reply, sizeof(reply)) == 0);
	CHECK_STR(reply, "ok visas Chatt");
	ssize_t n = recv(sv[1], got, sizeof(got) - 1, MSG_DONTWAIT);
	got[n > 0 ? n : 0] = 0;
	CHECK_STR(got, "notify Chatt|a|b");
	CHECK(send(sv[1], "fel ingen app X", 15, 0) == 15);
	CHECK(pn_exchange(sv[0], "notify X|a|b", reply, sizeof(reply)) == -1);
	CHECK_STR(reply, "fel ingen app X");
	recv(sv[1], got, sizeof(got), MSG_DONTWAIT);
	/* Inget svar: efter PN_REPLY_MS. */
	CHECK(pn_exchange(sv[0], "notify X|a|b", reply, sizeof(reply)) == -1);
	CHECK(strstr(reply, "inget svar") != NULL);
	close(sv[1]);
	CHECK(pn_exchange(sv[0], "notify X|a|b", reply, sizeof(reply)) == -1);
	close(sv[0]);
	CHECK(pn_send("/finns/inte/wake.sock", "notify X|a|b", reply, sizeof(reply)) == -1);
	CHECK(reply[0] != 0);
}

/* pn_handle som på bussen: ett anrop har ett serienummer (annars går det inte att svara på). */
static DBusMessage *handle(struct pn_server *s, DBusMessage *call, DBusMessage **sig)
{
	static dbus_uint32_t serial;
	dbus_message_set_serial(call, ++serial);
	return pn_handle(s, call, sig);
}

/* Notify(susssasa{sv}i) med hinten desktop-entry om desktop inte är NULL. */
static DBusMessage *notify_call(const char *app, dbus_uint32_t replaces, const char *summary, const char *body,
				const char *desktop)
{
	DBusMessage *m = dbus_message_new_method_call(PN_NAME, PN_PATH, PN_NAME, "Notify");
	DBusMessageIter it, arr, dict, kv, var;
	const char *icon = "", *act[] = { "default", "Öppna" }, *key = "desktop-entry", *ukey = "urgency";
	dbus_int32_t expire = -1;
	unsigned char urgency = 2;
	dbus_message_iter_init_append(m, &it);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &app);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &replaces);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &icon);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &summary);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &body);
	dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
	for (int i = 0; i < 2; i++)
		dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &act[i]);
	dbus_message_iter_close_container(&it, &arr);
	dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &kv);
	dbus_message_iter_append_basic(&kv, DBUS_TYPE_STRING, &ukey);
	dbus_message_iter_open_container(&kv, DBUS_TYPE_VARIANT, "y", &var);
	dbus_message_iter_append_basic(&var, DBUS_TYPE_BYTE, &urgency);
	dbus_message_iter_close_container(&kv, &var);
	dbus_message_iter_close_container(&dict, &kv);
	if (desktop) {
		dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &kv);
		dbus_message_iter_append_basic(&kv, DBUS_TYPE_STRING, &key);
		dbus_message_iter_open_container(&kv, DBUS_TYPE_VARIANT, "s", &var);
		dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &desktop);
		dbus_message_iter_close_container(&kv, &var);
		dbus_message_iter_close_container(&dict, &kv);
	}
	dbus_message_iter_close_container(&it, &dict);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &expire);
	return m;
}

/* Notify genom pn_handle med skalet på sv[1] (svaret shell läggs dit först); id:t, raden i got. */
static dbus_uint32_t run_notify(struct pn_server *s, int shell, const char *answer, DBusMessage *call, char *got,
				size_t size)
{
	if (answer)
		send(shell, answer, strlen(answer), 0);
	DBusMessage *sig, *r = handle(s, call, &sig);
	dbus_message_unref(call);
	dbus_uint32_t id = 0;
	CHECK(r && !sig && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
	CHECK(r && dbus_message_get_args(r, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID));
	if (r)
		dbus_message_unref(r);
	ssize_t n = recv(shell, got, size - 1, MSG_DONTWAIT);
	got[n > 0 ? n : 0] = 0;
	return id;
}

static void test_server(void)
{
	int sv[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) == 0);
	char *logtext = NULL, got[PN_LINE_MAX];
	size_t loglen = 0;
	FILE *log = open_memstream(&logtext, &loglen);
	struct pn_server s = { .sock = "/finns/inte", .map = "NeoChat=Chatt;org.kde.neochat=Chatt", .fd = sv[0],
			       .log = log };

	/* Notify: namnet ur kartan, id:n i tur och ordning, replaces_id står kvar. */
	CHECK(run_notify(&s, sv[1], "ok visas Chatt", notify_call("NeoChat", 0, "Anna", "hemlig text", NULL), got,
			 sizeof(got)) == 1);
	CHECK_STR(got, "notify Chatt|Anna|hemlig text");
	CHECK(run_notify(&s, sv[1], "ok visas Chatt", notify_call("", 0, "Bo", "a|b", "org.kde.neochat"), got,
			 sizeof(got)) == 2);
	CHECK_STR(got, "notify Chatt|Bo|a|b");
	CHECK(run_notify(&s, sv[1], "ok tyst Post", notify_call("Post", 7, "Faktura", "", NULL), got, sizeof(got)) == 7);
	CHECK_STR(got, "notify Post|Faktura|");
	/* Skalet svarar fel eller inte alls: id ändå. Ingen app alls: inget till skalet. */
	CHECK(run_notify(&s, sv[1], "fel ingen app Okänd", notify_call("Okänd", 0, "x", "y", NULL), got,
			 sizeof(got)) == 3);
	CHECK(run_notify(&s, sv[1], NULL, notify_call("", 0, "Ingen", "z", NULL), got, sizeof(got)) == 4);
	CHECK_STR(got, "");
	s.forced = "Chatt";
	CHECK(run_notify(&s, sv[1], "ok visas Chatt", notify_call("Post", 0, "Tvingad", "", NULL), got, sizeof(got)) == 5);
	CHECK_STR(got, "notify Chatt|Tvingad|");
	s.forced = NULL;
	s.last_id = UINT32_MAX; /* varvet runt hoppar över 0 */
	CHECK(run_notify(&s, sv[1], "ok", notify_call("Post", 0, "r", "", NULL), got, sizeof(got)) == 1);
	/* Loggen: app, rubrik och svaret, aldrig texten. */
	fflush(log);
	CHECK(strstr(logtext, "Anna") && strstr(logtext, "ok visas Chatt") && strstr(logtext, "fel ingen app Okänd"));
	CHECK(strstr(logtext, "Ingen") && strstr(logtext, "ingen app att visa den i"));
	CHECK(!strstr(logtext, "hemlig") && !strstr(logtext, "a|b"));

	/* Fel signatur: InvalidArgs. */
	DBusMessage *sig, *r, *call = dbus_message_new_method_call(PN_NAME, PN_PATH, PN_NAME, "Notify");
	const char *str = "x";
	dbus_message_append_args(call, DBUS_TYPE_STRING, &str, DBUS_TYPE_INVALID);
	r = handle(&s, call, &sig);
	CHECK(r && dbus_message_is_error(r, DBUS_ERROR_INVALID_ARGS));
	dbus_message_unref(r);
	dbus_message_unref(call);

	/* GetCapabilities: ['body']. */
	call = dbus_message_new_method_call(PN_NAME, PN_PATH, PN_NAME, "GetCapabilities");
	r = handle(&s, call, &sig);
	char **caps = NULL;
	int ncaps = 0;
	CHECK(r && dbus_message_get_args(r, NULL, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING, &caps, &ncaps, DBUS_TYPE_INVALID));
	CHECK(ncaps == 1 && caps && !strcmp(caps[0], "body"));
	dbus_free_string_array(caps);
	dbus_message_unref(r);
	dbus_message_unref(call);

	/* GetServerInformation. */
	call = dbus_message_new_method_call(PN_NAME, PN_PATH, PN_NAME, "GetServerInformation");
	r = handle(&s, call, &sig);
	const char *a, *b, *c, *d;
	CHECK(r && dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &a, DBUS_TYPE_STRING, &b, DBUS_TYPE_STRING, &c,
					 DBUS_TYPE_STRING, &d, DBUS_TYPE_INVALID));
	CHECK(r && !strcmp(a, "pknotis") && !strcmp(b, "pekskal") && !strcmp(d, "1.2"));
	dbus_message_unref(r);
	dbus_message_unref(call);

	/* CloseNotification: tomt svar och NotificationClosed(id, 3). */
	call = dbus_message_new_method_call(PN_NAME, PN_PATH, PN_NAME, "CloseNotification");
	dbus_uint32_t id = 7, rid, reason;
	dbus_message_append_args(call, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
	r = handle(&s, call, &sig);
	CHECK(r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
	CHECK(sig && dbus_message_is_signal(sig, PN_NAME, "NotificationClosed"));
	CHECK(sig && dbus_message_get_args(sig, NULL, DBUS_TYPE_UINT32, &rid, DBUS_TYPE_UINT32, &reason, DBUS_TYPE_INVALID) &&
	      rid == 7 && reason == 3);
	dbus_message_unref(r);
	if (sig)
		dbus_message_unref(sig);
	dbus_message_unref(call);

	/* Introspect, okänd metod, annan sökväg. */
	call = dbus_message_new_method_call(PN_NAME, PN_PATH, DBUS_INTERFACE_INTROSPECTABLE, "Introspect");
	r = handle(&s, call, &sig);
	const char *xml;
	CHECK(r && dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID) &&
	      strstr(xml, "<method name=\"Notify\">") && strstr(xml, "a{sv}"));
	dbus_message_unref(r);
	dbus_message_unref(call);
	call = dbus_message_new_method_call(PN_NAME, PN_PATH, PN_NAME, "Hopp");
	r = handle(&s, call, &sig);
	CHECK(r && dbus_message_is_error(r, DBUS_ERROR_UNKNOWN_METHOD));
	dbus_message_unref(r);
	dbus_message_unref(call);
	call = dbus_message_new_method_call(PN_NAME, "/annan", PN_NAME, "GetCapabilities");
	CHECK(handle(&s, call, &sig) == NULL);
	dbus_message_unref(call);

	fclose(log);
	free(logtext);
	close(sv[0]);
	close(sv[1]);
}

/* Hela pknotis på en egen buss mot ett falskt skal. Hoppas över utan unix-socket eller buss. */
static void test_bus(const char *dir, const char *pknotis)
{
	const char *tmp = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
	char path[108], logpath[256], script[512];
	snprintf(path, sizeof(path), "%s/pknotis-wake-%d.sock", tmp, (int)getpid());
	snprintf(logpath, sizeof(logpath), "%s/pknotis-test-%d.log", tmp, (int)getpid());
	snprintf(script, sizeof(script), "%s/dbus.sh", dir);
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
	unlink(path);
	int lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (lfd < 0 || bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) || listen(lfd, 4)) {
		printf("hoppas över: pknotis på bussen (unix-socket: %s)\n", strerror(errno));
		if (lfd >= 0)
			close(lfd);
		return;
	}
	pid_t pid = fork();
	if (pid == 0) {
		setenv("PEKSKAL_WAKE_SOCK", path, 1);
		setenv("PKNOTIS_MAP", "NeoChat=Chatt;org.kde.neochat=Chatt", 1);
		unsetenv("PKNOTIS_APP");
		execlp("dbus-run-session", "dbus-run-session", "--", "sh", script, pknotis, logpath, (char *)NULL);
		_exit(77);
	}
	char lines[8][PN_LINE_MAX + 1];
	int nlines = 0, status = -1;
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			break;
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		if (t.tv_sec - t0.tv_sec > 20) {
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
			status = -1;
			break;
		}
		struct pollfd p = { lfd, POLLIN, 0 };
		if (poll(&p, 1, 100) <= 0)
			continue;
		int fd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
		if (fd < 0)
			continue;
		struct pollfd q = { fd, POLLIN, 0 };
		char buf[PN_LINE_MAX + 1];
		ssize_t n = poll(&q, 1, 1000) > 0 ? recv(fd, buf, sizeof(buf) - 1, 0) : -1;
		buf[n > 0 ? n : 0] = 0;
		if (nlines < 8)
			snprintf(lines[nlines++], sizeof(lines[0]), "%s", buf);
		const char *ans = strncmp(buf, "notify Chatt|", 13) ? "ok tyst Post" : "ok visas Chatt";
		send(fd, ans, strlen(ans), MSG_NOSIGNAL);
		close(fd);
	}
	close(lfd);
	unlink(path);
	unlink(logpath);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 77) {
		printf("hoppas över: pknotis på bussen (dbus-run-session eller gdbus saknas)\n");
		return;
	}
	/* dbus-run-session som inte får starta bussen (sandlådan) avslutar med 1 utan att ha kört
	 * skriptet: då har inga rader kommit. */
	if (!nlines && WIFEXITED(status) && WEXITSTATUS(status) != 0) {
		printf("hoppas över: pknotis på bussen (bussen startade inte)\n");
		return;
	}
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	CHECK(nlines == 3);
	CHECK_STR(nlines > 0 ? lines[0] : "", "notify Chatt|Anna|hemlig text");
	CHECK_STR(nlines > 1 ? lines[1] : "", "notify Chatt|Rubrik|x|y");
	CHECK_STR(nlines > 2 ? lines[2] : "", "notify Post|Faktura|");
	printf("pknotis på bussen: %d rader till skalet\n", nlines);
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "användning: test_pknotis TESTKATALOG PKNOTIS\n");
		return 2;
	}
	test_map();
	test_line();
	test_exchange();
	test_server();
	test_bus(argv[1], argv[2]);
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller (pknotis)\n", checks);
	return 0;
}
