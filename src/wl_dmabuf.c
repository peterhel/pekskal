#include "wl_dmabuf.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <linux/dma-buf.h>
#include <linux/magic.h>
#include <wayland-server.h>

#include "linux-dmabuf-v1-server-protocol.h"
#include "timelog.h"

#define DMABUF_VERSION 4
#define MAX_PLANES 4

/* Det vi tar emot, i format-tabellens ordning. swap: R och B byter plats vid kopian. */
static const struct {
	uint32_t format;
	bool swap;
} formats[] = {
	{ DRM_FORMAT_XRGB8888, false },
	{ DRM_FORMAT_ARGB8888, false },
	{ DRM_FORMAT_XBGR8888, true },
	{ DRM_FORMAT_ABGR8888, true },
};
#define NFORMATS (int)(sizeof(formats) / sizeof(formats[0]))

struct pk_dmabuf_ctx {
	struct wl_global *global;
	dev_t dev;
	int table_fd; /* format-tabellen (format, 0, modifier) per par, förseglad */
	size_t table_len;
	pk_dmabuf_sync_fn sync;
	void *sync_data;
	pk_dmabuf_check_fn check;
	FILE *log;
	bool nt; /* SSE4.1: raderna läses med movntdqa */
	int copies;
	uint64_t sum_us, max_us, sum_px;
};

struct params {
	struct pk_dmabuf_ctx *ctx;
	bool used;
	struct {
		int fd; /* -1 = inte satt */
		uint32_t offset, stride;
		uint64_t modifier;
	} plane[MAX_PLANES];
};

struct pk_dmabuf {
	struct pk_dmabuf_ctx *ctx;
	int fd;
	const uint8_t *map; /* från offset nedrundat till en sida */
	size_t map_len;
	int w, h;
	uint32_t offset, stride; /* offset räknat från map */
	bool swap;
};

static void destroy_res(struct wl_client *c, struct wl_resource *r)
{
	(void)c;
	wl_resource_destroy(r);
}

/* ---- kopian ---- */

