/*
 * Strömknappen som logik utan klocka: släpps den före PK_POWERKEY_LONG_US är det ett kort tryck
 * (vid släpp); hålls den så länge är det ett långt, medan den fortfarande hålls (pk_powerkey_tick
 * vid pk_powerkey_deadline). Kärnans upprepning (value 2) ignoreras, och efter ett långt tryck
 * händer inget mer förrän knappen släppts. Tiderna kommer utifrån, så testerna kör med falsk klocka.
 */
#ifndef PK_POWERKEY_H
#define PK_POWERKEY_H

#include <stdbool.h>
#include <stdint.h>

#define PK_POWERKEY_LONG_US 700000

enum pk_power_action { PK_POWER_NONE, PK_POWER_SHORT, PK_POWER_LONG };

struct pk_powerkey {
	bool down;
	bool fired;    /* det långa trycket är redan givet: släppet ger inget */
	uint64_t long_at; /* när trycket blir långt, 0 = inget väntar */
};

void pk_powerkey_init(struct pk_powerkey *k);
/* En EV_KEY-händelse; andra koder än KEY_POWER ignoreras. */
enum pk_power_action pk_powerkey_key(struct pk_powerkey *k, unsigned code, int value, uint64_t now_us);
/* Klockan har gått: ett långt tryck om knappen hållits länge nog. */
enum pk_power_action pk_powerkey_tick(struct pk_powerkey *k, uint64_t now_us);
/* När pk_powerkey_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_powerkey_deadline(const struct pk_powerkey *k);
/* Knappen är inte längre nere (SYN_DROPPED, förlorad enhet): släpp utan att något händer. */
void pk_powerkey_release(struct pk_powerkey *k);

#endif
