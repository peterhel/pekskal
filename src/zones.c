#include "zones.h"

#include <stddef.h>

struct pk_rect pk_mm_rect(const struct pk_metrics *m, double x, double y, double w, double h)
{
	int x0 = pk_mm_to_px_x(m, x), y0 = pk_mm_to_px_y(m, y);
	int x1 = pk_mm_to_px_x(m, x + w), y1 = pk_mm_to_px_y(m, y + h);
	return (struct pk_rect){ x0, y0, x1 - x0, y1 - y0 };
}

void pk_zones_clear(struct pk_zones *zs)
{
	zs->n = 0;
}

int pk_zones_add(struct pk_zones *zs, const struct pk_metrics *m, int id, double x_mm, double y_mm,
		 double w_mm, double h_mm)
{
	if (zs->n == PK_ZONES_MAX || w_mm < PK_ZONE_MIN_MM || h_mm < PK_ZONE_MIN_MM)
		return -1;
	zs->z[zs->n++] = (struct pk_zone){ id, x_mm, y_mm, w_mm, h_mm,
					    pk_mm_rect(m, x_mm, y_mm, w_mm, h_mm) };
	return 0;
}

const struct pk_zone *pk_zones_hit(const struct pk_zones *zs, int x, int y)
{
	for (int i = 0; i < zs->n; i++)
		if (pk_rect_contains(zs->z[i].px, (struct pk_rect){ x, y, 1, 1 }))
			return &zs->z[i];
	return NULL;
}