static int ioctl_sync(void *data, int fd, bool start)
{
	(void)data;
	struct dma_buf_sync s = { (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ };
	int r;
	do
		r = ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
	while (r && (errno == EINTR || errno == EAGAIN));
	return r ? -1 : 0;
}

/*
 * Bara riktiga dma-bufs: deras storlek ligger fast. En memfd kan klienten krympa efter
 * kontrollen, och då dör skalet av SIGBUS i kopian.
 */
static bool is_dma_buf(int fd)
{
	struct statfs st;
	return fstatfs(fd, &st) == 0 && st.f_type == DMA_BUF_MAGIC;
}

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>

/*
 * En rad ur bufferten med movntdqa (SSE4.1, Silvermont har det): ur WC-minne läses 64 byte i en
 * läsning i stället för en per instruktion; ur vanligt minne är det en vanlig läsning. Källan
 * läses i ordning, 16-bytejusterad i mitten.
 */
__attribute__((target("sse4.1"))) static void copy_row_nt(uint32_t *dst, const uint32_t *src, int n)
{
	int i = 0;
	for (; i < n && (uintptr_t)(src + i) & 15; i++)
		dst[i] = src[i];
	for (; i + 16 <= n; i += 16) {
		__m128i *s = (__m128i *)(src + i);
		__m128i a = _mm_stream_load_si128(s), b = _mm_stream_load_si128(s + 1);
		__m128i c = _mm_stream_load_si128(s + 2), d = _mm_stream_load_si128(s + 3);
		_mm_storeu_si128((__m128i *)(dst + i), a);
		_mm_storeu_si128((__m128i *)(dst + i + 4), b);
		_mm_storeu_si128((__m128i *)(dst + i + 8), c);
		_mm_storeu_si128((__m128i *)(dst + i + 12), d);
	}
	for (; i < n; i++)
		dst[i] = src[i];
}

static bool have_nt(void)
{
	return __builtin_cpu_supports("sse4.1");
}
#else
static void copy_row_nt(uint32_t *dst, const uint32_t *src, int n)
{
	memcpy(dst, src, (size_t)n * 4);
}

static bool have_nt(void)
{
	return false;
}
#endif

static void copy_swap(uint32_t *dst, const uint32_t *src, int n)
{
	for (int i = 0; i < n; i++) {
		uint32_t p = src[i];
		dst[i] = (p & 0xff00ff00) | (p >> 16 & 0xff) | (p & 0xff) << 16;
	}
}

void pk_dmabuf_copy(struct pk_dmabuf *b, struct pk_fb *dst, const struct pk_rect *r, int n)
{
	struct pk_dmabuf_ctx *ctx = b->ctx;
	uint64_t t0 = pk_now_us(), px = 0;
	ctx->sync(ctx->sync_data, b->fd, true);
	/* Raderna läses en gång var, i ordning: WC-minne (GPU-bufferten) är långsamt att läsa
	 * om och om igen eller baklänges. */
	struct pk_fb src = { (uint32_t *)(b->map + b->offset), b->w, b->h, b->stride / 4 };
	for (int i = 0; i < n; i++) {
		if (pk_rect_empty(r[i]))
			continue;
		px += (uint64_t)r[i].w * r[i].h;
		if (!b->swap && !ctx->nt) {
			pk_fb_blit(dst, r[i].x, r[i].y, &src, r[i]);
			continue;
		}
		if (!b->swap) {
			for (int y = r[i].y; y < r[i].y + r[i].h; y++)
				copy_row_nt(pk_fb_at(dst, r[i].x, y), pk_fb_at(&src, r[i].x, y), r[i].w);
			continue;
		}
		for (int y = r[i].y; y < r[i].y + r[i].h; y++)
			copy_swap(pk_fb_at(dst, r[i].x, y), pk_fb_at(&src, r[i].x, y), r[i].w);
	}
	ctx->sync(ctx->sync_data, b->fd, false);
	uint64_t us = pk_now_us() - t0;
	ctx->sum_us += us;
	ctx->sum_px += px;
	if (us > ctx->max_us)
		ctx->max_us = us;
	if (++ctx->copies == PK_DMABUF_STATS) {
		if (ctx->log)
			fprintf(ctx->log, "dmabuf: kopia snitt %.3f ms, längst %.3f ms, snitt %llu px på %d bilder\n",
				ctx->sum_us / 1000.0 / PK_DMABUF_STATS, ctx->max_us / 1000.0,
				(unsigned long long)(ctx->sum_px / PK_DMABUF_STATS), PK_DMABUF_STATS);
		ctx->copies = 0;
		ctx->sum_us = ctx->max_us = ctx->sum_px = 0;
	}
}

/* ---- wl_buffer ---- */

static const struct wl_buffer_interface buffer_impl = { .destroy = destroy_res };

static void buffer_destroyed(struct wl_resource *r)
{
	struct pk_dmabuf *b = wl_resource_get_user_data(r);
	munmap((void *)b->map, b->map_len);
	close(b->fd);
	free(b);
}

struct pk_dmabuf *pk_dmabuf_from(struct wl_resource *buffer)
{
	return wl_resource_instance_of(buffer, &wl_buffer_interface, &buffer_impl) ? wl_resource_get_user_data(buffer)
										   : NULL;
}

void pk_dmabuf_size(const struct pk_dmabuf *b, int *w, int *h)
{
	*w = b->w;
	*h = b->h;
}

/* ---- zwp_linux_buffer_params_v1 ---- */

static int format_index(uint32_t format)
{
	for (int i = 0; i < NFORMATS; i++)
		if (formats[i].format == format)
			return i;
	return -1;
}

static void params_add(struct wl_client *c, struct wl_resource *r, int32_t fd, uint32_t idx, uint32_t offset,
		       uint32_t stride, uint32_t mod_hi, uint32_t mod_lo)
{
	(void)c;
	struct params *p = wl_resource_get_user_data(r);
	uint64_t mod = (uint64_t)mod_hi << 32 | mod_lo;
	if (p->used) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED, "redan använd");
	} else if (idx >= MAX_PLANES) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX, "plan %u", idx);
	} else if (p->plane[idx].fd >= 0) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET, "plan %u redan satt", idx);
	} else if (wl_resource_get_version(r) >= 4 && mod != DRM_FORMAT_MOD_LINEAR) {
		/* Från version 4 är en oannonserad modifier ett protokollfel redan här. */
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
				       "modifier 0x%llx (bara LINEAR)", (unsigned long long)mod);
	} else {
		p->plane[idx].fd = fd;
		p->plane[idx].offset = offset;
		p->plane[idx].stride = stride;
		p->plane[idx].modifier = mod;
		return;
	}
	close(fd);
}

