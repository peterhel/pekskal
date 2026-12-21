#include "fb.h"

#include <stdio.h>
#include <string.h>

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

bool pk_rect_empty(struct pk_rect r)
{
	return r.w <= 0 || r.h <= 0;
}

struct pk_rect pk_rect_intersect(struct pk_rect a, struct pk_rect b)
{
	int x0 = imax(a.x, b.x), y0 = imax(a.y, b.y);
	int x1 = imin(a.x + a.w, b.x + b.w), y1 = imin(a.y + a.h, b.y + b.h);
	if (x1 <= x0 || y1 <= y0)
		return (struct pk_rect){ 0, 0, 0, 0 };
	return (struct pk_rect){ x0, y0, x1 - x0, y1 - y0 };
}

struct pk_rect pk_rect_union(struct pk_rect a, struct pk_rect b)
{
	if (pk_rect_empty(a))
		return b;
	if (pk_rect_empty(b))
		return a;
	int x0 = imin(a.x, b.x), y0 = imin(a.y, b.y);
	int x1 = imax(a.x + a.w, b.x + b.w), y1 = imax(a.y + a.h, b.y + b.h);
	return (struct pk_rect){ x0, y0, x1 - x0, y1 - y0 };
}

bool pk_rect_contains(struct pk_rect o, struct pk_rect i)
{
	return i.x >= o.x && i.y >= o.y && i.x + i.w <= o.x + o.w && i.y + i.h <= o.y + o.h;
}

void pk_fb_fill(struct pk_fb *fb, struct pk_rect r, uint32_t color)
{
	r = pk_rect_intersect(r, (struct pk_rect){ 0, 0, fb->w, fb->h });
	for (int y = r.y; y < r.y + r.h; y++) {
		uint32_t *p = pk_fb_at(fb, r.x, y);
		for (int x = 0; x < r.w; x++)
			p[x] = color;
	}
}

void pk_fb_blit(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	for (int y = 0; y < sr.h; y++)
		memcpy(pk_fb_at(dst, dx, dy + y), pk_fb_at(src, sr.x, sr.y + y),
		       (size_t)sr.w * sizeof(uint32_t));
}

/* I rutor om ROT_TILE x ROT_TILE: källan läses kolumnvis, och en ruta ryms i cachen. Inne i rutan
 * vrids 4 x 4 bildpunkter åt gången med SSE2 (fyra läsningar, fyra skrivningar), resten en och en. */
#define ROT_TILE 32

#ifdef __SSE2__
#include <emmintrin.h>

/* a0..a3 är fyra rader om fyra bildpunkter; d[k] får kolumn k: (a0[k], a1[k], a2[k], a3[k]). */
static inline void transpose4(uint32_t *d0, uint32_t *d1, uint32_t *d2, uint32_t *d3, __m128i a0, __m128i a1,
			      __m128i a2, __m128i a3)
{
	__m128i t0 = _mm_unpacklo_epi32(a0, a1), t1 = _mm_unpacklo_epi32(a2, a3);
	__m128i t2 = _mm_unpackhi_epi32(a0, a1), t3 = _mm_unpackhi_epi32(a2, a3);
	_mm_storeu_si128((__m128i *)d0, _mm_unpacklo_epi64(t0, t1));
	_mm_storeu_si128((__m128i *)d1, _mm_unpackhi_epi64(t0, t1));
	_mm_storeu_si128((__m128i *)d2, _mm_unpacklo_epi64(t2, t3));
	_mm_storeu_si128((__m128i *)d3, _mm_unpackhi_epi64(t2, t3));
}

static inline __m128i load4(const uint32_t *p)
{
	return _mm_loadu_si128((const __m128i *)p);
}
#endif

void pk_fb_blit_rot(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	/* Källans (sx, sy) → dst (dx + sr.y + sr.h - 1 - sy, dy + sx - sr.x). */
	const long ss = src->stride, ds = dst->stride;
	for (int ty = 0; ty < sr.w; ty += ROT_TILE) {
		for (int tx = 0; tx < sr.h; tx += ROT_TILE) {
			int ey = imin(ty + ROT_TILE, sr.w), ex = imin(tx + ROT_TILE, sr.h);
			int y = ty;
#ifdef __SSE2__
			for (; y + 4 <= ey; y += 4) {
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + y, sr.y + sr.h - 1);
				int x = tx;
				for (; x + 4 <= ex; x += 4) {
					const uint32_t *p = s - x * ss;
					transpose4(d + x, d + ds + x, d + 2 * ds + x, d + 3 * ds + x, load4(p), load4(p - ss),
						   load4(p - 2 * ss), load4(p - 3 * ss));
				}
				for (; x < ex; x++)
					for (int k = 0; k < 4; k++)
						d[k * ds + x] = s[k - x * ss];
			}
#endif
			for (; y < ey; y++) {
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + y, sr.y + sr.h - 1);
				for (int x = tx; x < ex; x++)
					d[x] = s[-(long)x * ss];
			}
		}
	}
}

