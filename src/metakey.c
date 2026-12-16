#include "metakey.h"

#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/input.h>

#include "volume.h"

int pk_metakey_open(const char *path, const int *skip, int nskip, FILE *log)
{
	int fd = pk_input_open(path, EV_KEY, KEY_LEFTMETA, skip, nskip, log);
	if (fd < 0) {
		if (log)
			fprintf(log, "pekskal: ingen Windows-knapp utanför pekskärmen\n");
		return -1;
	}
	if (ioctl(fd, EVIOCGRAB, 1) && log)
		fprintf(log, "pekskal: Windows-knappen gick inte att ta (EVIOCGRAB: %s); den används ändå\n",
			strerror(errno));
	return fd;
}

int pk_metakey_read(int fd, bool *dropped, void (*press)(void *data), void *data)
{
	struct input_event ev[16];
	for (;;) {
		ssize_t n = read(fd, ev, sizeof(ev));
		if (n < 0)
			return errno == EAGAIN ? 0 : -1;
		if (n == 0)
			return -1;
		for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++) {
			if (ev[i].type == EV_SYN && ev[i].code == SYN_DROPPED)
				*dropped = true;
			else if (*dropped)
				*dropped = !(ev[i].type == EV_SYN && ev[i].code == SYN_REPORT);
			else if (ev[i].type == EV_KEY && ev[i].code == KEY_LEFTMETA && ev[i].value == 1 && press)
				press(data);
		}
	}
}
