/*
 * Värdtester utan Wayland, baresip och ljudkort: netstrings, baresips meddelanden och kommandon,
 * telefonens tillstånd genom ett inkommande och ett utgående samtal, ytans vyer och träffar
 * (vyerna dumpas som PPM i build/) och ringsignalens mönster.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ctrl.h"
#include "netstr.h"
#include "phone.h"
#include "ring.h"
#include "ui.h"

#define FONT "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

static int failed, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			failed++;                                                    \
			fprintf(stderr, "%s:%d: FEL: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static void test_netstr(void)
{
	size_t n;
	char *s = pt_ns_encode("{\"a\":1}", 7, &n);
	CHECK(s && !strcmp(s, "7:{\"a\":1},") && n == 10);
	free(s);

	struct pt_ns d = { 0 };
	const char *msg;
	size_t len;
	/* Två meddelanden, matade en byte i taget: ute först när de kommit helt. */
	const char *in = "3:abc,0:,";
	int got = 0;
	for (const char *p = in; *p; p++) {
		CHECK(pt_ns_feed(&d, p, 1) == 0);
		int r;
		while ((r = pt_ns_next(&d, &msg, &len)) == 1) {
			if (got == 0)
				CHECK(len == 3 && !strcmp(msg, "abc") && p == in + 5);
			else
				CHECK(len == 0 && !strcmp(msg, "") && p[1] == 0);
			got++;
		}
		CHECK(r == 0);
	}
	CHECK(got == 2);
	/* Flera i samma läsning. */
	pt_ns_feed(&d, "1:x,2:yz,1:", 11);
	CHECK(pt_ns_next(&d, &msg, &len) == 1 && !strcmp(msg, "x"));
	CHECK(pt_ns_next(&d, &msg, &len) == 1 && !strcmp(msg, "yz"));
	CHECK(pt_ns_next(&d, &msg, &len) == 0);
	pt_ns_feed(&d, "q,", 2);
	CHECK(pt_ns_next(&d, &msg, &len) == 1 && !strcmp(msg, "q"));
	/* Trasigt: inget komma, bokstav i längden, för lång längd. */
	pt_ns_reset(&d);
	pt_ns_feed(&d, "2:abX", 5);
	CHECK(pt_ns_next(&d, &msg, &len) == -1);
	pt_ns_reset(&d);
	pt_ns_feed(&d, "x:", 2);
	CHECK(pt_ns_next(&d, &msg, &len) == -1);
	pt_ns_reset(&d);
	pt_ns_feed(&d, "9999999", 7);
	CHECK(pt_ns_next(&d, &msg, &len) == -1);
	pt_ns_reset(&d);
	pt_ns_feed(&d, "99999:", 6);
	CHECK(pt_ns_next(&d, &msg, &len) == -1); /* över PT_NS_MAX */
	pt_ns_free(&d);
}

static struct pt_msg parse(const char *js)
{
	struct pt_msg m;
	if (pt_ctrl_parse(js, strlen(js), &m))
		m.kind = -1;
	return m;
}

