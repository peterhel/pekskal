#include "phone.h"

#include <stdio.h>
#include <string.h>

void pt_phone_init(struct pt_phone *p)
{
	*p = (struct pt_phone){ .link = PT_L_CONNECTING };
}

bool pt_phone_key(struct pt_phone *p, char c)
{
	size_t n = strlen(p->dial);
	p->note[0] = 0;
	if (n + 1 >= sizeof(p->dial) || !strchr("0123456789*#+", c) || !c)
		return false;
	p->dial[n] = c;
	p->dial[n + 1] = 0;
	return true;
}

bool pt_phone_del(struct pt_phone *p)
{
	size_t n = strlen(p->dial);
	p->note[0] = 0;
	if (!n)
		return false;
	p->dial[n - 1] = 0;
	return true;
}

static void end_call(struct pt_phone *p)
{
	p->call = PT_C_IDLE;
	p->id[0] = p->number[0] = p->name[0] = p->dtmf[0] = 0;
	p->remote_ringing = p->muted = p->dtmf_open = false;
}

bool pt_phone_dial(struct pt_phone *p)
{
	if (!p->dial[0] || p->call != PT_C_IDLE)
		return false;
	end_call(p);
	p->call = PT_C_OUTGOING;
	snprintf(p->number, sizeof(p->number), "%s", p->dial);
	p->note[0] = 0;
	return true;
}

void pt_phone_answer(struct pt_phone *p, long now)
{
	if (p->call != PT_C_INCOMING)
		return;
	p->call = PT_C_ACTIVE;
	p->t0 = now;
}

void pt_phone_hangup(struct pt_phone *p, const char *note)
{
	if (p->call == PT_C_IDLE)
		return;
	snprintf(p->hung, sizeof(p->hung), "%s", p->id);
	end_call(p);
	snprintf(p->note, sizeof(p->note), "%s", note);
}

void pt_phone_mute(struct pt_phone *p)
{
	if (p->call != PT_C_IDLE)
		p->muted = !p->muted;
}

void pt_phone_dtmf(struct pt_phone *p, char c)
{
	size_t n = strlen(p->dtmf);
	if (n == PT_DTMF_SHOW) {
		memmove(p->dtmf, p->dtmf + 1, n);
		n--;
	}
	p->dtmf[n] = c;
	p->dtmf[n + 1] = 0;
}

/* Gäller händelsen vårt samtal? Ett utgående har inget id förrän CALL_OUTGOING. */
static bool ours(const struct pt_phone *p, const struct pt_msg *m)
{
	return p->call != PT_C_IDLE && (!p->id[0] || !m->id[0] || !strcmp(p->id, m->id));
}

static void set_peer(struct pt_phone *p, const struct pt_msg *m)
{
	if (m->id[0])
		snprintf(p->id, sizeof(p->id), "%s", m->id);
	if (m->peer[0])
		pt_ctrl_number(m->peer, p->number, sizeof(p->number));
	if (m->name[0])
		snprintf(p->name, sizeof(p->name), "%s", m->name);
}

static bool event(struct pt_phone *p, const struct pt_msg *m, long now)
{
	switch (m->ev) {
	case PT_EV_REGISTER_OK:
	case PT_EV_REGISTER_FAIL:
	case PT_EV_UNREGISTERING: {
		enum pt_reg r = m->ev == PT_EV_REGISTER_OK ? PT_R_OK : PT_R_FAIL;
		bool ch = r != p->reg;
		p->reg = r;
		return ch;
	}
	case PT_EV_CALL_INCOMING:
		if (p->call != PT_C_IDLE) {
			if (!ours(p, m))
				p->others++;
			return false; /* ett samtal i taget: baresip får hålla det andra */
		}
		end_call(p);
		p->call = PT_C_INCOMING;
		p->note[0] = 0;
		set_peer(p, m);
		return true;
	case PT_EV_CALL_OUTGOING:
		if (p->call == PT_C_IDLE) {
			/* Ringt från något annat än appen: visa det ändå. */
			p->call = PT_C_OUTGOING;
		} else if (!ours(p, m)) {
			return false;
		}
		set_peer(p, m);
		return true;
	case PT_EV_CALL_RINGING:
	case PT_EV_CALL_PROGRESS:
		if (!ours(p, m) || p->call != PT_C_OUTGOING || p->remote_ringing)
			return false;
		p->remote_ringing = true;
		return true;
	case PT_EV_CALL_ANSWERED:
	case PT_EV_CALL_ESTABLISHED:
		if (!ours(p, m) || p->call == PT_C_ACTIVE)
			return false;
		set_peer(p, m);
		p->call = PT_C_ACTIVE;
		p->t0 = now;
		return true;
	case PT_EV_CALL_CLOSED:
		if (!ours(p, m)) {
			if (m->id[0] && strcmp(m->id, p->hung) && p->others > 0)
				p->others--;
			return false;
		}
		snprintf(p->note, sizeof(p->note), "%s", m->param[0] ? m->param : "Samtalet avslutades");
		end_call(p);
		return true;
	default:
		return false;
	}
}