/*
 * Kontrollera parametrarna och mappa bufferten. Klientfel blir protokollfel (NULL, *fatal); det
 * som inte är uppenbara klientfel (flaggor vi inte kan, fd som inte går att mappa) blir NULL
 * utan protokollfel, och anroparen svarar med failed eller invalid_wl_buffer.
 */
static struct pk_dmabuf *import(struct wl_resource *r, int32_t w, int32_t h, uint32_t format, uint32_t flags,
				bool *fatal)
{
	struct params *p = wl_resource_get_user_data(r);
	*fatal = true;
	if (p->used) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED, "redan använd");
		return NULL;
	}
	p->used = true;
	int fi = format_index(format);
	if (fi < 0) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT, "format 0x%08x", format);
		return NULL;
	}
	/* Alla våra format har exakt ett plan. */
	bool extra = false;
	for (int i = 1; i < MAX_PLANES; i++)
		extra |= p->plane[i].fd >= 0;
	if (p->plane[0].fd < 0 || extra) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE, "formatet har ett plan");
		return NULL;
	}
	if (w <= 0 || h <= 0 || w > 1 << 14 || h > 1 << 14) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS, "%dx%d", w, h);
		return NULL;
	}
	if (p->plane[0].modifier != DRM_FORMAT_MOD_LINEAR) {
		/* Äldre klienter (före version 4) får felet först här. */
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT, "modifier 0x%llx (bara LINEAR)",
				       (unsigned long long)p->plane[0].modifier);
		return NULL;
	}
	int fd = p->plane[0].fd;
	uint64_t offset = p->plane[0].offset, stride = p->plane[0].stride;
	off_t size = lseek(fd, 0, SEEK_END);
	if (stride % 4 || offset % 4 || stride < (uint64_t)w * 4 || (size >= 0 && offset + stride * h > (uint64_t)size)) {
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS,
				       "offset %llu + stride %llu * höjd %d, dmabuf %lld byte", (unsigned long long)offset,
				       (unsigned long long)stride, h, (long long)size);
		return NULL;
	}
	*fatal = false;
	if (size < 0 || flags || !p->ctx->check(fd))
		return NULL; /* ingen dma-buf, storleken går inte att se, eller y-invert/interlaced */
	/* Bara det bilden använder mappas, inte hela fd:n. */
	uint64_t start = offset & ~(uint64_t)(sysconf(_SC_PAGESIZE) - 1), len = offset + stride * h - start;
	struct pk_dmabuf *b = calloc(1, sizeof(*b));
	void *map = b ? mmap(NULL, len, PROT_READ, MAP_SHARED, fd, start) : MAP_FAILED;
	if (map == MAP_FAILED) {
		free(b);
		return NULL;
	}
	*b = (struct pk_dmabuf){ p->ctx, fd, map, len, w, h, offset - start, stride, formats[fi].swap };
	p->plane[0].fd = -1; /* bufferten äger fd:n nu */
	return b;
}

