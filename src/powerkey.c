#include "powerkey.h"

#include <string.h>

#include <linux/input.h>

void pk_powerkey_init(struct pk_powerkey *k)
{
	memset(k, 0, sizeof(*k));
}

enum pk_power_action pk_powerkey_key(struct pk_powerkey *k, unsigned code, int value, uint64_t now_us)
{
	if (code != KEY_POWER || value == 2 || k->down == (value != 0))
		return PK_POWER_NONE;
	if (value) {
		k->down = true;
		k->fired = false;
		k->long_at = now_us + PK_POWERKEY_LONG_US;
		return PK_POWER_NONE;
	}
	/* Släpp: långt om tiden gått men tick inte hunnit (sen väckning), annars kort. */
	enum pk_power_action a = k->fired ? PK_POWER_NONE : now_us >= k->long_at ? PK_POWER_LONG : PK_POWER_SHORT;
	pk_powerkey_release(k);
	return a;
}

enum pk_power_action pk_powerkey_tick(struct pk_powerkey *k, uint64_t now_us)
{
	if (!k->down || k->fired || now_us < k->long_at)
		return PK_POWER_NONE;
	k->fired = true;
	k->long_at = 0;
	return PK_POWER_LONG;
}

uint64_t pk_powerkey_deadline(const struct pk_powerkey *k)
{
	return k->down && !k->fired ? k->long_at : 0;
}

void pk_powerkey_release(struct pk_powerkey *k)
{
	k->down = k->fired = false;
	k->long_at = 0;
}
