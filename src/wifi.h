/*
 * Wifi-vakten: plattans rtl8723bs (SDIO) tappar ibland nätet, både efter s2idle och i vaket läge,
 * och NetworkManager får inte tillbaka det själv (plattan nås inte förrän omstart).
 * - var PK_WIFI_POLL_MS skickas ett ICMP-eko till gatewayen för iface (default-rutten i
 *   /proc/net/route); blir ett eko obesvarat skickas nästa efter PK_WIFI_FAST_MS i stället;
 * - har gatewayen inte svarat på PK_WIFI_DEAD_MS: steg 1, 'nmcli device connect iface' (efter ett
 *   misslyckat handslag aktiverar NetworkManager inte alltid anslutningen igen själv); svarar den
 *   inte PK_WIFI_STEP_MS efter det: steg 2, 'nmcli radio wifi off', på igen; sedan steg 3, modulen
 *   ur och i (modprobe -r, modprobe); steg 2 och 3 slutar med samma connect; inte efter det heller:
 *   vila i PK_WIFI_RETRY_MS (inget nät i närheten?), sedan steg 1 igen. Stegen körs med sh -c i ett
 *   barn (ops->run), ett i taget, och loggas med barnets status (nmclis, utskriften går till loggen);
 * - efter en väckning ur s2idle (pk_wifi_resumed) ska gatewayen svara inom PK_WIFI_RESUME_MS,
 *   annars steg 1 direkt; vid start får NetworkManager PK_WIFI_START_MS på sig;
 * - ett svar nollställer allt, och att nätet kom tillbaka loggas med hur länge det var borta och
 *   vilket steg som tagits. Tappet loggas med om skärmen var av (governor powersave).
 * - stegen kan också tas för hand (pk_wifi_manual, wifimenyn): samma kommandon, ett i taget, och
 *   vakten går vidare från det steget om gatewayen inte svarar;
 * - läget för symbolen i textraden (pk_wifi_look) ur länken (pk_wifi_refresh: finns iface, är det
 *   uppe, signalen ur /proc/net/wireless), stegen och ekot; senaste felet sparas med sin tid.
 * Ingen klocka här inne: tiderna kommer utifrån; main väcker pk_wifi_tick vid pk_wifi_deadline.
 */
#ifndef PK_WIFI_H
#define PK_WIFI_H

#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define PK_WIFI_IFACE "wlan0"
#define PK_WIFI_ROUTE "/proc/net/route"
#define PK_WIFI_SYSNET "/sys/class/net"
#define PK_WIFI_WIRELESS "/proc/net/wireless"
#define PK_WIFI_POLL_MS 30000
#define PK_WIFI_FAST_MS 2000
#define PK_WIFI_DEAD_MS 60000
#define PK_WIFI_STEP_MS 60000
#define PK_WIFI_RETRY_MS 600000
#define PK_WIFI_RESUME_MS 10000
#define PK_WIFI_START_MS 120000
/* Den anslutning NetworkManager väljer för iface (den senast aktiva); väntar högst 40 s. */
#define PK_WIFI_CONNECT "nmcli -w 40 device connect "
#define PK_WIFI_RADIO "nmcli radio wifi off; sleep 2; nmcli radio wifi on; sleep 5; "
#define PK_WIFI_MODULE "modprobe -r r8723bs; sleep 2; modprobe r8723bs; sleep 5; "
#define PK_WIFI_CMD_MAX 128
#define PK_WIFI_ERR_MAX 64
#define PK_WIFI_TEXT_MAX 256

enum pk_wifi_step { PK_WIFI_OK, PK_WIFI_STEP_CONNECT, PK_WIFI_STEP_RADIO, PK_WIFI_STEP_MODULE, PK_WIFI_REST };

/* Symbolens läge: gatewayen svarar; inget eko (eller vila efter stegen); ett steg pågår; inget
 * gränssnitt eller det är nere (radion av). */
enum pk_wifi_look { PK_WIFI_LOOK_OK, PK_WIFI_LOOK_WARN, PK_WIFI_LOOK_FIXING, PK_WIFI_LOOK_DOWN };

struct pk_wifi_ops {
	/* Ett eko till gatewayen; svaret kommer via pk_wifi_answer. -1 = gick inte (ingen rutt). */
	int (*probe)(void *data);
	/* sh -c cmd i ett barn: pid, -1 vid fel. Barnets slut via pk_wifi_child. */
	pid_t (*run)(void *data, const char *cmd);
};

