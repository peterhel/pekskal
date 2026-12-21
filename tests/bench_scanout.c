/*
 * Mätbänk för en app i helskärm: en liggande app (1280x800 dmabuf, hela bilden skadad varje bild,
 * som RetroArch) på den stående panelen (800x1280), vriden ett kvartsvarv. Klient och skal går i
 * samma tråd och headless-skärmen flippar direkt, så det som mäts är skalets tid per bild: commit
 * (bufferten in i ytan) och målning (vriden till backbufferten). Rör inga enheter utan kort (sist
 * på raden, se nedan), och backbufferten är då vanligt minne och inte en dumb buffer (WC).
 *
 * Källan är kall som standard: klienten tömmer de skrivna raderna ur cachen (clflush) innan den
 * committar, som när GPU:n har skrivit bilden och i915 (Baytrail, utan LLC) tömt cachen vid
 * DMA_BUF_IOCTL_SYNC. Då kostar varje läsning en tur till minnet, som på plattan; kolumnvis läsning
 * syns. Själva tömningen räknas inte (i915 gör den ändå, i båda vägarna). "varm" låter bilden ligga
 * kvar i cachen (som förut). Riktigt okachat eller WC-minne går inte att få utan /dev/dri.
 *
 * Med skala N (som '|skala=N' i applistan) skickar klienten en N gånger mindre buffert (640x400 vid
 * 2), som skalet skalar upp i vridningen: kopian blir N² gånger mindre, målningen skriver lika mycket.
 *
 * Med ett DRM-kort (t.ex. /dev/dri/card1 på plattan) målar skalet i två riktiga dumb buffers i
 * stället för i vanligt minne: på i915 är de write-combined, som skalets backbuffert. Dumb buffers
 * kräver inte DRM-master, så lightdm kan få vara kvar (bänken flippar inte till skärmen, ingen
 * modeset). Utan kort går WC inte att få: på värden mäts bara kachat minne.
 *
 * uclamp_min sätts som i skalet (pk_prio_raise, 1024 = full frekvens när tråden kör). Med 0 klockar
 * schedutil ner de korta målningsskurarna; "-" lämnar den orörd. Klient och skal är samma tråd här.
 *
 * Sist i takt (bilder i takt, 600; 0 = hoppa över): skärmen får en vblank var 16 667:e us och
 * flippen landar vid den första efter målningen, skalet målar i repaint-fönstret (anpassat, som i
 * main, med kopian inräknad och frame-callbacks vid målningen), och klienten committar i NES-takt
 * (60,0988 Hz, bilden ritad i förväg). Klientens fas i perioden vandrar då 28 us per bild, ett
 * helt varv på 600 bilder, så alla faser provas. Skalets repaint-rader skrivs var 100:e bild, och
 * sist hur många commits som visades, missade sin vblank eller skrevs över.
 *
 *   bench_scanout [bilder (600)] [kvartsvarv (1)] [skadade rader (alla)] [kall|varm (kall)] [skala (1)]
 *                 [kort (inget, "-")] [uclamp_min (1024)] [bilder i takt (600)]
 */
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <xf86drm.h>

#include "display.h"
#include "display_priv.h"
#include "prio.h"
#include "repaint.h"
#include "surface.h"
#include "timelog.h"
#include "wl_client.h"
#include "wl_dmabuf.h"
#include "wl_server.h"

#define PANEL_W 800
#define PANEL_H 1280

static struct pk_display *disp;
static struct pk_comp comp;
static struct pk_wl *wl;

static void flush(const void *p, size_t n);

static struct pk_repaint *paced_rp; /* i takt: repaint-fönstret som i main */

static void on_flip(void *data, uint64_t t_us)
{
	(void)data;
	if (paced_rp)
		pk_repaint_flip(paced_rp, t_us);
	pk_wl_flip_done(wl, t_us);
}

static void on_commit(void *data, uint64_t t_us, uint64_t cost_us)
{
	(void)data;
	if (paced_rp)
		pk_repaint_commit(paced_rp, t_us, cost_us);
}

