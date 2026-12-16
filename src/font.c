#include "font.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

struct glyph {
	uint32_t cp;
	int size;
	int w, h;          /* bitmap, pitch = w */
	int left, top;     /* från pennan till bitmapens övre vänstra hörn (top uppåt) */
	int advance;
	uint8_t *bits;
};

struct pk_font {
	FT_Library lib;
	FT_Face face;
	int cur_size; /* storlek satt i face, 0 = ingen */
	struct glyph *g;
	int n, cap;
};

struct pk_font *pk_font_open(const char *path)
{
	struct pk_font *f = calloc(1, sizeof(*f));
	if (!f)
		return NULL;
	if (FT_Init_FreeType(&f->lib)) {
		fprintf(stderr, "pekskal: freetype gick inte att starta\n");
		free(f);
		return NULL;
	}
	if (FT_New_Face(f->lib, path, 0, &f->face)) {
		fprintf(stderr, "pekskal: %s: kan inte läsa fonten\n", path);
		FT_Done_FreeType(f->lib);
		free(f);
		return NULL;
	}
	return f;
}

void pk_font_close(struct pk_font *f)
{
	if (!f)
		return;
	for (int i = 0; i < f->n; i++)
		free(f->g[i].bits);
	free(f->g);
	FT_Done_Face(f->face);
	FT_Done_FreeType(f->lib);
	free(f);
}

uint32_t pk_utf8_next(const char **sp)
{
	const unsigned char *s = (const unsigned char *)*sp;
	if (!*s)
		return 0;
	int n = *s < 0x80 ? 0 : (*s & 0xe0) == 0xc0 ? 1 : (*s & 0xf0) == 0xe0 ? 2 : (*s & 0xf8) == 0xf0 ? 3 : -1;
	if (n < 0) {
		(*sp)++;
		return 0xfffd;
	}
	uint32_t cp = n ? *s & (0x3f >> n) : *s;
	for (int i = 1; i <= n; i++) {
		if ((s[i] & 0xc0) != 0x80) {
			*sp += i;
			return 0xfffd;
		}
		cp = cp << 6 | (s[i] & 0x3f);
	}
	*sp += n + 1;
	return cp;
}

static void set_size(struct pk_font *f, int size)
{
	if (f->cur_size != size) {
		FT_Set_Pixel_Sizes(f->face, 0, size);
		f->cur_size = size;
	}
}

static const struct glyph *get(struct pk_font *f, int size, uint32_t cp)
{
	for (int i = 0; i < f->n; i++)
		if (f->g[i].cp == cp && f->g[i].size == size)
			return &f->g[i];
	if (f->n == f->cap) {
		int cap = f->cap ? f->cap * 2 : 64;
		struct glyph *g = realloc(f->g, cap * sizeof(*g));
		if (!g)
			return NULL;
		f->g = g;
		f->cap = cap;
	}
	set_size(f, size);
	struct glyph *g = &f->g[f->n];
	memset(g, 0, sizeof(*g));
	g->cp = cp;
	g->size = size;
	/*
	 * Saknas glyfen blir det index 0 (tom ruta), som också cachas. Inbäddade bitmappar kan vara
	 * 1 bit/pixel; dem tar vi inte, och allt som ändå inte är grå 8-bit ritas som tomt.
	 */
	if (FT_Load_Char(f->face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP))
		return NULL;
	FT_GlyphSlot s = f->face->glyph;
	if (s->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY && s->bitmap.pitch > 0) {
		g->w = s->bitmap.width;
		g->h = s->bitmap.rows;
	}
	g->left = s->bitmap_left;
	g->top = s->bitmap_top;
	g->advance = (int)((s->advance.x + 32) >> 6);
	if (g->w && g->h) {
		g->bits = malloc((size_t)g->w * g->h);
		if (!g->bits)
			return NULL;
		for (int y = 0; y < g->h; y++)
			memcpy(g->bits + y * g->w, s->bitmap.buffer + y * s->bitmap.pitch, g->w);
	}
	f->n++;
	return g;
}

void pk_font_vmetrics(struct pk_font *f, int size_px, int *ascent, int *descent)
{
	set_size(f, size_px);
	*ascent = (int)((f->face->size->metrics.ascender + 32) >> 6);
	*descent = (int)((-f->face->size->metrics.descender + 32) >> 6);
}

int pk_font_advance(struct pk_font *f, int size_px, uint32_t cp)
{
	const struct glyph *g = get(f, size_px, cp);
	return g ? g->advance : 0;
}

int pk_font_width(struct pk_font *f, int size_px, const char *s)
{
	int w = 0;
	for (uint32_t cp; (cp = pk_utf8_next(&s));)
		w += pk_font_advance(f, size_px, cp);
	return w;
}

static uint32_t blend(uint32_t bg, uint32_t fg, unsigned a)
{
	uint32_t out = 0;
	for (int sh = 0; sh <= 16; sh += 8) {
		int b = bg >> sh & 0xff, c = fg >> sh & 0xff;
		out |= (uint32_t)(b + ((c - b) * (int)a + 127) / 255) << sh;
	}
	return out;
}

int pk_font_draw(struct pk_font *f, int size_px, struct pk_fb *fb, struct pk_rect clip, int x,
		 int y, const char *s, uint32_t color)
{
	clip = pk_rect_intersect(clip, (struct pk_rect){ 0, 0, fb->w, fb->h });
	for (uint32_t cp; (cp = pk_utf8_next(&s));) {
		const struct glyph *g = get(f, size_px, cp);
		if (!g)
			continue;
		struct pk_rect gr = { x + g->left, y - g->top, g->w, g->h };
		struct pk_rect o = pk_rect_intersect(gr, clip);
		for (int py = o.y; py < o.y + o.h; py++) {
			const uint8_t *src = g->bits + (py - gr.y) * g->w + (o.x - gr.x);
			uint32_t *dst = pk_fb_at(fb, o.x, py);
			for (int px = 0; px < o.w; px++)
				if (src[px])
					dst[px] = src[px] == 255 ? color : blend(dst[px], color, src[px]);
		}
		x += g->advance;
	}
	return x;
}

void pk_font_draw_centered(struct pk_font *f, int size_px, struct pk_fb *fb, struct pk_rect r,
			   const char *s, uint32_t color)
{
	int asc, desc;
	pk_font_vmetrics(f, size_px, &asc, &desc);
	int w = pk_font_width(f, size_px, s);
	int y = r.y + (r.h - (asc + desc)) / 2 + asc;
	pk_font_draw(f, size_px, fb, r, r.x + (r.w - w) / 2, y, s, color);
}

void pk_font_cache_stats(const struct pk_font *f, int *glyphs, long *bytes)
{
	*glyphs = f->n;
	*bytes = 0;
	for (int i = 0; i < f->n; i++)
		*bytes += (long)f->g[i].w * f->g[i].h + sizeof(struct glyph);
}
