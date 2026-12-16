/*
 * Text via freetype. Varje glyf rasteriseras en gång per storlek till en grå 8-bitarsbild i en
 * cache; vid ritning blandas den mot pixlarna som redan finns i bufferten (ytans egen bakgrund).
 * Bara de tecken och storlekar som faktiskt används hamnar i cachen.
 */
#ifndef PK_FONT_H
#define PK_FONT_H

#include <stdint.h>

#include "fb.h"

struct pk_font;

/* NULL vid fel (orsaken på stderr). */
struct pk_font *pk_font_open(const char *path);
void pk_font_close(struct pk_font *f);

/* Avkoda ett UTF-8-tecken ur *s och flytta fram. Trasiga byte blir U+FFFD. 0 vid strängslut. */
uint32_t pk_utf8_next(const char **s);

/* Radens höjd över och under baslinjen i px för storleken size_px. */
void pk_font_vmetrics(struct pk_font *f, int size_px, int *ascent, int *descent);
/* Pennans steg i px för ett tecken. */
int pk_font_advance(struct pk_font *f, int size_px, uint32_t cp);
/* Bredd i px för texten. */
int pk_font_width(struct pk_font *f, int size_px, const char *utf8);
/* Rita texten med baslinjen vid y och början vid x, klippt mot clip. Returnerar x efter texten. */
int pk_font_draw(struct pk_font *f, int size_px, struct pk_fb *fb, struct pk_rect clip, int x,
		 int y, const char *utf8, uint32_t color);
/* Rita texten centrerad i r. */
void pk_font_draw_centered(struct pk_font *f, int size_px, struct pk_fb *fb, struct pk_rect r,
			   const char *utf8, uint32_t color);

/* Antal glyfer och byte bitmapsdata i cachen (för RSS-uppskattning). */
void pk_font_cache_stats(const struct pk_font *f, int *glyphs, long *bytes);

#endif