static struct wl_resource *make_buffer(struct wl_client *c, struct pk_dmabuf *b, uint32_t id)
{
	struct wl_resource *res = wl_resource_create(c, &wl_buffer_interface, 1, id);
	if (!res) {
		munmap((void *)b->map, b->map_len);
		close(b->fd);
		free(b);
		wl_client_post_no_memory(c);
		return NULL;
	}
	wl_resource_set_implementation(res, &buffer_impl, b, buffer_destroyed);
	return res;
}

static void params_create(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h, uint32_t format,
			  uint32_t flags)
{
	bool fatal;
	struct pk_dmabuf *b = import(r, w, h, format, flags, &fatal);
	if (fatal)
		return;
	struct wl_resource *res = b ? make_buffer(c, b, 0) : NULL;
	if (res)
		zwp_linux_buffer_params_v1_send_created(r, res);
	else if (!b)
		zwp_linux_buffer_params_v1_send_failed(r);
}

static void params_create_immed(struct wl_client *c, struct wl_resource *r, uint32_t id, int32_t w, int32_t h,
				uint32_t format, uint32_t flags)
{
	bool fatal;
	struct pk_dmabuf *b = import(r, w, h, format, flags, &fatal);
	if (b)
		make_buffer(c, b, id);
	else if (!fatal)
		wl_resource_post_error(r, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER, "kunde inte importeras");
}

static const struct zwp_linux_buffer_params_v1_interface params_impl = {
	.destroy = destroy_res,
	.add = params_add,
	.create = params_create,
	.create_immed = params_create_immed,
};

static void params_destroyed(struct wl_resource *r)
{
	struct params *p = wl_resource_get_user_data(r);
	for (int i = 0; i < MAX_PLANES; i++)
		if (p->plane[i].fd >= 0)
			close(p->plane[i].fd);
	free(p);
}

/* ---- zwp_linux_dmabuf_v1 och feedback ---- */

static void dmabuf_create_params(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct params *p = calloc(1, sizeof(*p));
	struct wl_resource *res =
		p ? wl_resource_create(c, &zwp_linux_buffer_params_v1_interface, wl_resource_get_version(r), id) : NULL;
	if (!res) {
		free(p);
		wl_client_post_no_memory(c);
		return;
	}
	p->ctx = wl_resource_get_user_data(r);
	for (int i = 0; i < MAX_PLANES; i++)
		p->plane[i].fd = -1;
	wl_resource_set_implementation(res, &params_impl, p, params_destroyed);
}

static const struct zwp_linux_dmabuf_feedback_v1_interface feedback_impl = { .destroy = destroy_res };

/* En tranche med alla par, för renderingsnoden; samma för standard och varje yta. */
static void send_feedback(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	struct pk_dmabuf_ctx *ctx = wl_resource_get_user_data(r);
	struct wl_resource *fb =
		wl_resource_create(c, &zwp_linux_dmabuf_feedback_v1_interface, wl_resource_get_version(r), id);
	if (!fb) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(fb, &feedback_impl, NULL, NULL);
	struct wl_array dev, idx;
	wl_array_init(&dev);
	wl_array_init(&idx);
	dev_t *d = wl_array_add(&dev, sizeof(*d));
	uint16_t *x = wl_array_add(&idx, NFORMATS * sizeof(*x));
	if (!d || !x) {
		/* Halva feedback (tomma arrayer) vore värre än ingen: klienten får no_memory. */
		wl_array_release(&dev);
		wl_array_release(&idx);
		wl_client_post_no_memory(c);
		return;
	}
	*d = ctx->dev;
	for (int i = 0; i < NFORMATS; i++)
		x[i] = i;
	zwp_linux_dmabuf_feedback_v1_send_format_table(fb, ctx->table_fd, ctx->table_len);
	zwp_linux_dmabuf_feedback_v1_send_main_device(fb, &dev);
	zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(fb, &dev);
	zwp_linux_dmabuf_feedback_v1_send_tranche_flags(fb, 0);
	zwp_linux_dmabuf_feedback_v1_send_tranche_formats(fb, &idx);
	zwp_linux_dmabuf_feedback_v1_send_tranche_done(fb);
	zwp_linux_dmabuf_feedback_v1_send_done(fb);
	wl_array_release(&dev);
	wl_array_release(&idx);
}

