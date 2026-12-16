#include "prio.h"

#include <errno.h>
#include <linux/ioprio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

static int ioprio_set(int prio)
{
	return (int)syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, prio);
}

int pk_prio_io(void)
{
	return (int)syscall(SYS_ioprio_get, IOPRIO_WHO_PROCESS, 0);
}

void pk_prio_raise(int nice, FILE *log)
{
	if (setpriority(PRIO_PROCESS, 0, nice))
		fprintf(log, "pekskal: nice %d: %s\n", nice, strerror(errno));
	if (ioprio_set(IOPRIO_PRIO_VALUE(IOPRIO_CLASS_BE, 0)))
		fprintf(log, "pekskal: ioprio best-effort 0: %s\n", strerror(errno));
}

void pk_prio_reset(void)
{
	/* Att sänka sin egen prioritet får alla; misslyckas något är det inget att göra åt. */
	setpriority(PRIO_PROCESS, 0, 0);
	ioprio_set(IOPRIO_PRIO_VALUE(IOPRIO_CLASS_NONE, 0));
}
