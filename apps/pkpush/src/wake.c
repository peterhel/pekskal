#include "wake.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int pp_wake_exchange(int fd, const char *app, bool high, char *reply, size_t size)
{
	char line[128];
	int n = snprintf(line, sizeof(line), "wake %s%s", app, high ? " hög" : "");
	reply[0] = 0;
	if (n >= (int)sizeof(line) || send(fd, line, (size_t)n, MSG_NOSIGNAL) != n) {
		snprintf(reply, size, "send: %s", strerror(errno));
		return -1;
	}
	struct pollfd p = { fd, POLLIN, 0 };
	if (poll(&p, 1, PP_WAKE_REPLY_MS) <= 0) {
		snprintf(reply, size, "inget svar på %d ms", PP_WAKE_REPLY_MS);
		return -1;
	}
	ssize_t r = recv(fd, reply, size - 1, MSG_DONTWAIT);
	reply[r > 0 ? r : 0] = 0;
	return strncmp(reply, "ok", 2) ? -1 : 0;
}

int pp_wake_send(const char *path, const char *app, bool high, FILE *log)
{
	if (!path || !*path)
		return 0;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(a.sun_path))
		return -1;
	strcpy(a.sun_path, path);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		fprintf(log, "pkpush: skalet (%s): %s\n", path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return -1;
	}
	char reply[256];
	int r = pp_wake_exchange(fd, app, high, reply, sizeof(reply));
	close(fd);
	fprintf(log, "pkpush: wake %s%s: %s\n", app, high ? " hög" : "", reply);
	return r;
}
