/*
 * Volymknapparna som logik utan klocka: ned ger ett steg direkt, hålls knappen kommer nästa efter
 * PK_VOLKEYS_DELAY_US och sedan var PK_VOLKEYS_REPEAT_US. Båda nere samtidigt = tyst, och sedan
 * händer inget mer förrän båda är släppta. Tiderna kommer utifrån, så testerna kör med falsk
 * klocka; main väcks av en timerfd vid pk_volkeys_deadline.
 */
#ifndef PK_VOLKEYS_H
#define PK_VOLKEYS_H

#include <stdbool.h>
#include <stdint.h>

#define PK_VOLKEYS_DELAY_US 400000
#define PK_VOLKEYS_REPEAT_US 120000

enum pk_vol_action { PK_VOL_NONE, PK_VOL_UP, PK_VOL_DOWN, PK_VOL_MUTE };

struct pk_volkeys {
	bool up, down; /* nere */
	bool both;     /* båda har varit nere: vänta tills båda släppts */
	uint64_t next; /* nästa upprepning, 0 = ingen */
};

void pk_volkeys_init(struct pk_volkeys *k);
/* En EV_KEY-händelse (value 1 ned, 0 upp; kärnans egen upprepning, 2, ignoreras). */
enum pk_vol_action pk_volkeys_key(struct pk_volkeys *k, unsigned code, int value, uint64_t now_us);
/* Släpp de knappar som är nere här men inte enligt up/down (efter SYN_DROPPED eller förlorad
 * enhet). Tryck som missats matas inte: ett steg ska komma från ett tryck man ser. */
void pk_volkeys_sync(struct pk_volkeys *k, bool up, bool down, uint64_t now_us);
/* Klockan har gått: en upprepning om det är dags. */
enum pk_vol_action pk_volkeys_tick(struct pk_volkeys *k, uint64_t now_us);
/* När pk_volkeys_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_volkeys_deadline(const struct pk_volkeys *k);

#endif
