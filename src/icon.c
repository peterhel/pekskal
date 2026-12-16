#include "icon.h"

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb_image.h"
#pragma GCC diagnostic pop

static const int sizes[] = { 256, 192, 128, 96, 64, 48 };

static int fail(FILE *err, const char *what, const char *why)
{
	if (err)
		fprintf(err, "pekskal: ikon %s: %s, rutan får en bokstav\n", what, why);
	return -1;
}

static bool readable(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int pk_icon_find(const char *value, const char *root, char *out, size_t size, FILE *err)
{
	size_t n = strlen(value);
	if (n >= 4 && !strcasecmp(value + n - 4, ".svg"))
		return fail(err, value, "SVG stöds inte, bara PNG");
	if (value[0] == '/') {
		if (n >= size)
			return fail(err, value, "för lång sökväg");
		memcpy(out, value, n + 1);
		return 0;
	}
	if (!n || strchr(value, '/') || !strcmp(value, ".") || !strcmp(value, ".."))
		return fail(err, value, "varken en absolut sökväg eller ett ikonnamn");
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		int len = snprintf(out, size, "%s/icons/hicolor/%dx%d/apps/%s.png", root, sizes[i], sizes[i], value);
		if (len > 0 && (size_t)len < size && readable(out))
			return 0;
	}
	int len = snprintf(out, size, "%s/pixmaps/%s.png", root, value);
	if (len > 0 && (size_t)len < size && readable(out))
		return 0;
	return fail(err, value, "finns inte i hicolor eller pixmaps");
}

/* Hela filen i minnet, högst PK_ICON_FILE_MAX. NULL och en rad på err annars. */
static unsigned char *read_file(const char *path, int *len, FILE *err)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		fail(err, path, strerror(errno));
		return NULL;
	}
	struct stat st;
	unsigned char *buf = NULL;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
		fail(err, path, "inte en vanlig fil");
	} else if (st.st_size > PK_ICON_FILE_MAX) {
		fail(err, path, "större än 4 MB");
	} else if (!(buf = malloc(st.st_size ? st.st_size : 1))) {
		fail(err, path, "slut på minne");
	} else {
		ssize_t got = 0, r = 1;
		while (got < st.st_size && (r = read(fd, buf + got, st.st_size - got)) > 0)
			got += r;
		if (r < 0 || got < st.st_size) {
			fail(err, path, r < 0 ? strerror(errno) : "kortare än väntat");
			free(buf);
			buf = NULL;
		}
		*len = (int)got;
	}
	close(fd);
	return buf;
}

/*
 * Vikterna för en axel från src till dst pixlar: dst-pixel i tar src[idx[i * taps + k]] med vikten
 * w[i * taps + k]. Krymper: arean av src-pixlarna som täcks. Växer: linjärt mellan två grannar.
 */
struct axis {
	int taps;
	int *idx;
	float *w;
};

static int axis_init(struct axis *a, int src, int dst)
{
	double scale = (double)src / dst;
	a->taps = scale > 1 ? (int)ceil(scale) + 1 : 2;
	a->idx = calloc((size_t)dst * a->taps, sizeof(*a->idx));
	a->w = calloc((size_t)dst * a->taps, sizeof(*a->w));
	if (!a->idx || !a->w)
		return -1;
	for (int i = 0; i < dst; i++) {
		int *ix = a->idx + i * a->taps;
		float *w = a->w + i * a->taps;
		if (scale > 1) {
			double c0 = i * scale, c1 = c0 + scale;
			for (int k = 0, j = (int)c0; k < a->taps && j < src; k++, j++) {
				double lo = c0 > j ? c0 : j, hi = c1 < j + 1 ? c1 : j + 1;
				ix[k] = j;
				w[k] = hi > lo ? (float)((hi - lo) / scale) : 0;
			}
		} else {
			double c = (i + 0.5) * scale - 0.5;
			c = c < 0 ? 0 : c > src - 1 ? src - 1 : c;
			int j = (int)c;
			ix[0] = j;
			ix[1] = j + 1 < src ? j + 1 : j;
			w[0] = (float)(1 - (c - j));
			w[1] = (float)(c - j);
		}
	}
	return 0;
}

static void axis_free(struct axis *a)
{
	free(a->idx);
	free(a->w);
}

