/*
 * Pekzoner: en lista med rektanglar i mm, omräknade till skärmpixlar en gång. Träff = första
 * zonen i listan som innehåller punkten, så den som läggs in först ligger överst.
 */
#ifndef PK_ZONES_H
#define PK_ZONES_H

#include "fb.h"
#include "mm.h"

#define PK_ZONES_MAX 64
/* Smalare än så missar fingret (3 mm gjorde det på plattan). */
#define PK_ZONE_MIN_MM 8.0

struct pk_zone {
	int id;
	double x_mm, y_mm, w_mm, h_mm; /* skärmkoordinater i mm */
	struct pk_rect px;
};

struct pk_zones {
	struct pk_zone z[PK_ZONES_MAX];
	int n;
};

/* Kanter avrundas var för sig, så zoner som möts i mm möts i px utan glapp. */
struct pk_rect pk_mm_rect(const struct pk_metrics *m, double x, double y, double w, double h);

void pk_zones_clear(struct pk_zones *zs);
/* -1 om listan är full eller zonen är smalare/lägre än PK_ZONE_MIN_MM. */
int pk_zones_add(struct pk_zones *zs, const struct pk_metrics *m, int id, double x_mm, double y_mm,
		 double w_mm, double h_mm);
/* Zonen som träffas av (x, y) i skärmpixlar, NULL om ingen. */
const struct pk_zone *pk_zones_hit(const struct pk_zones *zs, int x, int y);

#endif
