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
