#include "volkeys.h"

#include <string.h>

#include <linux/input.h>

void pk_volkeys_init(struct pk_volkeys *k)
{
	memset(k, 0, sizeof(*k));
}

enum pk_vol_action pk_volkeys_key(struct pk_volkeys *k, unsigned code, int value, uint64_t now_us)
{
	if ((code != KEY_VOLUMEUP && code != KEY_VOLUMEDOWN) || value == 2)
		return PK_VOL_NONE;
	bool *key = code == KEY_VOLUMEUP ? &k->up : &k->down;
	bool down = value != 0;
	if (*key == down)
		return PK_VOL_NONE;
	*key = down;
	k->next = 0;
	if (!down) {
		if (!k->up && !k->down)
			k->both = false;
		return PK_VOL_NONE;
	}
	if (k->both)
		return PK_VOL_NONE;
	if (k->up && k->down) {
		k->both = true;
		return PK_VOL_MUTE;
	}
	k->next = now_us + PK_VOLKEYS_DELAY_US;
	return code == KEY_VOLUMEUP ? PK_VOL_UP : PK_VOL_DOWN;
}

void pk_volkeys_sync(struct pk_volkeys *k, bool up, bool down, uint64_t now_us)
{
	if (k->up && !up)
		pk_volkeys_key(k, KEY_VOLUMEUP, 0, now_us);
	if (k->down && !down)
		pk_volkeys_key(k, KEY_VOLUMEDOWN, 0, now_us);
}

enum pk_vol_action pk_volkeys_tick(struct pk_volkeys *k, uint64_t now_us)
{
	if (!k->next || now_us < k->next)
		return PK_VOL_NONE;
	/* Sen väckning: ett steg, och nästa en period fram från nu i stället för en skur. */
	k->next += PK_VOLKEYS_REPEAT_US;
	if (k->next <= now_us)
		k->next = now_us + PK_VOLKEYS_REPEAT_US;
	return k->up ? PK_VOL_UP : PK_VOL_DOWN;
}

uint64_t pk_volkeys_deadline(const struct pk_volkeys *k)
{
	return k->next;
}