static void test_ctrl(void)
{
	size_t n;
	char *s = pt_ctrl_cmd("dial", "0123", PT_TOK_DIAL, &n);
	CHECK(s && !strcmp(s, "49:{\"command\":\"dial\",\"params\":\"0123\",\"token\":\"dial\"},"));
	CHECK(n == strlen(s));
	free(s);
	s = pt_ctrl_cmd("accept", NULL, NULL, &n);
	CHECK(s && !strcmp(s, "20:{\"command\":\"accept\"},"));
	free(s);
	s = pt_ctrl_cmd("dial", "a\"b", NULL, &n);
	CHECK(s && strstr(s, "\"params\":\"a\\\"b\"}"));
	free(s);

	struct pt_msg m = parse("{\"event\":true,\"class\":\"call\",\"type\":\"CALL_INCOMING\",\"accountaor\":\"sip:a@b\","
				"\"direction\":\"incoming\",\"peeruri\":\"sip:0701@exempel.invalid\","
				"\"peerdisplayname\":\"Någon\",\"id\":\"abc123\",\"param\":\"\"}");
	CHECK(m.kind == PT_MSG_EVENT && m.ev == PT_EV_CALL_INCOMING);
	CHECK(!strcmp(m.id, "abc123") && !strcmp(m.peer, "sip:0701@exempel.invalid") && !strcmp(m.name, "Någon"));
	m = parse("{\"response\":true,\"ok\":false,\"data\":\"fel\",\"token\":\"dial\"}");
	CHECK(m.kind == PT_MSG_RESPONSE && !m.ok && !strcmp(m.data, "fel") && !strcmp(m.token, "dial"));
	m = parse("{\"event\":true,\"class\":\"register\",\"type\":\"REGISTER_OK\"}");
	CHECK(m.kind == PT_MSG_EVENT && m.ev == PT_EV_REGISTER_OK);
	m = parse("{\"event\":true,\"type\":\"VU_TX_REPORT\"}");
	CHECK(m.kind == PT_MSG_EVENT && m.ev == PT_EV_OTHER);
	CHECK(parse("[1]").kind == (enum pt_kind)-1);
	CHECK(parse("{trasig").kind == (enum pt_kind)-1);

	char num[64];
	pt_ctrl_number("sip:0701234567@exempel.invalid;transport=udp", num, sizeof(num));
	CHECK(!strcmp(num, "0701234567"));
	pt_ctrl_number("<sips:+46701@x>", num, sizeof(num));
	CHECK(!strcmp(num, "+46701"));
	pt_ctrl_number("tel:112", num, sizeof(num));
	CHECK(!strcmp(num, "112"));
	pt_ctrl_number("0123456789", num, 5);
	CHECK(!strcmp(num, "0123"));

	/* listcalls i baresip 1.1.0:s format, som det kommer genom JSON (radbrytningar → mellanslag). */
	m = parse("{\"response\":true,\"ok\":true,\"data\":\"\\n--- Active calls (1) ---\\n> [line 1, id "
		  "2371b1e0-5f2a]  0:00:00   INCOMING             sip:1000@192.0.2.7\\n\\n\",\"token\":\"listcalls\"}");
	CHECK(m.kind == PT_MSG_RESPONSE && !strcmp(m.token, PT_TOK_LISTCALLS));
	struct pt_call_info ci[PT_CALLS_MAX];
	CHECK(pt_ctrl_calls(m.data, ci, PT_CALLS_MAX) == 1);
	CHECK(!strcmp(ci[0].id, "2371b1e0-5f2a") && !strcmp(ci[0].state, "INCOMING") &&
	      !strcmp(ci[0].peer, "sip:1000@192.0.2.7") && ci[0].secs == 0 && ci[0].current);
	/* Två: ett pågående (on hold) och det aktuella som ringer; ett tredje får inte plats. */
	const char *two = "\n--- Active calls (3) ---\n  [line 1, id a1]  1:02:03   ESTABLISHED  (on hold)  "
			  "sip:0701@x\n> [line 2, id b2]  0:00:05   INCOMING             <sip:0709@y>\n"
			  "  [line 3, id c3]  0:00:01   OUTGOING             sip:3@z\n\n";
	CHECK(pt_ctrl_calls(two, ci, 2) == 3);
	CHECK(!strcmp(ci[0].id, "a1") && !strcmp(ci[0].state, "ESTABLISHED") && ci[0].secs == 3723 &&
	      !strcmp(ci[0].peer, "sip:0701@x") && !ci[0].current);
	CHECK(!strcmp(ci[1].id, "b2") && !strcmp(ci[1].state, "INCOMING") && ci[1].secs == 5 &&
	      !strcmp(ci[1].peer, "<sip:0709@y>") && ci[1].current);
	CHECK(pt_ctrl_calls("\n--- Active calls (0) ---\n\n", ci, PT_CALLS_MAX) == 0);
	CHECK(pt_ctrl_calls("", ci, PT_CALLS_MAX) == 0);
}

static struct pt_msg ev(const char *type, const char *id, const char *peer)
{
	struct pt_msg m = { .kind = PT_MSG_EVENT, .ev = pt_ctrl_ev(type) };
	snprintf(m.type, sizeof(m.type), "%s", type);
	snprintf(m.id, sizeof(m.id), "%s", id);
	snprintf(m.peer, sizeof(m.peer), "%s", peer);
	return m;
}

