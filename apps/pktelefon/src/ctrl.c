#include "ctrl.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "netstr.h"

static const struct {
	const char *name;
	enum pt_ev ev;
} evs[] = {
	{ "REGISTER_OK", PT_EV_REGISTER_OK },
	{ "REGISTER_FAIL", PT_EV_REGISTER_FAIL },
	{ "UNREGISTERING", PT_EV_UNREGISTERING },
	{ "CALL_INCOMING", PT_EV_CALL_INCOMING },
	{ "CALL_OUTGOING", PT_EV_CALL_OUTGOING },
	{ "CALL_RINGING", PT_EV_CALL_RINGING },
	{ "CALL_PROGRESS", PT_EV_CALL_PROGRESS },
	{ "CALL_ANSWERED", PT_EV_CALL_ANSWERED },
	{ "CALL_ESTABLISHED", PT_EV_CALL_ESTABLISHED },
	{ "CALL_CLOSED", PT_EV_CALL_CLOSED },
};

enum pt_ev pt_ctrl_ev(const char *type)
{
	for (size_t i = 0; i < sizeof(evs) / sizeof(evs[0]); i++)
		if (!strcmp(type, evs[i].name))
			return evs[i].ev;
	return PT_EV_OTHER;
}

/* Strängen under key i fältet out; saknas den blir out tom. */
static void get(const struct mu_json *j, const char *key, char *out, size_t n)
{
	char *s = mu_json_str(j, mu_json_get(j, 0, key));
	snprintf(out, n, "%s", s ? s : "");
	free(s);
}

int pt_ctrl_parse(const char *json, size_t n, struct pt_msg *m)
{
	struct mu_json j;
	*m = (struct pt_msg){ 0 };
	if (mu_json_parse(&j, json, n))
		return -1;
	if (j.t[0].type != JSMN_OBJECT) {
		mu_json_free(&j);
		return -1;
	}
	if (mu_json_bool(&j, mu_json_get(&j, 0, "event"), false)) {
		m->kind = PT_MSG_EVENT;
		get(&j, "type", m->type, sizeof(m->type));
		get(&j, "id", m->id, sizeof(m->id));
		get(&j, "peeruri", m->peer, sizeof(m->peer));
		get(&j, "peerdisplayname", m->name, sizeof(m->name));
		get(&j, "param", m->param, sizeof(m->param));
		m->ev = pt_ctrl_ev(m->type);
	} else if (mu_json_bool(&j, mu_json_get(&j, 0, "response"), false)) {
		m->kind = PT_MSG_RESPONSE;
		m->ok = mu_json_bool(&j, mu_json_get(&j, 0, "ok"), false);
		get(&j, "data", m->data, sizeof(m->data));
	}
	get(&j, "token", m->token, sizeof(m->token));
	mu_json_free(&j);
	return 0;
}

char *pt_ctrl_cmd(const char *cmd, const char *params, const char *token, size_t *len)
{
	char *js = NULL;
	size_t jn = 0;
	FILE *f = open_memstream(&js, &jn);
	if (!f)
		return NULL;
	fputs("{\"command\":", f);
	mu_json_put_str(f, cmd);
	if (params) {
		fputs(",\"params\":", f);
		mu_json_put_str(f, params);
	}
	if (token) {
		fputs(",\"token\":", f);
		mu_json_put_str(f, token);
	}
	fputc('}', f);
	if (fclose(f)) {
		free(js);
		return NULL;
	}
	char *out = pt_ns_encode(js, jn, len);
	free(js);
	return out;
}

/* Ett ord (utan blanktecken) från *s till w (n byte); *s flyttas förbi det. 0 om inget ord före end. */
static size_t word(const char **s, const char *end, char *w, size_t n)
{
	const char *p = *s;
	while (p < end && isspace((unsigned char)*p))
		p++;
	const char *q = p;
	while (q < end && !isspace((unsigned char)*q))
		q++;
	size_t len = q - p < (ptrdiff_t)n ? (size_t)(q - p) : n - 1;
	memcpy(w, p, len);
	w[len] = 0;
	*s = q;
	return q - p;
}

int pt_ctrl_calls(const char *data, struct pt_call_info *out, int max)
{
	static const char tag[] = "[line ";
	int n = 0;
	for (const char *p = strstr(data, tag); p; n++) {
		const char *next = strstr(p + 1, tag), *end = next ? next : p + strlen(p);
		const char *close = memchr(p, ']', end - p), *id = strstr(p, " id ");
		if (n < max) {
			struct pt_call_info *c = &out[n];
			*c = (struct pt_call_info){ 0 };
			const char *b = p;
			while (b > data && isspace((unsigned char)b[-1]))
				b--;
			c->current = b > data && b[-1] == '>';
			if (close && id && id < close) {
				id += 4;
				snprintf(c->id, sizeof(c->id), "%.*s", (int)(close - id), id);
			}
			/* Efter ']': tiden, tillståndet, och sist adressen (före den kan "(on hold)" stå). */
			const char *s = close ? close + 1 : end;
			char w[128], dur[24] = "";
			word(&s, end, dur, sizeof(dur));
			word(&s, end, c->state, sizeof(c->state));
			while (word(&s, end, w, sizeof(w)))
				if (strchr(w, ':'))
					snprintf(c->peer, sizeof(c->peer), "%s", w);
			long h = 0, m = 0, sec = 0;
			int k = sscanf(dur, "%ld:%ld:%ld", &h, &m, &sec);
			c->secs = k == 3 ? h * 3600 + m * 60 + sec : k == 2 ? h * 60 + m : 0;
		}
		p = next;
	}
	return n;
}

void pt_ctrl_number(const char *uri, char *out, size_t n)
{
	const char *s = uri;
	if (*s == '<')
		s++;
	for (const char *sch[] = { "sips:", "sip:", "tel:" }, **p = sch; p < sch + 3; p++)
		if (!strncmp(s, *p, strlen(*p))) {
			s += strlen(*p);
			break;
		}
	size_t len = strcspn(s, "@;>");
	if (len >= n)
		len = n - 1;
	memcpy(out, s, len);
	out[len] = 0;
}