/* Som pk_fb_blit_rot men moturs: källans (sx, sy) → dst (dx + sy - sr.y, dy + sr.x + sr.w - 1 - sx). */
static void blit_ccw(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	const long ss = src->stride, ds = dst->stride;
	for (int ty = 0; ty < sr.w; ty += ROT_TILE) {
		for (int tx = 0; tx < sr.h; tx += ROT_TILE) {
			int ey = imin(ty + ROT_TILE, sr.w), ex = imin(tx + ROT_TILE, sr.h);
			int y = ty;
#ifdef __SSE2__
			for (; y + 4 <= ey; y += 4) {
				/* dst-raderna y..y+3 är källans kolumner c..c-3; läs dem som fyra i rad från c-3. */
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + sr.w - 1 - y - 3, sr.y);
				int x = tx;
				for (; x + 4 <= ex; x += 4) {
					const uint32_t *p = s + x * ss;
					transpose4(d + 3 * ds + x, d + 2 * ds + x, d + ds + x, d + x, load4(p), load4(p + ss),
						   load4(p + 2 * ss), load4(p + 3 * ss));
				}
				for (; x < ex; x++)
					for (int k = 0; k < 4; k++)
						d[k * ds + x] = s[3 - k + x * ss];
			}
#endif
			for (; y < ey; y++) {
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + sr.w - 1 - y, sr.y);
				for (int x = tx; x < ex; x++)
					d[x] = s[(long)x * ss];
			}
		}
	}
}

/* Upp och ned: källans rader baklänges, nedifrån. */
static void blit_flip(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	for (int y = 0; y < sr.h; y++) {
		uint32_t *d = pk_fb_at(dst, dx, dy + y);
		const uint32_t *s = pk_fb_at(src, sr.x + sr.w - 1, sr.y + sr.h - 1 - y);
		for (int x = 0; x < sr.w; x++)
			d[x] = s[-x];
	}
}

void pk_fb_blit_turn(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr, int q)
{
	switch (q & 3) {
	case 0: pk_fb_blit(dst, dx, dy, src, sr); break;
	case 1: pk_fb_blit_rot(dst, dx, dy, src, sr); break;
	case 2: blit_flip(dst, dx, dy, src, sr); break;
	case 3: blit_ccw(dst, dx, dy, src, sr); break;
	}
}

/*
 * Uppskalning: dst skrivs rad för rad, i sin egen ordning. Varje dst-rad byggs först i en kachad
 * rad (några kB, ligger i L1) och strömmas sedan ut förbi cachen med movntdq, i hela 16-byte block
 * i följd. dst är på plattan en dumb buffer, alltså write-combined: där kostar varje läsning en tur
 * till minnet, och skrivningar som hoppar mellan rader eller lämnar halva cachelinjer töms i små
 * bitar. Vridningen sker i stället i läsningen: vid udda kvartsvarv är en dst-rad en kolumn i den
 * lilla, kachade källan. dst-rader som blir lika (k rader per källrad vid skala k) byggs en gång.
 */
#define ROW_MAX 2048 /* längsta dst-rad i ett svep; längre delas */

/* Närmaste granne: den uppskalade bildens v (0..dn - 1) i källan (0..sn - 1), mitt i bildpunkten.
 * Vid heltalsskala k blir det v / k. */
static int scale_map(int v, int sn, int dn)
{
	return (int)((2 * (int64_t)v + 1) * sn / (2 * (int64_t)dn));
}

/* t[i] = s[(v0 + i) / k] för i < n. 2x, 3x och 4x med SSE2: fyra källpunkter blir k vektorer. Ingen
 * division per bildpunkt (en idiv är ~25 cykler på Silvermont): källans index räknas upp stegvis. */
