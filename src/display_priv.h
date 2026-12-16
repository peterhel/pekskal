/* Delad struktur för backends. Bara display_*.c inkluderar den här. */
#ifndef PK_DISPLAY_PRIV_H
#define PK_DISPLAY_PRIV_H

#include "display.h"

struct pk_display_ops {
	int (*flip)(struct pk_display *d);
	int (*dispatch)(struct pk_display *d);
	void (*close)(struct pk_display *d);
	int (*set_power)(struct pk_display *d, bool on); /* NULL = bara flaggan (headless) */
};

struct pk_display {
	const struct pk_display_ops *ops;
	struct pk_fb buf[2];
	int front;
	bool pending;
	bool off; /* DPMS off */
	int fd;
	int w_mm, h_mm;
	pk_flip_cb flip_cb;
	void *flip_data;
};

/* Gemensamt slut på en flip: byt front och säg till. */
void pk_display_flip_done(struct pk_display *d, uint64_t t_us);

#endif
