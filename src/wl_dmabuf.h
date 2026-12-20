/*
 * zwp_linux_dmabuf_v1 (version 4, och 3 och äldre för äldre klienter) så att EGL-klienter (Mesa)
 * kan visa GPU-renderade bilder. Bara enplansformaten XRGB8888, ARGB8888, XBGR8888 och ABGR8888
 * med modifier LINEAR annonseras och tas emot.
 *
 * Ingen scanout: bufferten mappas (PROT_READ). XRGB och ARGB läses direkt ur mappningen när
 * skalet målar (pk_dmabuf_view), ABGR/XBGR kopieras till ytans egen bild med R och B bytta; båda
 * omgivna av DMA_BUF_IOCTL_SYNC (START|READ … END|READ). Alfa ignoreras.
 */
#ifndef PK_WL_DMABUF_H
#define PK_WL_DMABUF_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>

#include "fb.h"

struct wl_display;
struct wl_resource;
struct pk_dmabuf_ctx;
struct pk_dmabuf;

/* Börja (start) eller sluta läsa bufferten. 0 = gick, -1 = fel (kopian görs ändå). */
typedef int (*pk_dmabuf_sync_fn)(void *data, int fd, bool start);

/* Globalen med main_device = dev (renderingsnoden). NULL vid fel. */
struct pk_dmabuf_ctx *pk_dmabuf_create(struct wl_display *dpy, dev_t dev);
/* Efter wl_display_destroy (buffertarna är borta då). */
void pk_dmabuf_destroy(struct pk_dmabuf_ctx *ctx);
/* Byt synkroniseringen (test); NULL = DMA_BUF_IOCTL_SYNC. */
void pk_dmabuf_set_sync(struct pk_dmabuf_ctx *ctx, pk_dmabuf_sync_fn fn, void *data);
/* Godtas fd:n som buffert? Standard (NULL): bara riktiga dma-bufs (fstatfs, DMA_BUF_MAGIC), annars
 * failed/invalid_wl_buffer. Test byter till en som godtar memfd. */
typedef bool (*pk_dmabuf_check_fn)(int fd);
void pk_dmabuf_set_check(struct pk_dmabuf_ctx *ctx, pk_dmabuf_check_fn fn);
/* Kopieringstiden: en rad per PK_DMABUF_STATS kopior till out (NULL = ingen); räknar om från noll. */
#define PK_DMABUF_STATS 100
void pk_dmabuf_set_log(struct pk_dmabuf_ctx *ctx, FILE *out);

/* Bufferten om wl_buffer-resursen är en av våra dmabuf-buffertar, annars NULL. */
struct pk_dmabuf *pk_dmabuf_from(struct wl_resource *buffer);
void pk_dmabuf_size(const struct pk_dmabuf *b, int *w, int *h);
/* Bilden i bufferten utan kopia, i fb (läs den bara mellan pk_dmabuf_access(b, true) och
 * (b, false)). false om den inte kan visas som den är (R och B bytta: kopiera i stället). */
bool pk_dmabuf_view(const struct pk_dmabuf *b, struct pk_fb *fb);
/* Börja (start) eller sluta läsa bufferten direkt (synken, som runt kopian). */
void pk_dmabuf_access(struct pk_dmabuf *b, bool start);
/* Kopiera n rektanglar (buffertkoordinater, redan klippta mot bufferten) till samma ställe i dst. */
void pk_dmabuf_copy(struct pk_dmabuf *b, struct pk_fb *dst, const struct pk_rect *r, int n);

#endif
