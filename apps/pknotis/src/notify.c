#include "notify.h"

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* key i map ('nyckel=Namn;…'): namnet i out. 0 om den fanns. */
static int lookup(const char *map, const char *key, char *out, size_t size)
{
	size_t klen = strlen(key);
	for (const char *p = map; p && *p;) {
		const char *end = strchr(p, ';'), *eq = strchr(p, '=');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		if (eq && eq < p + len && (size_t)(eq - p) == klen && !strncasecmp(p, key, klen)) {
			size_t n = len - klen - 1;
			if (!n || n >= size)
				return -1;
			memcpy(out, eq + 1, n);
			out[n] = 0;
			return 0;
		}
		p = end ? end + 1 : NULL;
	}
	return -1;
}

static int copy(const char *s, char *out, size_t size)
{
	if (strlen(s) >= size)
		return -1;
	strcpy(out, s);
	return 0;
}

int pn_map(const char *map, const char *forced, const char *app_name, const char *desktop, char *out, size_t size)
{
	if (forced && *forced)
		return copy(forced, out, size);
	if (app_name && *app_name && !lookup(map, app_name, out, size))
		return 0;
	if (desktop && *desktop && !lookup(map, desktop, out, size))
		return 0;
	if (app_name && *app_name)
		return copy(app_name, out, size);
	if (desktop && *desktop)
		return copy(desktop, out, size);
	return -1;
}

/* Längden på ett giltigt UTF-8-tecken i s (1-4), 0 om det inte är giltigt. */
static int utf8_len(const unsigned char *s)
{
	int n = s[0] < 0x80 ? 1 : (s[0] & 0xe0) == 0xc0 && s[0] >= 0xc2 ? 2 : (s[0] & 0xf0) == 0xe0 ? 3 :
		(s[0] & 0xf8) == 0xf0 && s[0] <= 0xf4 ? 4 : 0;
	for (int i = 1; i < n; i++)
		if ((s[i] & 0xc0) != 0x80)
			return 0;
	if ((n == 3 && s[0] == 0xe0 && s[1] < 0xa0) || (n == 3 && s[0] == 0xed && s[1] >= 0xa0) ||
	    (n == 4 && s[0] == 0xf0 && s[1] < 0x90) || (n == 4 && s[0] == 0xf4 && s[1] >= 0x90))
		return 0;
	return n;
}

/* Så många hela tecken av s som ryms i out[n..max); den nya längden. */
static size_t put(char *out, size_t n, size_t max, const char *s, bool no_bar)
{
	const unsigned char *p = (const unsigned char *)s;
	while (*p) {
		int len = utf8_len(p);
		if (n + (len ? (size_t)len : 1) > max)
			break;
		if (!len) {
			out[n++] = '?';
			p++;
		} else if (len == 1) {
			out[n++] = *p < 0x20 || *p == 0x7f ? ' ' : no_bar && *p == '|' ? '/' : (char)*p;
			p++;
		} else {
			memcpy(out + n, p, (size_t)len);
			n += (size_t)len;
			p += len;
		}
	}
	return n;
}

int pn_line(char *out, size_t size, const char *app, const char *title, const char *body)
{
	size_t max = (size < PN_LINE_MAX ? size : PN_LINE_MAX) - 1;
	size_t n = put(out, 0, max, "notify ", false);
	size_t a = put(out, n, max, app, true);
	if (n == a || a - n != strlen(app) || a + 2 > max)
		return -1;
	n = a;
	out[n++] = '|';
	n = put(out, n, max - 1, title ? title : "", true);
	out[n++] = '|';
	n = put(out, n, max, body ? body : "", false);
	out[n] = 0;
	return 0;
}

int pn_exchange(int fd, const char *line, char *reply, size_t size)
{
	size_t len = strlen(line);
	reply[0] = 0;
	if (send(fd, line, len, MSG_NOSIGNAL) != (ssize_t)len) {
		snprintf(reply, size, "send: %s", strerror(errno));
		return -1;
	}
	struct pollfd p = { fd, POLLIN, 0 };
	if (poll(&p, 1, PN_REPLY_MS) <= 0) {
		snprintf(reply, size, "inget svar på %d ms", PN_REPLY_MS);
		return -1;
	}
	ssize_t r = recv(fd, reply, size - 1, MSG_DONTWAIT);
	reply[r > 0 ? r : 0] = 0;
	return strncmp(reply, "ok", 2) ? -1 : 0;
}

int pn_send(const char *path, const char *line, char *reply, size_t size)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(a.sun_path)) {
		snprintf(reply, size, "för lång sökväg");
		return -1;
	}
	strcpy(a.sun_path, path);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		snprintf(reply, size, "%s: %s", path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return -1;
	}
	int r = pn_exchange(fd, line, reply, size);
	close(fd);
	return r;
}
