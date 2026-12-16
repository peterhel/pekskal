#include "pngw.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#define STORED_MAX 65535 /* största okomprimerade deflate-blocket */

uint32_t pk_crc32(uint32_t crc, const void *p, size_t n)
{
	static uint32_t table[256];
	static bool ready;
	if (!ready) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		ready = true;
	}
	const unsigned char *b = p;
	crc = ~crc;
	while (n--)
		crc = table[(crc ^ *b++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

uint32_t pk_adler32(uint32_t adler, const void *p, size_t n)
{
	const unsigned char *b = p;
	uint32_t a = adler & 0xffff, s = adler >> 16;
	while (n) {
		size_t k = n < 5552 ? n : 5552; /* så länge räcker 32 bitar utan modulo */
		n -= k;
		while (k--) {
			a += *b++;
			s += a;
		}
		a %= 65521;
		s %= 65521;
	}
	return s << 16 | a;
}

static size_t raw_size(int w, int h)
{
	return (size_t)h * (1 + 3 * (size_t)w);
}

/* zlib-strömmen: huvud, block med 5 byte huvud var, data, Adler32. */
static size_t idat_size(int w, int h)
{
	size_t raw = raw_size(w, h);
	return 2 + (raw + STORED_MAX - 1) / STORED_MAX * 5 + raw + 4;
}

size_t pk_png_size(int w, int h)
{
	return 8 + (12 + 13) + (12 + idat_size(w, h)) + 12;
}

struct out {
	int fd;
	int err; /* errno från första felet, 0 = inget */
	uint32_t crc;
	size_t n;
	unsigned char b[16384];
};

static void flush(struct out *o)
{
	size_t off = 0;
	while (off < o->n && !o->err) {
		ssize_t r = write(o->fd, o->b + off, o->n - off);
		if (r > 0)
			off += (size_t)r;
		else if (r < 0 && errno != EINTR)
			o->err = errno;
		else if (r == 0)
			o->err = EIO;
	}
	o->n = 0;
}

/* Byte till filen; crc: räknas in i chunkens CRC. */
static void put(struct out *o, const void *p, size_t n, bool crc)
{
	if (crc)
		o->crc = pk_crc32(o->crc, p, n);
	const unsigned char *b = p;
	while (n) {
		size_t k = sizeof(o->b) - o->n < n ? sizeof(o->b) - o->n : n;
		memcpy(o->b + o->n, b, k);
		o->n += k;
		b += k;
		n -= k;
		if (o->n == sizeof(o->b))
			flush(o);
	}
}

static void put_be32(struct out *o, uint32_t v, bool crc)
{
	unsigned char b[4] = { v >> 24, v >> 16, v >> 8, v };
	put(o, b, 4, crc);
}

static void chunk_begin(struct out *o, const char *type, uint32_t len)
{
	put_be32(o, len, false);
	o->crc = 0;
	put(o, type, 4, true);
}

static void chunk_end(struct out *o)
{
	put_be32(o, o->crc, false);
}

/* Okomprimerad deflate över radernas byte; nytt blockhuvud var 65535:e byte. */
struct stored {
	size_t left;  /* byte kvar av strömmen */
	size_t block; /* byte kvar i blocket */
	uint32_t adler;
};

static void stored_put(struct out *o, struct stored *s, const unsigned char *p, size_t n)
{
	s->adler = pk_adler32(s->adler, p, n);
	while (n) {
		if (!s->block) {
			size_t len = s->left < STORED_MAX ? s->left : STORED_MAX;
			unsigned char h[5] = { len == s->left, len & 0xff, len >> 8, ~len & 0xff, (~len >> 8) & 0xff };
			put(o, h, 5, true);
			s->block = len;
		}
		size_t k = n < s->block ? n : s->block;
		put(o, p, k, true);
		p += k;
		n -= k;
		s->block -= k;
		s->left -= k;
	}
}

int pk_png_write(int fd, const struct pk_fb *fb)
{
	if (fb->w <= 0 || fb->h <= 0 || fb->w > PK_PNG_MAX_W || fb->h > PK_PNG_MAX_W) {
		errno = EINVAL;
		return -1;
	}
	struct out o = { .fd = fd };
	static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	put(&o, sig, sizeof(sig), false);

	chunk_begin(&o, "IHDR", 13);
	put_be32(&o, (uint32_t)fb->w, true);
	put_be32(&o, (uint32_t)fb->h, true);
	static const unsigned char ihdr[5] = { 8, 2, 0, 0, 0 }; /* 8 bitar, RGB, deflate, filter, inte interlace */
	put(&o, ihdr, sizeof(ihdr), true);
	chunk_end(&o);

	chunk_begin(&o, "IDAT", (uint32_t)idat_size(fb->w, fb->h));
	static const unsigned char zhdr[2] = { 0x78, 0x01 }; /* deflate, 32K fönster, ingen nivå */
	put(&o, zhdr, sizeof(zhdr), true);
	struct stored s = { .left = raw_size(fb->w, fb->h), .adler = 1 };
	static const unsigned char filter = 0;
	for (int y = 0; y < fb->h && !o.err; y++) {
		stored_put(&o, &s, &filter, 1);
		/* Raden i bitar om 1024 pixlar: ingen buffert som växer med bredden. */
		unsigned char rgb[3 * 1024];
		for (int x0 = 0; x0 < fb->w; x0 += 1024) {
			const uint32_t *p = pk_fb_at(fb, x0, y);
			int n = fb->w - x0 < 1024 ? fb->w - x0 : 1024;
			for (int x = 0; x < n; x++) {
				rgb[3 * x] = p[x] >> 16;
				rgb[3 * x + 1] = p[x] >> 8;
				rgb[3 * x + 2] = p[x];
			}
			stored_put(&o, &s, rgb, 3 * (size_t)n);
		}
	}
	put_be32(&o, s.adler, true);
	chunk_end(&o);

	chunk_begin(&o, "IEND", 0);
	chunk_end(&o);
	flush(&o);
	if (o.err) {
		errno = o.err;
		return -1;
	}
	return 0;
}
