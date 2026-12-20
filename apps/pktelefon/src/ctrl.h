/*
 * baresips ctrl_tcp: JSON i netstrings på en TCP-socket (127.0.0.1, standard port 4444).
 *
 *   kommando: {"command":"dial","params":"0701234567","token":"7"}
 *   svar:     {"response":true,"ok":true,"data":"…","token":"7"}
 *   händelse: {"event":true,"class":"call","type":"CALL_INCOMING","id":"…",
 *              "peeruri":"sip:0701234567@…","peerdisplayname":"…","param":"…"}
 *
 * Kommandona appen använder: dial NUMMER, accept [ID], hangup [ID], sndcode TECKEN (DTMF), mute
 * (växlar mikrofonen för samtalet), reginfo och listcalls (samtalen som redan finns). Här tolkas
 * meddelandena till en struct och kommandona byggs; själva förbindelsen sköts av bclient.c.
 */
#ifndef PT_CTRL_H
#define PT_CTRL_H

#include <stdbool.h>
#include <stddef.h>

enum pt_kind { PT_MSG_OTHER, PT_MSG_EVENT, PT_MSG_RESPONSE };

enum pt_ev {
	PT_EV_OTHER,
	PT_EV_REGISTER_OK,
	PT_EV_REGISTER_FAIL,
	PT_EV_UNREGISTERING,
	PT_EV_CALL_INCOMING,
	PT_EV_CALL_OUTGOING,
	PT_EV_CALL_RINGING,
	PT_EV_CALL_PROGRESS,
	PT_EV_CALL_ANSWERED,
	PT_EV_CALL_ESTABLISHED,
	PT_EV_CALL_CLOSED,
};

struct pt_msg {
	enum pt_kind kind;
	enum pt_ev ev;
	char type[32];     /* händelsens typ som baresip skrev den */
	char id[96];       /* samtalets id */
	char peer[128];    /* peeruri */
	char name[96];     /* peerdisplayname */
	char param[160];   /* händelsens param (CALL_CLOSED: orsaken) */
	bool ok;           /* svar */
	char data[1024];   /* svarets data (kortad) */
	char token[32];
};

/* Token på kommandona, så att svaren går att para ihop. */
#define PT_TOK_DIAL "dial"
#define PT_TOK_MUTE "mute"
#define PT_TOK_REGINFO "reginfo"
#define PT_TOK_LISTCALLS "listcalls"

/*
 * Ett samtal ur svaret på listcalls. baresip 1.1.0 skriver
 *
 *   \n--- Active calls (1) ---\n> [line 1, id 2371b1e0-…]  0:00:00   INCOMING             sip:1000@…\n\n
 *
 * ('>' före det aktuella samtalet; tillstånden INCOMING, OUTGOING, RINGING, EARLY, ESTABLISHED, …).
 * Radbrytningarna har blivit mellanslag i data (json.h), så posterna letas upp på "[line ".
 */
struct pt_call_info {
	char id[96];
	char state[16];
	char peer[128];
	long secs;    /* samtalets tid */
	bool current; /* '>' */
};

#define PT_CALLS_MAX 4
/* Tolka ett meddelande (JSON, n byte). -1 om det inte är JSON eller inte ett objekt. */
int pt_ctrl_parse(const char *json, size_t n, struct pt_msg *m);
/* Samtalen i listcalls-svaret data, högst max till out. Antalet samtal (kan vara fler än max). */
int pt_ctrl_calls(const char *data, struct pt_call_info *out, int max);
/* Händelsetypens namn till enum. */
enum pt_ev pt_ctrl_ev(const char *type);
/*
 * Kommandot som netstring (malloc, *len byte): {"command":cmd,"params":params,"token":token}.
 * params och token får vara NULL (utelämnas). NULL vid slut på minne.
 */
char *pt_ctrl_cmd(const char *cmd, const char *params, const char *token, size_t *len);
/*
 * Numret ur en SIP-URI: "sip:0701234567@exempel.se;transport=udp" → "0701234567", "<sip:…>" och
 * "tel:" likaså. Utan '@' hela delen efter schemat. Skrivs till out (n byte).
 */
void pt_ctrl_number(const char *uri, char *out, size_t n);

#endif
