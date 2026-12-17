#include "ring.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <alsa/asoundlib.h>

#define PERIOD_MS 100
#define LATENCY_US 300000
#define AMP 9000

void pt_ring_fill(int16_t *out, size_t n, unsigned long *pos)
{
	const unsigned long on = PT_RING_RATE / 1000 * PT_RING_ON_MS,
			    cycle = on + PT_RING_RATE / 1000 * PT_RING_OFF_MS, half = PT_RING_RATE / 20;
	for (size_t i = 0; i < n; i++, (*pos)++) {
		unsigned long p = *pos % cycle;
		if (p >= on) {
			out[i] = 0;
			continue;
		}
		double f = (p / half) % 2 ? 1000 : 800;
		out[i] = (int16_t)(AMP * sin(2 * M_PI * f * p / PT_RING_RATE));
	}
}

int pt_ring_init(struct pt_ring *r, const char *dev)
{
	*r = (struct pt_ring){ .dev = dev ? strdup(dev) : NULL };
	r->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	return r->tfd < 0 ? -1 : 0;
}

static void top_up(struct pt_ring *r)
{
	snd_pcm_t *pcm = r->pcm;
	int16_t buf[PT_RING_RATE / 4];
	for (int tries = 0; tries < 4; tries++) {
		snd_pcm_sframes_t avail = snd_pcm_avail_update(pcm);
		if (avail < 0) {
			if (snd_pcm_recover(pcm, (int)avail, 1) < 0)
				return;
			continue;
		}
		if (avail == 0)
			return;
		size_t n = (size_t)avail < sizeof(buf) / sizeof(buf[0]) ? (size_t)avail : sizeof(buf) / sizeof(buf[0]);
		unsigned long pos = r->pos;
		pt_ring_fill(buf, n, &pos);
		snd_pcm_sframes_t w = snd_pcm_writei(pcm, buf, n);
		if (w < 0) {
			if (w == -EAGAIN || snd_pcm_recover(pcm, (int)w, 1) < 0)
				return;
			continue;
		}
		r->pos += w;
	}
}

static void open_pcm(struct pt_ring *r)
{
	snd_pcm_t *pcm;
	int e = snd_pcm_open(&pcm, r->dev, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
	if (e < 0) {
		fprintf(stderr, "pktelefon: ringsignalen: kan inte öppna %s: %s\n", r->dev, snd_strerror(e));
		return;
	}
	e = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 1, PT_RING_RATE, 1,
			       LATENCY_US);
	if (e < 0) {
		fprintf(stderr, "pktelefon: ringsignalen: %s: %s\n", r->dev, snd_strerror(e));
		snd_pcm_close(pcm);
		return;
	}
	r->pcm = pcm;
}

void pt_ring_set(struct pt_ring *r, bool on)
{
	if (on == r->on)
		return;
	r->on = on;
	fprintf(stderr, "pktelefon: ringsignal %s\n", on ? "på" : "av");
	struct itimerspec it = { 0 };
	if (on) {
		r->pos = 0;
		if (r->dev)
			open_pcm(r);
		if (r->pcm) {
			top_up(r);
			it.it_value.tv_nsec = it.it_interval.tv_nsec = PERIOD_MS * 1000000L;
		}
	} else if (r->pcm) {
		snd_pcm_drop(r->pcm);
		snd_pcm_close(r->pcm);
		r->pcm = NULL;
	}
	timerfd_settime(r->tfd, 0, &it, NULL);
}

int pt_ring_fd(const struct pt_ring *r)
{
	return r->tfd;
}

void pt_ring_dispatch(struct pt_ring *r)
{
	uint64_t ticks;
	if (read(r->tfd, &ticks, sizeof(ticks)) > 0 && r->pcm)
		top_up(r);
}

void pt_ring_finish(struct pt_ring *r)
{
	pt_ring_set(r, false);
	if (r->tfd >= 0)
		close(r->tfd);
	free(r->dev);
	r->tfd = -1;
	r->dev = NULL;
}