/* reginfo: baresip skriver varje konto som "<aor> OK", "ERR" eller "zzz" (inte registrerad),
 * med färgkoder runt. */
static enum pt_reg reginfo(const char *data)
{
	if (strstr(data, "OK"))
		return PT_R_OK;
	if (strstr(data, "ERR") || strstr(data, "zzz"))
		return PT_R_FAIL;
	return PT_R_UNKNOWN;
}

const char *pt_phone_target(const struct pt_phone *p)
{
	return p->others > 0 && p->id[0] ? p->id : NULL;
}

static int rank(const char *state)
{
	if (!strcmp(state, "ESTABLISHED"))
		return 3;
	if (!strcmp(state, "OUTGOING") || !strcmp(state, "RINGING") || !strcmp(state, "EARLY"))
		return 2;
	return !strcmp(state, "INCOMING");
}

static bool listcalls(struct pt_phone *p, const char *data, long now)
{
	struct pt_call_info c[PT_CALLS_MAX];
	int n = pt_ctrl_calls(data, c, PT_CALLS_MAX), best = -1;
	bool known = false;
	for (int i = 0; i < n && i < PT_CALLS_MAX; i++) {
		known |= p->call != PT_C_IDLE && p->id[0] && !strcmp(c[i].id, p->id);
		int r = rank(c[i].state);
		if (r && c[i].id[0] &&
		    (best < 0 || r > rank(c[best].state) || (r == rank(c[best].state) && c[i].current)))
			best = i;
	}
	if (p->call != PT_C_IDLE || best < 0) {
		/* Appen visar redan ett samtal (eller ett som baresip just tagit emot): bara räkningen. */
		p->others = n - (p->call != PT_C_IDLE && (known || !p->id[0]));
		if (p->others < 0)
			p->others = 0;
		return false;
	}
	struct pt_call_info *b = &c[best];
	end_call(p);
	snprintf(p->id, sizeof(p->id), "%s", b->id);
	pt_ctrl_number(b->peer, p->number, sizeof(p->number));
	int r = rank(b->state);
	p->call = r == 3 ? PT_C_ACTIVE : r == 2 ? PT_C_OUTGOING : PT_C_INCOMING;
	p->remote_ringing = !strcmp(b->state, "RINGING") || !strcmp(b->state, "EARLY");
	p->t0 = now - b->secs * 1000;
	p->note[0] = 0;
	p->others = n - 1;
	return true;
}

bool pt_phone_msg(struct pt_phone *p, const struct pt_msg *m, long now)
{
	if (m->kind == PT_MSG_EVENT)
		return event(p, m, now);
	if (m->kind != PT_MSG_RESPONSE)
		return false;
	if (!strcmp(m->token, PT_TOK_REGINFO) && m->ok) {
		enum pt_reg r = reginfo(m->data);
		bool ch = r != p->reg;
		p->reg = r;
		return ch;
	}
	if (!strcmp(m->token, PT_TOK_LISTCALLS) && m->ok)
		return listcalls(p, m->data, now);
	if (!strcmp(m->token, PT_TOK_DIAL) && !m->ok && p->call == PT_C_OUTGOING && !p->id[0]) {
		end_call(p);
		snprintf(p->note, sizeof(p->note), "Kunde inte ringa%s%.200s", m->data[0] ? ": " : "", m->data);
		return true;
	}
	if (!strcmp(m->token, PT_TOK_MUTE) && m->ok && p->call != PT_C_IDLE) {
		/* "Call muted" / "Call un-muted"; utan text gäller det appen redan visar. */
		bool muted = strstr(m->data, "un-muted") || strstr(m->data, "unmuted") ? false
			     : strstr(m->data, "muted")                                 ? true
											: p->muted;
		bool ch = muted != p->muted;
		p->muted = muted;
		return ch;
	}
	return false;
}

bool pt_phone_link(struct pt_phone *p, bool up)
{
	enum pt_link l = up ? PT_L_UP : PT_L_DOWN;
	bool ch = l != p->link;
	p->link = l;
	if (!up) {
		p->reg = PT_R_UNKNOWN;
		p->others = 0;
		if (p->call != PT_C_IDLE) {
			end_call(p);
			snprintf(p->note, sizeof(p->note), "Förbindelsen med baresip bröts");
			ch = true;
		}
	}
	return ch;
}