/* I takt: flippen landar när bänken säger till (vid vblank), som på KMS. */
static int paced_flip(struct pk_display *d)
{
	d->pending = true;
	return 0;
}

static void sleep_until(uint64_t t_us)
{
	struct timespec ts = { (time_t)(t_us / 1000000), (long)(t_us % 1000000) * 1000 };
	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL))
		;
}

/* Klienten i takt, i egen tråd som en egen process: ritar nästa bild i förväg och committar
 * den på sin tid. */
struct pacer {
	struct tc *c;
	int w, h, frames, stalls;
	uint64_t first, period;
};

static void *pacer_main(void *arg)
{
	struct pacer *pc = arg;
	uint64_t next = pc->first;
	for (int i = 0; i < pc->frames; i++, next += pc->period) {
		uint32_t *px;
		while (!(px = tc_ring_next(pc->c))) {
			pc->stalls++;
			usleep(500);
			tc_read(pc->c);
		}
		for (long k = 0; k < (long)pc->w * pc->h; k++)
			px[k] = 0x010203u * (uint32_t)(i + 1) & 0xffffff;
		flush(px, (size_t)pc->w * pc->h * 4);
		sleep_until(next);
		tc_ring_commit(pc->c, 0, 0, pc->w, pc->h);
		tc_flush(pc->c);
		tc_read(pc->c);
	}
	return NULL;
}

/*
 * frames commits i NES-takt mot en vblank var PK_REPAINT_PERIOD_US. Skalet gör som main:
 * commit i loopen när den kommer, målning när fönstret öppnar (eller direkt inom det), flip vid
 * nästa vblank. 0 om alla commits visades (utom de takten själv tappar) utan missar.
 */
static int paced(struct tc *c, int W, int H, int frames)
{
	const uint64_t T = PK_REPAINT_PERIOD_US, Tc = 16639; /* 60 Hz; NES 60,0988 Hz */
	struct pk_repaint rp;
	pk_repaint_init(&rp, PK_REPAINT_AUTO, stdout);
	paced_rp = &rp;
	pk_wl_set_commit_cb(wl, on_commit, NULL);
	struct pk_display_ops ops = *disp->ops;
	const struct pk_display_ops *old = disp->ops;
	ops.flip = paced_flip;
	disp->ops = &ops;

	uint64_t v0 = pk_now_us() + 50000, vnext = v0, timer = 0, target = 0;
	pk_repaint_flip(&rp, v0 - T);
	struct pacer pc = { c, W, H, frames, 0, v0 + Tc / 2, Tc };
	pthread_t th;
	if (pthread_create(&th, NULL, pacer_main, &pc))
		return 1;
	const uint64_t end = v0 + (uint64_t)frames * Tc + 4 * T;
	int flips = 0, missed = 0;
	struct pollfd pfd = { pk_wl_fd(wl), POLLIN, 0 };
	for (uint64_t now = pk_now_us(); now < end; now = pk_now_us()) {
		uint64_t ev = timer && timer < vnext ? timer : vnext;
		int64_t wait = ev > now ? (int64_t)(ev - now) : 0;
		struct timespec ts = { (time_t)(wait / 1000000), (long)(wait % 1000000) * 1000 };
		ppoll(&pfd, 1, &ts, NULL);
		now = pk_now_us();
		if (now >= vnext) { /* vblank: en flip som är på väg landar */
			if (pk_display_flip_pending(disp)) {
				flips++;
				missed += target && vnext > target + T / 2;
				pk_display_flip_done(disp, vnext);
			}
			while (vnext <= now)
				vnext += T;
		}
		bool due = timer && now >= timer;
		if (due)
			timer = 0;
		pk_wl_dispatch(wl);
		if (pk_comp_has_damage(&comp) && !pk_display_flip_pending(disp)) {
			now = pk_now_us();
			int64_t w = due ? 0 : pk_repaint_delay(&rp, now);
			if (w > 0) {
				timer = now + (uint64_t)w;
			} else {
				timer = 0;
				pk_comp_paint(&comp, pk_display_back(disp));
				uint64_t done = pk_now_us();
				pk_repaint_paint_time(&rp, done - now);
				pk_repaint_painted(&rp, now);
				target = rp.target;
				pk_display_flip(disp);
				pk_wl_painted(wl, done);
			}
		}
		pk_wl_flush(wl);
	}
	pthread_join(th, NULL);
	/* NES-takten är snabbare än skärmen: så många bilder tappas oavsett. */
	int lost = frames - flips, rate = (int)((uint64_t)frames * (T - Tc) / T);
	printf("  i takt: %d commits (60,1/s), %d flippar, %d missade sin vblank, %d inte visade (takten ger %d), "
	       "fönster %.1f ms, klienten väntade på buffert %d gånger\n",
	       frames, flips, missed, lost, rate, rp.window_us / 1000.0, pc.stalls);
	disp->ops = old;
	pk_wl_set_commit_cb(wl, NULL, NULL);
	paced_rp = NULL;
	return missed || lost > rate + 1;
}