static struct pt_msg resp(const char *token, bool ok, const char *data)
{
	struct pt_msg m = { .kind = PT_MSG_RESPONSE, .ok = ok };
	snprintf(m.token, sizeof(m.token), "%s", token);
	snprintf(m.data, sizeof(m.data), "%s", data);
	return m;
}

static void test_phone(void)
{
	struct pt_phone p;
	pt_phone_init(&p);
	CHECK(p.link == PT_L_CONNECTING && p.call == PT_C_IDLE);
	CHECK(pt_phone_link(&p, true) && p.link == PT_L_UP);
	struct pt_msg m = resp(PT_TOK_REGINFO, true, "\nUser Agents (1):\n> sip:x@y  \x1b[32mOK \x1b[;m\n");
	CHECK(pt_phone_msg(&p, &m, 0) && p.reg == PT_R_OK);
	m = resp(PT_TOK_REGINFO, true, "> sip:x@y  \x1b[31mERR\x1b[;m");
	CHECK(pt_phone_msg(&p, &m, 0) && p.reg == PT_R_FAIL);
	m = ev("REGISTER_OK", "", "");
	CHECK(pt_phone_msg(&p, &m, 0) && p.reg == PT_R_OK);
	CHECK(!pt_phone_msg(&p, &m, 0)); /* ingen ändring */

	/* Knappsatsen. */
	CHECK(!pt_phone_dial(&p)); /* inget nummer */
	CHECK(!pt_phone_del(&p));
	for (const char *k = "0123x"; *k; k++)
		pt_phone_key(&p, *k);
	CHECK(!strcmp(p.dial, "0123"));
	CHECK(pt_phone_del(&p) && !strcmp(p.dial, "012"));
	for (int i = 0; i < 40; i++)
		pt_phone_key(&p, '9');
	CHECK(strlen(p.dial) == PT_DIAL_MAX - 1);
	snprintf(p.dial, sizeof(p.dial), "0123");

	/* Utgående: visas direkt, id från CALL_OUTGOING, kopplas, läggs på hos den andra. */
	CHECK(pt_phone_dial(&p) && p.call == PT_C_OUTGOING && !strcmp(p.number, "0123") && !p.id[0]);
	CHECK(!pt_phone_dial(&p)); /* redan i samtal */
	m = ev("CALL_OUTGOING", "c1", "sip:0123@exempel.invalid");
	CHECK(pt_phone_msg(&p, &m, 0) && !strcmp(p.id, "c1"));
	m = ev("CALL_RINGING", "c1", "");
	CHECK(pt_phone_msg(&p, &m, 0) && p.remote_ringing);
	m = ev("CALL_ESTABLISHED", "annat", "");
	CHECK(!pt_phone_msg(&p, &m, 1000) && p.call == PT_C_OUTGOING); /* inte vårt samtal */
	m = ev("CALL_ESTABLISHED", "c1", "");
	CHECK(pt_phone_msg(&p, &m, 1000) && p.call == PT_C_ACTIVE && p.t0 == 1000);
	pt_phone_mute(&p);
	CHECK(p.muted);
	m = resp(PT_TOK_MUTE, true, "Call un-muted");
	CHECK(pt_phone_msg(&p, &m, 0) && !p.muted); /* baresip rättar */
	m = resp(PT_TOK_MUTE, true, "");
	CHECK(!pt_phone_msg(&p, &m, 0) && !p.muted);
	for (int i = 0; i < 25; i++)
		pt_phone_dtmf(&p, '0' + i % 10);
	CHECK(strlen(p.dtmf) == PT_DTMF_SHOW && p.dtmf[PT_DTMF_SHOW - 1] == '4');
	m = ev("CALL_INCOMING", "c2", "sip:999@x");
	CHECK(!pt_phone_msg(&p, &m, 0) && p.call == PT_C_ACTIVE); /* ett samtal i taget */
	m = ev("CALL_CLOSED", "c1", "");
	m.param[0] = 0;
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_IDLE && !strcmp(p.note, "Samtalet avslutades"));
	CHECK(!strcmp(p.dial, "0123") && !p.muted && !p.dtmf[0]); /* numret står kvar */

	/* dial som baresip säger nej till. */
	CHECK(pt_phone_dial(&p));
	m = resp(PT_TOK_DIAL, false, "ingen ua");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_IDLE && !strcmp(p.note, "Kunde inte ringa: ingen ua"));
	CHECK(pt_phone_key(&p, '4') && !p.note[0]); /* ett tryck tar bort raden */

	/* Inkommande: svara (direkt pågående), CALL_ESTABLISHED ändrar inget, lägg på. */
	m = ev("CALL_INCOMING", "in1", "<sip:0709@x>");
	snprintf(m.name, sizeof(m.name), "Någon");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_INCOMING && !strcmp(p.number, "0709") &&
	      !strcmp(p.name, "Någon"));
	pt_phone_answer(&p, 5000);
	CHECK(p.call == PT_C_ACTIVE && p.t0 == 5000);
	m = ev("CALL_ESTABLISHED", "in1", "");
	CHECK(!pt_phone_msg(&p, &m, 6000) && p.t0 == 5000);
	pt_phone_hangup(&p, "Samtalet avslutades");
	CHECK(p.call == PT_C_IDLE && !p.name[0]);
	m = ev("CALL_CLOSED", "in1", "");
	CHECK(!pt_phone_msg(&p, &m, 0)); /* gäller inget samtal längre */

	/* Inkommande som den andra lägger på innan det besvaras: orsaken står kvar. */
	m = ev("CALL_INCOMING", "in2", "sip:1@x");
	pt_phone_msg(&p, &m, 0);
	m = ev("CALL_CLOSED", "in2", "");
	snprintf(m.param, sizeof(m.param), "Request Terminated");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_IDLE && !strcmp(p.note, "Request Terminated"));

	/* Förbindelsen bryts mitt i ett samtal. */
	m = ev("CALL_INCOMING", "in3", "sip:1@x");
	pt_phone_msg(&p, &m, 0);
	CHECK(pt_phone_link(&p, false) && p.call == PT_C_IDLE && p.link == PT_L_DOWN && p.reg == PT_R_UNKNOWN);
}

