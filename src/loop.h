/*
 * Händelseloopen: poll() över en liten fd-lista. drm, pekskärm och signalfd läggs in av main;
 * steg 3 lägger in wayland-fd:n på samma sätt. Ingen sömn: allt väcks av en fd.
 */
#ifndef PK_LOOP_H
#define PK_LOOP_H

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

#define PK_LOOP_MAX_FDS 24 /* skalets tio, kontrollsocketens upp till sex, och marginal */

typedef void (*pk_fd_cb)(void *data, int fd, short revents);
/* Körs före varje poll(); här ritar och flippar main om något är skadat. */
typedef void (*pk_prepare_cb)(void *data);

struct pk_loop {
	struct {
		int fd;
		pk_fd_cb cb;
		void *data;
	} src[PK_LOOP_MAX_FDS];
	int n;
	pk_prepare_cb prepare;
	void *prepare_data;
	volatile sig_atomic_t quit; /* får sättas från en signalhanterare */
	int wake_ms;          /* prepare får sätta: poll väntar högst så länge, -1 = utan gräns; ett varv */
	uint64_t woke_us;     /* senaste poll-retur, 0 = ingen än */
	uint64_t busy_max_us; /* längsta tid från poll-retur till nästa poll; den som läser nollställer */
	uint64_t skip_us;     /* prepare får sätta: tid som inte räknas i varvet (loggskrivning); ett varv */
};

void pk_loop_init(struct pk_loop *l);
/* Pollas efter POLLIN; cb får revents (även POLLHUP/POLLERR). -1 om listan är full. */
int pk_loop_add(struct pk_loop *l, int fd, pk_fd_cb cb, void *data);
void pk_loop_remove(struct pk_loop *l, int fd);
void pk_loop_set_prepare(struct pk_loop *l, pk_prepare_cb cb, void *data);
/* Är någon fd läsbar just nu (poll med timeout 0)? */
bool pk_loop_pending(const struct pk_loop *l);
/* Ett varv: prepare, poll (timeout_ms, -1 = vänta), kör callbacks. -1 vid fel. */
int pk_loop_once(struct pk_loop *l, int timeout_ms);
/* Kör tills quit sätts. */
int pk_loop_run(struct pk_loop *l);

#endif
