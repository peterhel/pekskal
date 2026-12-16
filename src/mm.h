/* Millimeter till pixlar. Pekzoner och storlekar anges i mm, ritas i px. */
#ifndef PK_MM_H
#define PK_MM_H

#define PK_DEFAULT_W_MM 94
#define PK_DEFAULT_H_MM 151

struct pk_metrics {
	int w_px, h_px;
	int w_mm, h_mm;
};

/* Avrundat till närmaste pixel. */
int pk_mm_to_px_x(const struct pk_metrics *m, double mm);
int pk_mm_to_px_y(const struct pk_metrics *m, double mm);

#endif