static void scale_row_int(uint32_t *t, const uint32_t *s, int v0, int n, int k)
{
	int i = 0;
	s += v0 / k;
	int r = v0 % k; /* t[i] är den r:te kopian av *s */
	for (; i < n && r; i++) {
		t[i] = *s;
		if (++r == k)
			r = 0, s++;
	}
#ifdef __SSE2__
	if (k >= 2 && k <= 4) {
		for (; i + 4 * k <= n; i += 4 * k, s += 4) {
			__m128i a = load4(s);
			__m128i *d = (__m128i *)(t + i);
			switch (k) {
			case 2:
				_mm_storeu_si128(d, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 1, 0, 0)));
				_mm_storeu_si128(d + 1, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 2, 2)));
				break;
			case 3:
				_mm_storeu_si128(d, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 0, 0, 0)));
				_mm_storeu_si128(d + 1, _mm_shuffle_epi32(a, _MM_SHUFFLE(2, 2, 1, 1)));
				_mm_storeu_si128(d + 2, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 3, 2)));
				break;
			default:
				_mm_storeu_si128(d, _mm_shuffle_epi32(a, _MM_SHUFFLE(0, 0, 0, 0)));
				_mm_storeu_si128(d + 1, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 1, 1, 1)));
				_mm_storeu_si128(d + 2, _mm_shuffle_epi32(a, _MM_SHUFFLE(2, 2, 2, 2)));
				_mm_storeu_si128(d + 3, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 3, 3)));
				break;
			}
		}
	}
#endif
	for (; i < n; i++) {
		t[i] = *s;
		if (++r == k)
			r = 0, s++;
	}
}

/* Skriv n bildpunkter ur t till d förbi cachen. Följs av en sfence innan någon annan läser d. */
static void stream_row(uint32_t *d, const uint32_t *t, int n)
{
#ifdef __SSE2__
	int i = 0;
	for (; i < n && ((uintptr_t)(d + i) & 15); i++)
		_mm_stream_si32((int *)(d + i), (int)t[i]);
	for (; i + 4 <= n; i += 4)
		_mm_stream_si128((__m128i *)(d + i), load4(t + i));
	for (; i < n; i++)
		_mm_stream_si32((int *)(d + i), (int)t[i]);
#else
	memcpy(d, t, (size_t)n * sizeof(uint32_t));
#endif
}

/*
 * Vid udda kvartsvarv är källans linje en kolumn: nu punkter med en hel rad emellan, var och en i
 * en egen cachelinje (400 x 64 B vid 640x400, mer än Silvermonts L1 på 24 kB), så nästa kolumn
 * hittar dem inte kvar. I stället läses alla kolumner i ci:s cachelinje (upp till 16) på en gång,
 * till cols[c][j]: källan läses en gång per cachelinje, och de följande dst-raderna tar sin kolumn
 * ur blocket. cols ligger utanför stacken (132 kB); bara de nu första punkterna per kolumn rörs.
 */
#define COLS 16 /* bildpunkter per cachelinje */
static uint32_t cols[COLS][ROW_MAX + COLS]; /* + en cachelinje: kolumnerna i olika cache-set */

/* cols[c][j] = källans punkt (b0 + c, y0 + j * d / stride), där b0 är början av ci:s cachelinje. */
static void read_cols(const struct pk_fb *src, int ci, int y0, long d, int nu, int *b0, int *bn)
{
	int b = ci - (int)((uintptr_t)(src->px + ci) % 64 / sizeof(uint32_t));
	b = b < 0 ? 0 : b;
	int n = src->w - b < COLS ? src->w - b : COLS;
	const uint32_t *s = src->px + (long)y0 * src->stride + b;
	if (n == COLS) {
		for (int j = 0; j < nu; j++, s += d)
			for (int c = 0; c < COLS; c++)
				cols[c][j] = s[c];
	} else {
		for (int j = 0; j < nu; j++, s += d)
			for (int c = 0; c < n; c++)
				cols[c][j] = s[c];
	}
	*b0 = b, *bn = n;
}