static void dmabuf_get_default_feedback(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
	send_feedback(c, r, id);
}

static void dmabuf_get_surface_feedback(struct wl_client *c, struct wl_resource *r, uint32_t id,
					struct wl_resource *surface)
{
	(void)surface;
	send_feedback(c, r, id);
}

static const struct zwp_linux_dmabuf_v1_interface dmabuf_impl = {
	.destroy = destroy_res,
	.create_params = dmabuf_create_params,
	.get_default_feedback = dmabuf_get_default_feedback,
	.get_surface_feedback = dmabuf_get_surface_feedback,
};

static void bind_dmabuf(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &zwp_linux_dmabuf_v1_interface, version, id);
	if (!r) {
		wl_client_post_no_memory(c);
		return;
	}
	wl_resource_set_implementation(r, &dmabuf_impl, data, NULL);
	/* Version 4 och senare frågar efter feedback; äldre får formaten här. */
	for (int i = 0; version < 4 && i < NFORMATS; i++) {
		if (version >= ZWP_LINUX_DMABUF_V1_MODIFIER_SINCE_VERSION)
			zwp_linux_dmabuf_v1_send_modifier(r, formats[i].format, DRM_FORMAT_MOD_LINEAR >> 32,
							  DRM_FORMAT_MOD_LINEAR & 0xffffffff);
		else
			zwp_linux_dmabuf_v1_send_format(r, formats[i].format);
	}
}

static int make_table(struct pk_dmabuf_ctx *ctx)
{
	struct entry {
		uint32_t format, pad;
		uint64_t modifier;
	} t[NFORMATS];
	for (int i = 0; i < NFORMATS; i++)
		t[i] = (struct entry){ formats[i].format, 0, DRM_FORMAT_MOD_LINEAR };
	int fd = memfd_create("pekskal-dmabuf-formats", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0)
		return -1;
	if (write(fd, t, sizeof(t)) != (ssize_t)sizeof(t)) {
		close(fd);
		return -1;
	}
	/* Samma fd till alla klienter: förseglad så att ingen kan ändra den. */
	fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
	ctx->table_fd = fd;
	ctx->table_len = sizeof(t);
	return 0;
}

struct pk_dmabuf_ctx *pk_dmabuf_create(struct wl_display *dpy, dev_t dev)
{
	struct pk_dmabuf_ctx *ctx = calloc(1, sizeof(*ctx));
	if (!ctx)
		return NULL;
	ctx->dev = dev;
	ctx->sync = ioctl_sync;
	ctx->check = is_dma_buf;
	ctx->nt = have_nt();
	if (make_table(ctx)) {
		free(ctx);
		return NULL;
	}
	ctx->global = wl_global_create(dpy, &zwp_linux_dmabuf_v1_interface, DMABUF_VERSION, ctx, bind_dmabuf);
	if (!ctx->global) {
		pk_dmabuf_destroy(ctx);
		return NULL;
	}
	return ctx;
}

void pk_dmabuf_destroy(struct pk_dmabuf_ctx *ctx)
{
	if (!ctx)
		return;
	close(ctx->table_fd);
	free(ctx);
}

void pk_dmabuf_set_sync(struct pk_dmabuf_ctx *ctx, pk_dmabuf_sync_fn fn, void *data)
{
	ctx->sync = fn ? fn : ioctl_sync;
	ctx->sync_data = data;
}

void pk_dmabuf_set_check(struct pk_dmabuf_ctx *ctx, pk_dmabuf_check_fn fn)
{
	ctx->check = fn ? fn : is_dma_buf;
}

void pk_dmabuf_set_log(struct pk_dmabuf_ctx *ctx, FILE *out)
{
	ctx->log = out;
	ctx->copies = 0;
	ctx->sum_us = ctx->max_us = ctx->sum_px = 0;
}
