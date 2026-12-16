/*
 * Värdtester för strömknappen: knapplogiken med falsk klocka. Värdens /dev/input rörs aldrig.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input.h>

#include "powerkey.h"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

#define CHECK_EQ(a, b)                                                                     \
	do {                                                                               \
		long long _a = (a), _b = (b);                                              \
		checks++;                                                                  \
		if (_a != _b) {                                                            \
			failed++;                                                          \
			fprintf(stderr, "%s:%d: FEL: %s = %lld, väntade %lld\n", __FILE__, \
				__LINE__, #a, _a, _b);                                     \
		}                                                                          \
	} while (0)

#define MS 1000ULL

static void test_powerkey(void)
{
	struct pk_powerkey k;
	pk_powerkey_init(&k);
	uint64_t t = 1000 * MS;
	CHECK_EQ(pk_powerkey_deadline(&k), 0);

	/* Kort: inget vid ned, kort vid släpp före 700 ms. */
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_deadline(&k), t + 700 * MS);
	CHECK_EQ(pk_powerkey_tick(&k, t + 699 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 699 * MS), PK_POWER_SHORT);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);
	CHECK_EQ(pk_powerkey_tick(&k, t + 800 * MS), PK_POWER_NONE);

	/* Långt: vid 700 ms medan knappen hålls, en gång; släppet ger inget. Upprepning ignoreras. */
	t = 3000 * MS;
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 2, t + 300 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t + 400 * MS), PK_POWER_NONE); /* dubbel ned */
	CHECK_EQ(pk_powerkey_deadline(&k), t + 700 * MS);
	CHECK_EQ(pk_powerkey_tick(&k, t + 700 * MS), PK_POWER_LONG);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);
	CHECK_EQ(pk_powerkey_tick(&k, t + 900 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 2, t + 950 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 2000 * MS), PK_POWER_NONE);

	/* Sen väckning: släppt efter 700 ms utan att tick hann = långt, inte kort. */
	t = 6000 * MS;
	pk_powerkey_key(&k, KEY_POWER, 1, t);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 700 * MS), PK_POWER_LONG);

	/* Släpp utan ned, andra knappar: inget. */
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_VOLUMEUP, 1, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);

	/* Tappad (SYN_DROPPED): släppt utan handling, och nästa tryck börjar om. */
	t = 9000 * MS;
	pk_powerkey_key(&k, KEY_POWER, 1, t);
	pk_powerkey_release(&k);
	CHECK_EQ(pk_powerkey_deadline(&k), 0);
	CHECK_EQ(pk_powerkey_tick(&k, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 800 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 1, t + 900 * MS), PK_POWER_NONE);
	CHECK_EQ(pk_powerkey_key(&k, KEY_POWER, 0, t + 1000 * MS), PK_POWER_SHORT);
}

int main(void)
{
	test_powerkey();
	if (failed) {
		fprintf(stderr, "%d av %d kontroller föll\n", failed, checks);
		return 1;
	}
	printf("ok: %d kontroller (strömknapp)\n", checks);
	return 0;
}
