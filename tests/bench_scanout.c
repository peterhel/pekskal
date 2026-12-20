/*
 * Mätbänk för en app i helskärm: en liggande app (1280x800 dmabuf, hela bilden skadad varje bild,
 * som RetroArch) på den stående panelen (800x1280), vriden ett kvartsvarv. Klient och skal går i
 * samma tråd och headless-skärmen flippar direkt, så det som mäts är skalets tid per bild: commit
 * (bufferten in i ytan) och målning (vriden till backbufferten). Rör inga enheter, så den kan köras
 * på plattan också; där är backbufferten ändå vanligt minne och inte en dumb buffer (WC).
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
 *   bench_scanout [bilder (600)] [kvartsvarv (1)] [skadade rader (alla)] [kall|varm (kall)] [skala (1)]
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "display.h"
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

static void on_flip(void *data, uint64_t t_us)
{
	(void)data;
	pk_wl_flip_done(wl, t_us);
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
	printf(", %d rader skadade, vridning %d, %s källa%s\n", rows, q, cold ? "kall" : "varm",
	       comp.surf[PK_SURF_APP].src ? ", appens bild visas direkt" : "");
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
	tc_disconnect(c);
	pk_wl_destroy(wl);
	pk_comp_finish(&comp);
	pk_display_close(disp);
	return 0;
}