/* Appen ansluter medan baresip redan har ett samtal: listcalls visar det. */
static void test_listcalls(void)
{
	struct pt_phone p;
	pt_phone_init(&p);
	pt_phone_link(&p, true);
	snprintf(p.dial, sizeof(p.dial), "55");
	struct pt_msg m = resp(PT_TOK_LISTCALLS, true, "\n--- Active calls (0) ---\n\n");
	CHECK(!pt_phone_msg(&p, &m, 0) && p.call == PT_C_IDLE && !p.others);

	/* Det ringer redan: inkommande, svara utan id (bara ett samtal). */
	m = resp(PT_TOK_LISTCALLS, true, "\n--- Active calls (1) ---\n> [line 1, id 2371b1e0-5f2a]  0:00:00   "
					 "INCOMING             sip:1000@192.0.2.7\n\n");
	CHECK(pt_phone_msg(&p, &m, 1000) && p.call == PT_C_INCOMING && !strcmp(p.id, "2371b1e0-5f2a") &&
	      !strcmp(p.number, "1000") && !p.others && !strcmp(p.dial, "55"));
	CHECK(pt_phone_target(&p) == NULL);
	CHECK(!pt_phone_msg(&p, &m, 1000)); /* samma igen: ingen ändring */
	m = ev("CALL_INCOMING", "2371b1e0-5f2a", "sip:1000@192.0.2.7");
	CHECK(!pt_phone_msg(&p, &m, 1000) && !p.others); /* samma samtal som händelse */
	pt_phone_answer(&p, 2000);
	CHECK(p.call == PT_C_ACTIVE);
	m = ev("CALL_CLOSED", "2371b1e0-5f2a", "");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_IDLE);

	/* Ett pågående samtal: tiden från baresips, och ett inkommande som väntar: svara med id. */
	m = resp(PT_TOK_LISTCALLS, true, "\n--- Active calls (2) ---\n  [line 1, id in9]  0:00:03   INCOMING  "
					 "           sip:2@x\n> [line 2, id e1]  0:01:10   ESTABLISHED          "
					 "sip:0701@x\n\n");
	CHECK(pt_phone_msg(&p, &m, 100000) && p.call == PT_C_ACTIVE && !strcmp(p.id, "e1") && p.t0 == 30000 &&
	      p.others == 1);
	CHECK(pt_phone_target(&p) && !strcmp(pt_phone_target(&p), "e1"));
	m = ev("CALL_CLOSED", "in9", "");
	CHECK(!pt_phone_msg(&p, &m, 0) && p.others == 0 && p.call == PT_C_ACTIVE);
	CHECK(pt_phone_target(&p) == NULL);
	m = ev("CALL_INCOMING", "in10", "sip:3@x");
	CHECK(!pt_phone_msg(&p, &m, 0) && p.others == 1); /* hålls av baresip */
	m = ev("CALL_CLOSED", "e1", "");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_IDLE && p.others == 1);

	/* Två inkommande: det aktuella ('>') visas, och accept får dess id. */
	m = resp(PT_TOK_LISTCALLS, true, "  [line 1, id x1]  0:00:09   INCOMING   sip:1@x  > [line 2, id x2]  "
					 "0:00:02   INCOMING   sip:2@x");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_INCOMING && !strcmp(p.id, "x2") && p.others == 1);
	CHECK(pt_phone_target(&p) && !strcmp(pt_phone_target(&p), "x2"));
	pt_phone_hangup(&p, "Avvisat");
	m = ev("CALL_CLOSED", "x2", "");
	CHECK(!pt_phone_msg(&p, &m, 0) && p.others == 1); /* det appen lade på: x1 väntar kvar */

	/* Utgående som ringer hos den andra. */
	m = resp(PT_TOK_LISTCALLS, true, "> [line 1, id u1]  0:00:04   RINGING   sip:0709@x");
	CHECK(pt_phone_msg(&p, &m, 0) && p.call == PT_C_OUTGOING && p.remote_ringing && !strcmp(p.number, "0709"));
	pt_phone_hangup(&p, "");

	/* Appen har redan ringt upp (dial före svaret): listcalls ändrar inte samtalet. */
	snprintf(p.dial, sizeof(p.dial), "071");
	CHECK(pt_phone_dial(&p));
	m = resp(PT_TOK_LISTCALLS, true, "> [line 1, id d1]  0:00:00   OUTGOING   sip:071@x");
	CHECK(!pt_phone_msg(&p, &m, 0) && p.call == PT_C_OUTGOING && !p.id[0] && p.others == 0);
	/* Svar med fel ändrar inget; förbindelsen bryts: räkningen nollas. */
	m = resp(PT_TOK_LISTCALLS, false, "");
	CHECK(!pt_phone_msg(&p, &m, 0));
	p.others = 2;
	pt_phone_link(&p, false);
	CHECK(p.others == 0 && p.call == PT_C_IDLE);
}

