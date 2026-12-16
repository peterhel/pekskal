/*
 * Pekskärm via evdev, multitouch protokoll B. Parsern är skild från fd:n så att den kan
 * matas med inspelade struct input_event i tester.
 */
#ifndef PK_TOUCH_H
#define PK_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#include <linux/input.h>

/* Pekskärmens fingrar, och ett till för kontrollsocketens syntetiska tryck (ctl.h), så att de
 * aldrig krockar. Mottagarna (tangentbord, wayland, volymlist) räknar med PK_TOUCH_SLOTS. */
#define PK_TOUCH_DEV_SLOTS 10
#define PK_TOUCH_SYNTH_SLOT PK_TOUCH_DEV_SLOTS
#define PK_TOUCH_SLOTS (PK_TOUCH_DEV_SLOTS + 1)

enum pk_touch_type { PK_TOUCH_DOWN, PK_TOUCH_MOTION, PK_TOUCH_UP };

struct pk_touch_event {
	enum pk_touch_type type;
	int slot;
	int x, y;      /* skärmpixlar; för UP den senaste positionen */
	uint64_t t_us; /* kärnans tidsstämpel (CLOCK_MONOTONIC när fd:n öppnats med pk_touch_open) */
};

typedef void (*pk_touch_cb)(void *data, const struct pk_touch_event *ev);
/* En tangent från pekskärmens ström (Goodix: hemknappen som KEY_LEFTMETA). value 1 ned, 0 upp. */
typedef void (*pk_touch_key_cb)(void *data, unsigned code, int value, uint64_t t_us);

/* Vändning efter skalning, i skärmens koordinater: först byte av axlar, sedan spegling. */
enum {
	PK_TOUCH_SWAP_XY = 1 << 0,
	PK_TOUCH_INVERT_X = 1 << 1,
	PK_TOUCH_INVERT_Y = 1 << 2,
};

struct pk_touch_axis {
	int min, max; /* från EVIOCGABS */
	int px;       /* skärmens pixlar längs den axel enhetens axel hamnar på */
};

struct pk_touch {
	int fd;
	unsigned flags; /* PK_TOUCH_SWAP_XY osv. */
	struct pk_touch_axis ax, ay;
	int slot;
	bool dropped; /* SYN_DROPPED: släng tills nästa SYN_REPORT */
	struct {
		int id; /* -1 = inget finger */
		int raw_x, raw_y;
		bool down;  /* fingret är rapporterat som nere */
		bool dirty; /* ändrat sedan senaste SYN_REPORT */
	} s[PK_TOUCH_DEV_SLOTS];
	pk_touch_cb cb;
	void *data;
	pk_touch_key_cb key_cb; /* bara KEY_LEFTMETA; NULL = ignoreras. Sätts efter init/open. */
	void *key_data;
	/* Läs alla slots för en ABS_MT-kod (EVIOCGMTSLOTS). NULL = går inte; tester sätter en egen. */
	int (*get_slots)(struct pk_touch *t, unsigned code, int32_t *vals, int n);
};

/* Skala ett ABS-värde i [min, max] till [0, px-1]. */
int pk_abs_to_px(int v, int min, int max, int px);

/* Sätt upp parsern utan fd (tester). */
void pk_touch_init(struct pk_touch *t, struct pk_touch_axis ax, struct pk_touch_axis ay,
		   pk_touch_cb cb, void *data);
/*
 * Mata en händelse; cb anropas vid SYN_REPORT för varje ändrat finger. Efter SYN_DROPPED
 * slängs paketet och alla slots läses om via get_slots vid nästa SYN_REPORT.
 */
void pk_touch_feed(struct pk_touch *t, const struct input_event *ev);

/* Öppna enheten, läs ABS-intervallen, sätt CLOCK_MONOTONIC. w_px x h_px är skärmen. -1 vid fel. */
int pk_touch_open(struct pk_touch *t, const char *path, int w_px, int h_px, unsigned flags,
		  pk_touch_cb cb, void *data);
/* Läs allt som finns på fd:n (icke-blockerande) och mata parsern. -1 vid fel. */
int pk_touch_read(struct pk_touch *t);
void pk_touch_close(struct pk_touch *t);

#endif
