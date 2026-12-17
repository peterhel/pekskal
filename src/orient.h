/*
 * Plattans läge ur accelerometern (IIO i sysfs, ingen sensorfwd) och rotationslåset.
 * - Läget är kvartsvarv medurs som bilden vrids på panelen: 0 stående, 1 liggande med panelens
 *   överkant åt vänster (bildens överkant längs panelens högra kant), 2 upp och ned, 3 liggande
 *   åt andra hållet. Samma tal som pk_comp_set_rot (surface.h); i pkctl är det 0, 90, 180, 270.
 * - Vid start letas den första enheten med in_accel_x_raw upp under root (iio:deviceN). Värdena
 *   rättas med in_accel_mount_matrix (eller mount_matrix; saknas den: identitet) till plattans
 *   axlar: x åt höger, y uppåt, z ut ur skärmen. Stående upprätt ger y > 0.
 * - Beslutet (pk_orient_decide): vinkeln i skärmens plan, atan2(x, y). Läget byts först när
 *   vinkeln ligger PK_ORIENT_HYST_DEG bortom gränsen (45°) från det nuvarande lägets mitt, och
 *   samma nya läge har hållit i PK_ORIENT_STABLE_US. Ligger plattan nästan plant (lutning under
 *   PK_ORIENT_TILT_DEG) räknas inget.
 * - Läsning bara när den behövs (pk_orient_set_active): skärmen på och rotationen inte låst.
 *   Då pollas sensorn var PK_ORIENT_POLL_US (högst 4 Hz), och första gången sätts
 *   sampling_frequency till det lägsta tillgängliga som räcker; det gamla värdet skrivs tillbaka
 *   i pk_orient_finish.
 * - Låset (pk_orient_set_lock): -1 = auto (sensorn), annars ett fast läge. Sparas i lock_path
 *   ('auto' eller 0/90/180/270); saknas filen gäller auto.
 * Ingen klocka här inne: tiderna kommer utifrån; main väcker pk_orient_tick vid pk_orient_deadline.
 */
#ifndef PK_ORIENT_H
#define PK_ORIENT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define PK_ORIENT_ROOT "/sys/bus/iio/devices"
#define PK_ORIENT_LOCK "/var/lib/pekskal/rotation" /* låset, överlever omstart */
#define PK_ORIENT_POLL_US 250000ULL                /* 4 Hz */
#define PK_ORIENT_HZ 4.0
#define PK_ORIENT_HYST_DEG 35.0
#define PK_ORIENT_STABLE_US 500000ULL
#define PK_ORIENT_TILT_DEG 25.0
#define PK_ORIENT_PATH_MAX 256

struct pk_orient {
	char dir[PK_ORIENT_PATH_MAX];       /* sensorns katalog, "" = ingen sensor */
	double mount[9];                    /* radvis: x' = m[0] x + m[1] y + m[2] z, … */
	char freq_path[PK_ORIENT_PATH_MAX + 48]; /* sampling_frequency, "" = finns inte */
	char freq_saved[32];                /* värdet före oss, "" = inte ändrat */
	bool freq_done;                     /* frekvensen är vald (en gång) */
	char lock_path[PK_ORIENT_PATH_MAX]; /* "" = sparas inte */
	int lock;                           /* -1 = auto, annars 0..3 */
	int cur;                            /* sensorns beslutade läge, 0..3 */
	int cand;                           /* nytt läge som väntar på att hålla, -1 = inget */
	uint64_t cand_since;
	bool active;                        /* läses (skärmen på, inte låst, sensor finns) */
	uint64_t next_at;                   /* nästa läsning, 0 = ingen */
	bool read_failed;                   /* en rad per tapp */
	FILE *log;
};

/* Leta sensorn under root (NULL eller "" = ingen sensor) och läs låset ur lock_path (NULL = sparas
 * inte). Läget är 0 tills sensorn sagt något. */
void pk_orient_init(struct pk_orient *o, const char *root, const char *lock_path, FILE *log);
/* Skriv tillbaka sampling_frequency om vi ändrat den. */
void pk_orient_finish(struct pk_orient *o);
/* Det läge som gäller: låset, annars sensorns. */
int pk_orient_get(const struct pk_orient *o);
/* -1 = auto, 0..3 = låst där. Sparas; -1 om filen inte gick att skriva (låset gäller ändå).
 * Låses det upp börjar sensorn från det låsta läget, så att bilden inte hoppar. */
int pk_orient_set_lock(struct pk_orient *o, int lock);
/* Skärmen på eller av: läsning bara med skärmen på, sensor och auto. */
void pk_orient_set_active(struct pk_orient *o, bool screen_on, uint64_t now_us);
uint64_t pk_orient_deadline(const struct pk_orient *o);
/* Läs sensorn om det är dags. true om läget (pk_orient_get) ändrades. */
bool pk_orient_tick(struct pk_orient *o, uint64_t now_us);
/* Ett rättat värde (plattans axlar, vilken skala som helst). true om läget ändrades. */
bool pk_orient_decide(struct pk_orient *o, double x, double y, double z, uint64_t now_us);
/* Rättat värde ur rått med mount_matrix. */
void pk_orient_mount(const struct pk_orient *o, const double raw[3], double out[3]);
/* "a, b, c; d, e, f; g, h, i" till m. -1 om texten inte är nio tal. */
int pk_orient_parse_matrix(const char *s, double m[9]);
/* Lägsta frekvens i listan avail (tal med mellanrum) som är minst hz, annars den högsta; i out.
 * -1 om listan är tom. */
int pk_orient_pick_freq(const char *avail, double hz, char *out, size_t size);

#endif