static unsigned long sum(const struct pk_fb *fb, struct pk_rect r)
{
	unsigned long s = 0;
	for (int y = r.y; y < r.y + r.h; y++)
		for (int x = r.x; x < r.x + r.w; x++)
			s = s * 31 + *pk_fb_at(fb, x, y);
	return s;
}

static int center_x(const struct pk_zone *z) { return z->px.x + z->px.w / 2; }
static int center_y(const struct pk_zone *z) { return z->px.y + z->px.h / 2; }

static const struct pk_zone *find(const struct pt_ui *ui, int id)
{
	for (int i = 0; i < ui->zones.n; i++)
		if (ui->zones.z[i].id == id)
			return &ui->zones.z[i];
	return NULL;
}

static void test_ui(void)
{
	struct pk_font *font = pk_font_open(FONT);
	CHECK(font != NULL);
	if (!font)
		return;
	struct pk_metrics m = { 800, 1280, 107, 172 };
	struct pt_ui ui = { .vol = -1 };
	CHECK(pt_ui_layout(&ui, &m, font, 800, 400) == -1); /* för lågt */
	CHECK(pt_ui_layout(&ui, &m, font, 800, 840) == 0);
	static uint32_t px[800 * 840];
	struct pk_fb fb = { px, 800, 840, 800 };
	struct pt_phone p;
	pt_phone_init(&p);
	p.link = PT_L_UP;
	pt_ui_update(&ui, &p);
	CHECK(ui.view == PT_V_KEYPAD);

	/* Knappsatsen: alla tolv tangenter, Radera och Ring, minst PK_ZONE_MIN_MM. */
	char key = 0;
	for (const char *k = "123456789*0#"; *k; k++) {
		const struct pk_zone *z = find(&ui, PT_HIT_KEY + 256 * *k);
		CHECK(z && pt_ui_hit(&ui, center_x(z), center_y(z), &key) == PT_HIT_KEY && key == *k);
		CHECK(z && z->h_mm >= PT_KEY_MIN_MM);
	}
	const struct pk_zone *call = find(&ui, PT_HIT_CALL);
	CHECK(call && call->px.y + call->px.h == 840); /* Ring ända ned */
	CHECK(find(&ui, PT_HIT_DEL) && !find(&ui, PT_HIT_HANGUP));
	CHECK(pt_ui_hit(&ui, 10, 10, &key) == PT_HIT_NONE); /* statusraden */
	pt_ui_render(&ui, &p, &fb);
	CHECK(*pk_fb_at(&fb, 5, 5) == 0x262626);
	CHECK(*pk_fb_at(&fb, center_x(call), call->px.y + 10) == 0x2e7d32);
	pk_fb_write_ppm(&fb, "vy_knappsats.ppm");
	struct pk_rect field = ui.number;
	unsigned long empty = sum(&fb, field);
	snprintf(p.dial, sizeof(p.dial), "0123");
	pt_ui_update(&ui, &p);
	pt_ui_render(&ui, &p, &fb);
	CHECK(sum(&fb, field) != empty);

	/* Samtal: nummer, tid, fyra knappar, Lägg på. Tiden skadar bara sin rad. */
	pt_phone_dial(&p);
	p.call = PT_C_ACTIVE;
	p.t0 = 1000;
	pt_ui_update(&ui, &p);
	CHECK(ui.view == PT_V_CALL);
	for (int id = PT_HIT_HANGUP; id <= PT_HIT_VOL_UP; id++) {
		const struct pk_zone *z = find(&ui, id);
		CHECK(z && pt_ui_hit(&ui, center_x(z), center_y(z), &key) == (enum pt_hit)id);
	}
	CHECK(!find(&ui, PT_HIT_CALL) && !find(&ui, PT_HIT_KEY + 256 * '1'));
	pt_ui_render(&ui, &p, &fb);
	ui.damage = (struct pk_rect){ 0 };
	pt_ui_tick(&ui, &p, 1500);
	pt_ui_render(&ui, &p, &fb);
	ui.damage = (struct pk_rect){ 0 };
	unsigned long t0 = sum(&fb, ui.time);
	pt_ui_tick(&ui, &p, 1900); /* samma sekund */
	CHECK(pk_rect_empty(ui.damage));
	pt_ui_tick(&ui, &p, 63000);
	CHECK(pk_rect_contains(ui.time, ui.damage) && !pk_rect_empty(ui.damage));
	unsigned long other = sum(&fb, ui.status);
	pt_ui_render(&ui, &p, &fb);
	CHECK(sum(&fb, ui.time) != t0 && sum(&fb, ui.status) == other);
	ui.damage = (struct pk_rect){ 0 };
	pt_ui_set_vol(&ui, 60);
	CHECK(pk_rect_contains(ui.status, ui.damage));
	pt_ui_render(&ui, &p, &fb);
	CHECK(sum(&fb, ui.status) != other);
	const struct pk_zone *hang = find(&ui, PT_HIT_HANGUP);
	CHECK(*pk_fb_at(&fb, center_x(hang), hang->px.y + 10) == 0xc62828);
	pk_fb_write_ppm(&fb, "vy_samtal.ppm");

	/* DTMF: tangenterna, Dölj och Lägg på. */
	p.dtmf_open = true;
	snprintf(p.dtmf, sizeof(p.dtmf), "12#");
	pt_ui_update(&ui, &p);
	CHECK(ui.view == PT_V_DTMF);
	const struct pk_zone *k5 = find(&ui, PT_HIT_KEY + 256 * '5');
	CHECK(k5 && pt_ui_hit(&ui, center_x(k5), center_y(k5), &key) == PT_HIT_KEY && key == '5');
	CHECK(find(&ui, PT_HIT_PAD) && find(&ui, PT_HIT_HANGUP) && !find(&ui, PT_HIT_MUTE));
	CHECK(find(&ui, PT_HIT_KEY + 256 * '#')->px.y + find(&ui, PT_HIT_KEY + 256 * '#')->px.h <=
	      find(&ui, PT_HIT_HANGUP)->px.y);
	pt_ui_render(&ui, &p, &fb);
	pk_fb_write_ppm(&fb, "vy_dtmf.ppm");

	/* Inkommande: hela ytan, Avvisa röd till vänster, Svara grön till höger. */
	pt_phone_hangup(&p, "");
	p.call = PT_C_INCOMING;
	snprintf(p.number, sizeof(p.number), "0709");
	pt_ui_update(&ui, &p);
	CHECK(ui.view == PT_V_INCOMING);
	const struct pk_zone *rej = find(&ui, PT_HIT_REJECT), *ans = find(&ui, PT_HIT_ANSWER);
	CHECK(rej && ans && rej->px.x < ans->px.x && rej->h_mm >= 20);
	CHECK(pt_ui_hit(&ui, center_x(ans), center_y(ans), &key) == PT_HIT_ANSWER);
	CHECK(pt_ui_hit(&ui, 400, 300, &key) == PT_HIT_NONE);
	pt_ui_render(&ui, &p, &fb);
	CHECK(*pk_fb_at(&fb, center_x(rej), rej->px.y + 10) == 0xc62828);
	CHECK(*pk_fb_at(&fb, center_x(ans), ans->px.y + 10) == 0x2e7d32);
	pk_fb_write_ppm(&fb, "vy_inkommande.ppm");

	/* Den minsta ytan som går: alla vyer får plats med tangenter på minst PT_KEY_MIN_MM. */
	int h = (int)(PT_MIN_H_MM * 1280 / 172) + 2;
	CHECK(pt_ui_layout(&ui, &m, font, 800, h) == 0);
	p.call = PT_C_ACTIVE;
	p.dtmf_open = true;
	pt_ui_update(&ui, &p);
	const struct pk_zone *hash = find(&ui, PT_HIT_KEY + 256 * '#');
	CHECK(hash && hash->h_mm >= PT_KEY_MIN_MM && hash->px.y + hash->px.h <= find(&ui, PT_HIT_HANGUP)->px.y + 1);
	pk_font_close(font);
}

