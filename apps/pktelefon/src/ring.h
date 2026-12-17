/*
 * Ringsignalen medan ett samtal kommer in: en enkel ton till ALSA (standard "default"), utan
 * trådar. PCM:en öppnas icke-blockerande när det börjar ringa och stängs när det slutar, så att
 * baresip har ljudkortet under samtalet. En timer (pt_ring_fd) fyller på bufferten var 100:e ms
 * medan det ringer; i vila är timern av.
 *
 * Mönstret: 1 s ton (800 och 1000 Hz om vartannat, 50 ms var) och 2 s tystnad.
 */
#ifndef PT_RING_H
#define PT_RING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PT_RING_RATE 16000
#define PT_RING_ON_MS 1000
#define PT_RING_OFF_MS 2000

struct pt_ring {
	char *dev;  /* NULL = ingen ljudutgång (tester): bara loggen */
	void *pcm;  /* snd_pcm_t, öppen medan det ringer */
	int tfd;
	bool on;
	unsigned long pos; /* sampel sedan det började ringa */
};

/* Mönstrets n sampel från *pos (mono, S16), och *pos += n. */
void pt_ring_fill(int16_t *out, size_t n, unsigned long *pos);

/* dev: ALSA-enhet, NULL = ingen. -1 om timern inte går att skapa. */
int pt_ring_init(struct pt_ring *r, const char *dev);
void pt_ring_finish(struct pt_ring *r);
void pt_ring_set(struct pt_ring *r, bool on);
int pt_ring_fd(const struct pt_ring *r);
/* Timern är läsbar: fyll på. */
void pt_ring_dispatch(struct pt_ring *r);

#endif