static uint8_t channel(float premul, float alpha, uint32_t bg, int shift)
{
	float v = premul + ((bg >> shift) & 0xff) * (1 - alpha) + 0.5f;
	return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/*
 * src (sw x sh RGBA) skalad till dw x dh med övre vänstra hörnet i (ox, oy) i out (stride w).
 * Färgerna förmultipliceras med alfa före filtret, så att genomskinliga pixlar inte färgar kanten.
 */
static int scale_blend(const unsigned char *src, int sw, int sh, uint32_t *out, int w, int ox, int oy,
		       int dw, int dh, uint32_t bg)
{
	struct axis ax = { 0 }, ay = { 0 };
	float *tmp = malloc((size_t)sh * dw * 4 * sizeof(float));
	int ret = -1;
	if (!tmp || axis_init(&ax, sw, dw) || axis_init(&ay, sh, dh))
		goto out;
	for (int y = 0; y < sh; y++) {
		for (int x = 0; x < dw; x++) {
			float acc[4] = { 0 };
			for (int k = 0; k < ax.taps; k++) {
				const unsigned char *p = src + ((size_t)y * sw + ax.idx[x * ax.taps + k]) * 4;
				float wa = ax.w[x * ax.taps + k] * p[3] / 255.0f;
				acc[0] += wa * p[0];
				acc[1] += wa * p[1];
				acc[2] += wa * p[2];
				acc[3] += wa;
			}
			memcpy(tmp + ((size_t)y * dw + x) * 4, acc, sizeof(acc));
		}
	}
	for (int y = 0; y < dh; y++) {
		for (int x = 0; x < dw; x++) {
			float acc[4] = { 0 };
			for (int k = 0; k < ay.taps; k++) {
				const float *p = tmp + ((size_t)ay.idx[y * ay.taps + k] * dw + x) * 4;
				float wk = ay.w[y * ay.taps + k];
				for (int c = 0; c < 4; c++)
					acc[c] += wk * p[c];
			}
			float a = acc[3] > 1 ? 1 : acc[3];
			out[(size_t)(oy + y) * w + ox + x] = (uint32_t)channel(acc[0], a, bg, 16) << 16 |
							     (uint32_t)channel(acc[1], a, bg, 8) << 8 |
							     channel(acc[2], a, bg, 0);
		}
	}
	ret = 0;
out:
	axis_free(&ax);
	axis_free(&ay);
	free(tmp);
	return ret;
}

static uint32_t mix(uint32_t a, uint32_t b, float t)
{
	uint32_t r = 0;
	for (int s = 0; s < 24; s += 8)
		r |= (uint32_t)(((a >> s) & 0xff) * (1 - t) + ((b >> s) & 0xff) * t + 0.5f) << s;
	return r;
}

/* Hörnen utanför en cirkel med radien r blir outside, med en pixels mjuk kant. */
static void round_corners(uint32_t *px, int w, int h, int r, uint32_t outside)
{
	if (r * 2 > w)
		r = w / 2;
	if (r * 2 > h)
		r = h / 2;
	for (int y = 0; y < r; y++) {
		for (int x = 0; x < r; x++) {
			float dx = r - (x + 0.5f), dy = r - (y + 0.5f);
			float c = r - sqrtf(dx * dx + dy * dy) + 0.5f;
			if (c >= 1)
				continue;
			c = c < 0 ? 0 : c;
			int xs[2] = { x, w - 1 - x }, ys[2] = { y, h - 1 - y };
			for (int i = 0; i < 2; i++)
				for (int j = 0; j < 2; j++) {
					uint32_t *p = px + (size_t)ys[i] * w + xs[j];
					*p = mix(outside, *p, c);
				}
		}
	}
}

int pk_icon_load(const char *path, int w, int h, uint32_t bg, int radius, uint32_t outside,
		 uint32_t *out, FILE *err)
{
	if (w < 1 || h < 1)
		return fail(err, path, "rutan saknar storlek");
	int len, sw, sh, comp;
	unsigned char *file = read_file(path, &len, err);
	if (!file)
		return -1;
	if (!stbi_info_from_memory(file, len, &sw, &sh, &comp)) {
		free(file);
		return fail(err, path, "inte en läsbar PNG");
	}
	if (sw > PK_ICON_PX_MAX || sh > PK_ICON_PX_MAX) {
		free(file);
		return fail(err, path, "större än 4096 px");
	}
	unsigned char *src = stbi_load_from_memory(file, len, &sw, &sh, &comp, 4);
	free(file);
	if (!src)
		return fail(err, path, "trasig PNG");
	/* Rymmas i w x h med samma sidförhållande. */
	int dw = w, dh = h;
	if ((long)sw * h > (long)sh * w)
		dh = (int)((long)sh * w * 2 + sw) / (sw * 2);
	else
		dw = (int)((long)sw * h * 2 + sh) / (sh * 2);
	dw = dw < 1 ? 1 : dw;
	dh = dh < 1 ? 1 : dh;
	uint32_t *px = malloc((size_t)w * h * sizeof(*px));
	int ret = -1;
	if (px) {
		for (long i = 0; i < (long)w * h; i++)
			px[i] = bg & 0xffffff;
		ret = scale_blend(src, sw, sh, px, w, (w - dw) / 2, (h - dh) / 2, dw, dh, bg);
	}
	stbi_image_free(src);
	if (ret) {
		free(px);
		malloc_trim(0);
		return fail(err, path, "slut på minne");
	}
	round_corners(px, w, h, radius, outside);
	memcpy(out, px, (size_t)w * h * sizeof(*px));
	free(px);
	/* Avkodningens stora buffertar tillbaka till systemet, inte kvar i heapen. */
	malloc_trim(0);
	return 0;
}