static void test_ring(void)
{
	int16_t buf[PT_RING_RATE * 3];
	unsigned long pos = 0;
	pt_ring_fill(buf, PT_RING_RATE * 3, &pos);
	CHECK(pos == PT_RING_RATE * 3);
	int loud = 0, quiet = 0;
	for (int i = 0; i < PT_RING_RATE; i++)
		loud += abs(buf[i]) > 1000;
	for (int i = PT_RING_RATE; i < PT_RING_RATE * 3; i++)
		quiet += buf[i] != 0;
	CHECK(loud > PT_RING_RATE / 3); /* tonen den första sekunden */
	CHECK(quiet == 0);             /* tyst i två */
	/* Samma mönster i bitar som i ett svep. */
	int16_t part[PT_RING_RATE * 3];
	pos = 0;
	for (int i = 0; i < PT_RING_RATE * 3; i += 777)
		pt_ring_fill(part + i, i + 777 <= PT_RING_RATE * 3 ? 777 : PT_RING_RATE * 3 - i, &pos);
	CHECK(!memcmp(buf, part, sizeof(buf)));
	/* Ingen ljudenhet: på och av går ändå, utan timer. */
	struct pt_ring r;
	CHECK(pt_ring_init(&r, NULL) == 0);
	pt_ring_set(&r, true);
	CHECK(r.on && !r.pcm);
	pt_ring_set(&r, false);
	pt_ring_finish(&r);
}

int main(void)
{
	test_netstr();
	test_ctrl();
	test_phone();
	test_listcalls();
	test_ui();
	test_ring();
	printf("test_telefon: %d kontroller, %d fel\n", checks, failed);
	return failed ? 1 : 0;
}