struct pk_wifi {
	const struct pk_wifi_ops *ops;
	void *data;
	FILE *log;
	char cmd[3][PK_WIFI_CMD_MAX]; /* steg 1, 2 och 3 */
	uint64_t poll_ms, fast_ms, dead_ms, step_ms, retry_ms, resume_ms;
	uint64_t ok_at;      /* senaste svaret (eller start/väckning, med anstånd) */
	uint64_t next_probe; /* nästa eko */
	bool waiting;        /* senaste ekot är obesvarat */
	uint64_t fast_until; /* efter en väckning: eko var fast_ms till dess */
	uint64_t lost_at;    /* första obesvarade ekot, 0 = inget tapp */
	enum pk_wifi_step step;
	uint64_t step_at;    /* när steget togs */
	pid_t child;         /* stegets barn, 0 = inget */
	bool off;            /* skärmen är av */
	int losses, fixes;   /* tapp och steg sedan start */
	char iface[16];
	const char *sysnet, *wireless; /* PK_WIFI_SYSNET, PK_WIFI_WIRELESS (testerna sätter egna) */
	bool watching;       /* ekot går (main); utan det bara länken och stegen för hand */
	bool present, up;    /* iface finns och är uppe (pk_wifi_refresh) */
	int signal;          /* dBm, 0 = okänt */
	char err[PK_WIFI_ERR_MAX]; /* senaste felet, "" = inget */
	uint64_t err_at;
};

/* Med tiderna PK_WIFI_*, stegen PK_WIFI_CONNECT, PK_WIFI_RADIO och PK_WIFI_MODULE för iface (NULL =
 * PK_WIFI_IFACE); första ekot direkt, och inget steg före now_us + PK_WIFI_START_MS. */
void pk_wifi_init(struct pk_wifi *w, const struct pk_wifi_ops *ops, void *data, FILE *log, const char *iface,
		  uint64_t now_us);
/* När pk_wifi_tick ska köras härnäst. */
uint64_t pk_wifi_deadline(const struct pk_wifi *w);
void pk_wifi_tick(struct pk_wifi *w, uint64_t now_us);
/* Gatewayen har svarat. */
void pk_wifi_answer(struct pk_wifi *w, uint64_t now_us);
/* Plattan har vaknat ur suspend: gatewayen ska svara inom resume_ms. */
void pk_wifi_resumed(struct pk_wifi *w, uint64_t now_us);
/* Ett barn har dött (pk_app_reap): true om det var stegets. Gick det fel blir det senaste felet. */
bool pk_wifi_child(struct pk_wifi *w, pid_t pid, int status, uint64_t now_us);
/* Steg step (CONNECT, RADIO eller MODULE) för hand, i ett barn som vaktens. -1 om ett steg redan
 * kör eller barnet inte gick att starta. */
int pk_wifi_manual(struct pk_wifi *w, enum pk_wifi_step step, uint64_t now_us);
/* Läs länken: finns iface under sysnet, är det uppe (IFF_UP), signalen i wireless. */
void pk_wifi_refresh(struct pk_wifi *w);
enum pk_wifi_look pk_wifi_look(const struct pk_wifi *w);
/*
 * 'svar=för N s sedan|- steg=-|anslut|radio|modul|vila tapp=N steg=N läge=ok|varning|återansluter|nere
 * adress=A|ingen signal=N dBm|- fel=för N s sedan: TEXT|-' för pkctl wifi-state.
 */
void pk_wifi_describe(const struct pk_wifi *w, uint64_t now_us, char *out, size_t size);
/* Wifimenyns statusrader, åtskilda av '\n': läget, adressen, signalen (om den är känd), senaste
 * felet och hur länge sedan. */
void pk_wifi_menu_text(const struct pk_wifi *w, uint64_t now_us, char *out, size_t size);

/* iface:s IPv4-adress i out (SIOCGIFADDR). -1 = ingen. */
int pk_wifi_addr(const char *iface, char *out, size_t size);
/* Finns sysnet/iface: 0 och *up efter IFF_UP i dess flags; -1 = finns inte. */
int pk_wifi_link(const char *sysnet, const char *iface, bool *up);
/* Signalnivån för iface i wireless (/proc/net/wireless) i dBm; 0 = okänd. */
int pk_wifi_signal(const char *wireless, const char *iface);

/* Gatewayen för default-rutten genom iface i route (/proc/net/route). -1 = ingen. */
int pk_wifi_gateway(const char *route, const char *iface, struct in_addr *gw);
/* En ICMP-socket (ping-socket, annars rå), icke-blockerande. -1 vid fel. */
int pk_wifi_ping_open(FILE *log);
/* Ett eko till gw med sekvensnumret seq. -1 vid fel (errno). */
int pk_wifi_ping_send(int fd, struct in_addr gw, uint16_t seq);
/* Läser allt som väntar på fd: antalet ekosvar. */
int pk_wifi_ping_read(int fd);

#endif
