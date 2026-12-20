/*
 * pkctl: ett kommando till skalets kontrollsocket och svaret på stdout. Kräver root (sudo).
 *   pkctl [-s SOCKET] KOMMANDO [ARG …]     t.ex. pkctl shot, pkctl tap 400 600, pkctl key hej\n,
 *                                          pkctl key '\{ctrl+f5}', pkctl key-meta
 * Argumenten skickas ihop med mellanslag. shot med en relativ FIL får den här katalogen framför.
 * Slutstatus: 0 'ok …', 1 'fel …', 2 om skalet inte gick att nå eller inte svarade.
 *
 * Som pkopen eller xdg-open (en länk till pkctl): 'open URL' till väckningssocketen, som
 * appanvändaren når utan root. Skalet öppnar länken i appen med '|länk' (Webb).
 *   pkopen [-s SOCKET] URL|FIL         en fil som finns blir file:// med hela sökvägen
 */
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "ctl.h"

#define TIMEOUT_MS (PK_CTL_DRAG_MAX_MS + 5000) /* ett drag får ta sin tid */

static int usage(void)
{
	fprintf(stderr, "användning: pkctl [-s SOCKET (%s)] KOMMANDO [ARG …]\n"
			"  shot [-ppm] [FIL]  tap [-app] X Y  drag X1 Y1 X2 Y2 MS  key TEXT  key-meta  vol N\n"
			"  back  show NAMN  close NAMN  apps  state  power short|long  screen\n"
			"  restart-shell  restart-audio  sleep-state  wifi-state  lab on|off|state  wake APPID [hög]\n"
			"  rotate auto|0|90|180|270|state  open URL  notify APP|RUBRIK|TEXT\n"
			"key: \\n enter, \\b radera, \\{esc} \\{f5} \\{ctrl+f5} … till appen\n", PK_CTL_DEFAULT);
	return 2;
}

static int usage_open(const char *me)
{
	fprintf(stderr, "användning: %s [-s SOCKET (%s)] URL|FIL\n", me, PK_CTL_WAKE_DEFAULT);
	return 2;
}

/* Lägg till s (och ett mellanslag före om det inte är först). -1 om raden blir för lång. */
static int append(char *line, size_t *n, const char *s)
{
	int r = snprintf(line + *n, PK_CTL_LINE_MAX - *n, "%s%s", *n ? " " : "", s);
	if (r < 0 || (size_t)r >= PK_CTL_LINE_MAX - *n)
		return -1;
	*n += (size_t)r;
	return 0;
}

int main(int argc, char **argv)
{
	const char *me = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
	bool open = !strcmp(me, "pkopen") || !strcmp(me, "xdg-open");
	const char *path = open ? PK_CTL_WAKE_DEFAULT : PK_CTL_DEFAULT;
	int i = 1;
	if (i + 1 < argc && !strcmp(argv[i], "-s")) {
		path = argv[i + 1];
		i += 2;
	}
	if (i >= argc || !strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
		return open ? usage_open(me) : usage();

	char line[PK_CTL_LINE_MAX];
	size_t n = 0;
	char file[PATH_MAX + 8];
	if (open) {
		if (i + 1 != argc)
			return usage_open(me);
		char real[PATH_MAX];
		const char *url = argv[i];
		if (!strstr(url, "://") && realpath(url, real)) {
			snprintf(file, sizeof(file), "file://%s", real);
			url = file;
		}
		if (append(line, &n, "open") || append(line, &n, url)) {
			fprintf(stderr, "%s: för lång länk\n", me);
			return 2;
		}
		i = argc;
	}
	/* key -: texten från stdin (ett lösenord syns då inte i ps); \ dubblas, inga styrtecken. */
	if (!open && i + 2 == argc && !strcmp(argv[i], "key") && !strcmp(argv[i + 1], "-")) {
		char text[PK_CTL_LINE_MAX];
		size_t len = fread(text, 1, sizeof(text) - 1, stdin);
		if (len && text[len - 1] == '\n')
			len--;
		n = (size_t)snprintf(line, sizeof(line), "key ");
		for (size_t k = 0; k < len; k++) {
			unsigned char ch = (unsigned char)text[k];
			if (ch < 0x20 || ch == 0x7f) {
				fprintf(stderr, "pkctl: key -: styrtecken i texten\n");
				return 2;
			}
			if (n + 3 >= sizeof(line)) {
				fprintf(stderr, "pkctl: kommandot är längre än %d tecken\n", PK_CTL_LINE_MAX - 1);
				return 2;
			}
			if (ch == '\\')
				line[n++] = '\\';
			line[n++] = (char)ch;
		}
		line[n] = 0;
		explicit_bzero(text, sizeof(text));
		i = argc;
	}
	bool shot = i < argc && !strcmp(argv[i], "shot");
	for (; i < argc; i++) {
		char abs[PK_CTL_LINE_MAX], cwd[PK_CTL_LINE_MAX];
		const char *a = argv[i];
		if (shot && n && a[0] != '/' && a[0] != '-') {
			if (!getcwd(cwd, sizeof(cwd)) || snprintf(abs, sizeof(abs), "%s/%s", cwd, a) >= (int)sizeof(abs)) {
				fprintf(stderr, "pkctl: för lång sökväg\n");
				return 2;
			}
			a = abs;
		}
		if (append(line, &n, a)) {
			fprintf(stderr, "pkctl: kommandot är längre än %d tecken\n", PK_CTL_LINE_MAX - 1);
			return 2;
		}
	}

	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path)) {
		fprintf(stderr, "pkctl: för lång sökväg till socketen\n");
		return 2;
	}
	memcpy(addr.sun_path, path, strlen(path) + 1);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof(addr))) {
		fprintf(stderr, "pkctl: %s: %s%s\n", path, strerror(errno),
			errno == EACCES ? " (kör som root)" : errno == ENOENT ? " (kör skalet?)" : "");
		return 2;
	}
	if (send(fd, line, n, MSG_NOSIGNAL) != (ssize_t)n) {
		fprintf(stderr, "pkctl: send: %s\n", strerror(errno));
		return 2;
	}
	struct pollfd p = { fd, POLLIN, 0 };
	char reply[PK_CTL_REPLY_MAX + 1];
	ssize_t r = -1;
	int ready;
	while ((ready = poll(&p, 1, TIMEOUT_MS)) < 0 && errno == EINTR)
		;
	if (ready > 0)
		r = recv(fd, reply, sizeof(reply) - 1, 0);
	close(fd);
	if (r <= 0) {
		fprintf(stderr, "pkctl: %s\n", ready == 0 ? "inget svar" : r == 0 ? "skalet stängde utan svar" : strerror(errno));
		return 2;
	}
	reply[r] = 0;
	printf("%s\n", reply);
	return !strncmp(reply, "ok", 2) ? 0 : 1;
}
