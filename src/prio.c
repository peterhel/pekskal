#include "prio.h"

#include <errno.h>
#include <linux/ioprio.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

static int ioprio_set(int prio)
{
	return (int)syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, prio);
}

/* sched_setattr(2) med eget namn på strukturen: glibc har den först från 2.41. */
struct attr {
	uint32_t size, policy;
	uint64_t flags;
	int32_t nice;
	uint32_t prio;
	uint64_t runtime, deadline, period;
	uint32_t util_min, util_max;
};
#define FLAG_KEEP_ALL 0x18 /* SCHED_FLAG_KEEP_POLICY | SCHED_FLAG_KEEP_PARAMS */
#define FLAG_UTIL_CLAMP_MIN 0x20

int pk_prio_uclamp(int min, FILE *log)
{
	static bool logged;
	struct attr a = { .size = sizeof(a), .flags = FLAG_KEEP_ALL | FLAG_UTIL_CLAMP_MIN, .util_min = (uint32_t)min };
	if (!syscall(SYS_sched_setattr, 0, &a, 0))
		return 0;
	int err = errno;
	if (log && !logged) {
		logged = true;
		fprintf(log, "pekskal: uclamp_min %d: %s (frekvensen följer bara lasten)\n", min, strerror(err));
	}
	return -err;
}

int pk_prio_uclamp_get(void)
{
	struct attr a = { 0 };
	if (syscall(SYS_sched_getattr, 0, &a, sizeof(a), 0))
		return -1;
	return (int)a.util_min;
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
	pk_prio_uclamp(PK_PRIO_UCLAMP_MIN, log);
}

void pk_prio_reset(void)
{
	/* Att sänka sin egen prioritet får alla; misslyckas något är det inget att göra åt. */
	setpriority(PRIO_PROCESS, 0, 0);
	ioprio_set(IOPRIO_PRIO_VALUE(IOPRIO_CLASS_NONE, 0));
	pk_prio_uclamp(0, NULL);
}