static void blit_scaled_rows(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, int sw, int sh,
			     struct pk_rect sr, int q)
{
	bool odd = q & 1;
	int dw = odd ? sr.h : sr.w, dh = odd ? sr.w : sr.h;
	if (dw > ROW_MAX) { /* vänstra ROW_MAX bildpunkterna av varje dst-rad, sedan resten */
		struct pk_rect a = sr, b = sr;
		if (odd) {
			a.h = ROW_MAX, b.h -= ROW_MAX;
			if (q == 1)
				a.y += b.h;
			else
				b.y += ROW_MAX;
		} else {
			a.w = ROW_MAX, b.w -= ROW_MAX;
			if (q == 2)
				a.x += b.w;
			else
				b.x += ROW_MAX;
		}
		blit_scaled_rows(dst, dx, dy, src, sw, sh, a, q);
		blit_scaled_rows(dst, dx + ROW_MAX, dy, src, sw, sh, b, q);
		return;
	}
	/*
	 * Längs en dst-rad går den skalade bildens x (jämna q) eller y (udda q), baklänges vid q = 1
	 * och 2; tvärs över raderna den andra, baklänges vid q = 2 och 3. Källans linje för en dst-rad
	 * är en rad (jämna q) eller en kolumn (udda q), och step är avståndet mellan två punkter i den.
	 */
	int an = odd ? src->h : src->w, ad = odd ? sh : sw, cn = odd ? src->w : src->h, cd = odd ? sw : sh;
	int a0 = odd ? sr.y : sr.x, c0 = odd ? sr.x : sr.y;
	bool rev = q == 1 || q == 2, crev = q >= 2;
	long step = odd ? src->stride : 1, cstep = odd ? 1 : src->stride;
	int first = rev ? a0 + dw - 1 : a0; /* skalad koordinat vid dst-radens första punkt */
	int k = ad % an == 0 ? ad / an : 0; /* heltalsskala längs raden, 0 = ingen */
	uint32_t t[ROW_MAX], u[ROW_MAX];
	int off[ROW_MAX];
	int v0 = 0, nu = 0;
	if (k) { /* t[p] = u[(v0 + p) / k], u = linjens punkter i dst-ordning */
		v0 = rev ? k - 1 - first % k : first % k;
		nu = (v0 + dw - 1) / k + 1;
	} else {
		for (int p = 0; p < dw; p++)
			off[p] = (int)(scale_map(rev ? first - p : first + p, an, ad) * step);
	}
	int prev = -1, b0 = 0, bn = 0;
	for (int r = 0; r < dh; r++) {
		int ci = scale_map(crev ? c0 + dh - 1 - r : c0 + r, cn, cd);
		if (ci != prev) {
			prev = ci;
			const uint32_t *base = src->px + ci * cstep;
			if (!k) {
				for (int p = 0; p < dw; p++)
					t[p] = base[off[p]];
			} else if (!rev && step == 1) { /* q = 0: källraden är redan i ordning */
				scale_row_int(t, base + first / k, v0, dw, k);
			} else if (odd) { /* källans kolumn ci, ur ett block med dess cachelinje */
				if (ci < b0 || ci >= b0 + bn)
					read_cols(src, ci, first / k, rev ? -step : step, nu, &b0, &bn);
				scale_row_int(t, cols[ci - b0], v0, dw, k);
			} else { /* q = 2: källraden baklänges */
				const uint32_t *s = base + first / k;
				for (int j = 0; j < nu; j++)
					u[j] = s[-j];
				scale_row_int(t, u, v0, dw, k);
			}
		}
		stream_row(pk_fb_at(dst, dx, dy + r), t, dw);
	}
}

void pk_fb_blit_turn_scaled(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, int sw, int sh,
			    struct pk_rect sr, int q)
{
	if (sw == src->w && sh == src->h) {
		pk_fb_blit_turn(dst, dx, dy, src, sr, q);
		return;
	}
	if (pk_rect_empty(sr))
		return;
	blit_scaled_rows(dst, dx, dy, src, sw, sh, sr, q & 3);
#ifdef __SSE2__
	_mm_sfence();
#endif
}

int pk_fb_write_ppm(const struct pk_fb *fb, const char *path)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	fprintf(f, "P6\n%d %d\n255\n", fb->w, fb->h);
	for (int y = 0; y < fb->h; y++) {
		const uint32_t *p = pk_fb_at(fb, 0, y);
		for (int x = 0; x < fb->w; x++) {
			unsigned char rgb[3] = { p[x] >> 16, p[x] >> 8, p[x] };
			fwrite(rgb, 1, 3, f);
		}
	}
	return fclose(f) == 0 ? 0 : -1;
}