static int no_sync(void *data, int fd, bool start)
{
	(void)data, (void)fd, (void)start;
	return 0;
}

static bool accept_memfd(int fd)
{
	(void)fd;
	return true;
}

static void on_map(void *data, struct wl_client *c, bool mapped)
{
	(void)data, (void)c, (void)mapped;
	pk_surface_set_visible(&comp, PK_SURF_APP, pk_wl_mapped(wl));
}

/* Ett varv: klienten skickar, skalet läser (commit) och målar om något är skadat. */
static void step(struct tc *c, uint64_t *commit_us, uint64_t *paint_us)
{
	tc_flush(c);
	uint64_t t0 = pk_now_us();
	pk_wl_dispatch(wl);
	uint64_t t1 = pk_now_us();
	if (pk_comp_has_damage(&comp) && !pk_display_flip_pending(disp)) {
		pk_comp_paint(&comp, pk_display_back(disp));
		*paint_us = pk_now_us() - t1;
		pk_display_flip(disp);
		pk_wl_painted(wl, pk_now_us());
	}
	*commit_us = t1 - t0;
	pk_wl_flush(wl);
	tc_read(c);
}

/* Töm n byte från p ur alla cachenivåer. */
static void flush(const void *p, size_t n)
{
	for (size_t i = 0; i < n; i += 64)
		__builtin_ia32_clflush((const char *)p + i);
	__builtin_ia32_mfence();
}

/* En dumb buffer w x h på kortet fd, mappad (WC på i915). 0 vid lyckat. */
static int dumb(int fd, int w, int h, struct pk_fb *fb, size_t *size)
{
	struct drm_mode_create_dumb cd = { .width = w, .height = h, .bpp = 32 };
	if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd))
		return -1;
	struct drm_mode_map_dumb md = { .handle = cd.handle };
	if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md))
		return -1;
	void *p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
	if (p == MAP_FAILED)
		return -1;
	memset(p, 0, cd.size);
	*fb = (struct pk_fb){ p, w, h, cd.pitch / 4 };
	*size = cd.size;
	return 0;
}

static double cpu_s(void)
{
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

int main(int argc, char **argv)
{
	int frames = argc > 1 ? atoi(argv[1]) : 600, q = argc > 2 ? atoi(argv[2]) & 3 : 1;
	disp = pk_display_open_headless(PANEL_W, PANEL_H);
	pk_display_set_flip_cb(disp, on_flip, NULL);
	/* Med kort: headless-skärmens två buffertar byts mot dumb buffers (tillbaka före stängningen). */
	struct pk_fb mem[2] = { *pk_display_back(disp), *pk_display_front(disp) }, dumbfb[2];
	size_t dumbfb_size[2];
	const char *card = argc > 6 && strcmp(argv[6], "-") ? argv[6] : NULL;
	const char *uc = argc > 7 ? argv[7] : "1024";
	int uclamp = strcmp(uc, "-") ? atoi(uc) : -1, uc_err = uclamp >= 0 ? pk_prio_uclamp(uclamp, NULL) : 0;
	if (card) {
		int fd = open(card, O_RDWR | O_CLOEXEC);
		if (fd < 0 || dumb(fd, PANEL_W, PANEL_H, &dumbfb[0], &dumbfb_size[0]) ||
		    dumb(fd, PANEL_W, PANEL_H, &dumbfb[1], &dumbfb_size[1])) {
			perror(card);
			return 1;
		}
		*pk_display_back(disp) = dumbfb[0];
		*pk_display_front(disp) = dumbfb[1];
	}
	pk_comp_init(&comp, PANEL_W, PANEL_H);
	pk_comp_set_rot(&comp, q);
	int scale = argc > 5 ? atoi(argv[5]) : 1;
	if (scale < 1 || scale > PK_WL_SCALE_MAX)
		scale = 1;
	const int AW = comp.w, AH = comp.h, W = AW / scale, H = AH / scale; /* appytan, klientens buffert */
	int rows = argc > 3 ? atoi(argv[3]) : H;
	if (rows < 1 || rows > H)
		rows = H;
	bool cold = !(argc > 4 && !strcmp(argv[4], "varm"));
	pk_surface_alloc(&comp, PK_SURF_BG, 0, 0, AW, AH);
	pk_surface_set_visible(&comp, PK_SURF_BG, true);
	pk_surface_alloc(&comp, PK_SURF_APP, 0, 0, AW, AH);
	wl = pk_wl_create(&comp, disp, 136, 217);
	if (!wl)
		return 1;
	pk_wl_set_map_cb(wl, on_map, NULL);
	struct pk_dmabuf_ctx *dma = pk_wl_enable_dmabuf(wl, makedev(226, 128));
	if (!dma)
		return 1;
	pk_dmabuf_set_sync(dma, no_sync, NULL);
	pk_dmabuf_set_check(dma, accept_memfd);

	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv))
		return 1;
	struct wl_client *wc = pk_wl_add_client_fd(wl, sv[0]);
	pk_wl_set_scale(wl, wc, scale);
	pk_wl_show(wl, wc);
	struct tc_state st = { 0 };
	struct tc *c = tc_connect_fd(sv[1], &st);
	uint64_t cu, pu;
	for (int i = 0; i < 20 && !st.globals; i++)
		step(c, &cu, &pu);
	tc_make_toplevel(c);
	for (int i = 0; i < 20 && !st.configures; i++)
		step(c, &cu, &pu);
	if (!st.globals || !st.dmabuf_version || st.cfg_w != W || st.cfg_h != H || tc_ring_create(c, W, H)) {
		fprintf(stderr, "bench_scanout: klienten kom inte igång\n");
		return 1;
	}

	/* Repaint-fönstret skalet skulle välja av de här målningstiderna (anpassat, som standard). */
	struct pk_repaint rp;
	pk_repaint_init(&rp, PK_REPAINT_AUTO, NULL);
	uint64_t sum_c = 0, sum_p = 0, max_c = 0, max_p = 0;
	int n = 0, painted = 0, stalls = 0;
	const int warm = 30;
	double cpu0 = 0;
	uint64_t wall0 = 0;
	uint32_t color = 0;
	for (int f = 0; n < frames && stalls < 1000; f++) {
		uint32_t *px = tc_ring_next(c);
		if (!px) {
			stalls++;
			step(c, &cu, &pu);
			continue;
		}
		/* Bara de skadade raderna skrivs, med en ny färg per bild. */
		color = 0x010203u * (uint32_t)(f + 1) & 0xffffff;
		for (long i = 0; i < (long)W * rows; i++)
			px[i] = color;
		if (cold)
			flush(px, (size_t)W * rows * 4);
		tc_ring_commit(c, 0, 0, W, rows);
		cu = pu = 0;
		step(c, &cu, &pu);
		if (f == warm) {
			cpu0 = cpu_s();
			wall0 = pk_now_us();
		}
		if (f <= warm)
			continue;
		n++;
		painted += pu > 0;
		if (pu)
			pk_repaint_paint_time(&rp, pu);
		sum_c += cu;
		sum_p += pu;
		max_c = cu > max_c ? cu : max_c;
		max_p = pu > max_p ? pu : max_p;
	}
	double wall = (pk_now_us() - wall0) / 1e6, cpu = cpu_s() - cpu0;
	/* Klienten står still (bara frame-callbacks, ingen ny bild): inget ska målas. */
	int idle_paints = 0;
	for (int i = 0; i < 60; i++) {
		tc_frame_commit(c);
		cu = pu = 0;
		step(c, &cu, &pu);
		idle_paints += pu > 0;
	}
	if (!n) {
		fprintf(stderr, "bench_scanout: inga bilder (%d stopp)\n", stalls);
		return 1;
	}
	/* Den sista bilden ska synas: appens (0, 0) på panelen. */
	int x, y;
	pk_comp_to_phys(&comp, 0, 0, &x, &y);
	uint32_t got = *pk_fb_at(pk_display_front(disp), x, y) & 0xffffff;
	double c_ms = sum_c / 1000.0 / n, p_ms = sum_p / 1000.0 / n;
	printf("bench_scanout: %d bilder %dx%d", n, W, H);
	if (scale > 1)
		printf(" uppskalade %dx till %dx%d", scale, AW, AH);
	printf(", %d rader skadade, vridning %d, %s källa%s, %s\n", rows, q, cold ? "kall" : "varm",
	       comp.surf[PK_SURF_APP].src ? ", appens bild visas direkt" : "",
	       card ? "dumb buffers (WC)" : "backbuffert i vanligt minne");
	if (uclamp < 0)
		printf("  uclamp_min orörd (%d)\n", pk_prio_uclamp_get());
	else if (uc_err)
		printf("  uclamp_min %d gick inte: %s\n", uclamp, strerror(-uc_err));
	else
		printf("  uclamp_min %d\n", uclamp);
	printf("  commit   snitt %.3f ms, längst %.3f ms\n", c_ms, max_c / 1000.0);
	printf("  målning  snitt %.3f ms, längst %.3f ms (%d målade)\n", p_ms, max_p / 1000.0, painted);
	printf("  skalet   %.3f ms per bild: högst %.0f bilder/s, %.0f %% av en kärna vid 60 bilder/s\n", c_ms + p_ms,
	       1000.0 / (c_ms + p_ms), (c_ms + p_ms) * 60 / 10);
	printf("  repaint-fönster (anpassat) %.1f ms: målningen startar så långt före vblank\n", rp.window_us / 1000.0);
	printf("  processen (klient + skal) %.0f %% cpu, %.0f bilder/s\n", 100 * cpu / wall, n / wall);
	printf("  utan ny bild: %d målningar på 60 commits\n", idle_paints);
	if (idle_paints) {
		printf("  FEL: skalet målade utan ny bild\n");
		return 1;
	}
	if (got != color) {
		printf("  FEL: panelen visar %06x, väntade %06x\n", got, color);
		return 1;
	}
	int takt = argc > 8 ? atoi(argv[8]) : 600, rc = takt > 0 && paced(c, W, H, takt);
	if (rc)
		printf("  FEL: i takt förlorades bilder (se repaint-raderna)\n");
	tc_disconnect(c);
	pk_wl_destroy(wl);
	pk_comp_finish(&comp);
	if (card) { /* front och back kan ha bytt plats; för free spelar ordningen ingen roll */
		*pk_display_back(disp) = mem[0];
		*pk_display_front(disp) = mem[1];
		munmap(dumbfb[0].px, dumbfb_size[0]);
		munmap(dumbfb[1].px, dumbfb_size[1]);
	}
	pk_display_close(disp);
	return rc;
}
