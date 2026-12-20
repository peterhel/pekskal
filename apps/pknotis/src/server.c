#include "server.h"

#include <string.h>

#include "notify.h"

static const char introspect_xml[] =
	DBUS_INTROSPECT_1_0_XML_DOCTYPE_DECL_NODE
	"<node>\n"
	" <interface name=\"org.freedesktop.Notifications\">\n"
	"  <method name=\"Notify\">\n"
	"   <arg type=\"s\" name=\"app_name\" direction=\"in\"/>\n"
	"   <arg type=\"u\" name=\"replaces_id\" direction=\"in\"/>\n"
	"   <arg type=\"s\" name=\"app_icon\" direction=\"in\"/>\n"
	"   <arg type=\"s\" name=\"summary\" direction=\"in\"/>\n"
	"   <arg type=\"s\" name=\"body\" direction=\"in\"/>\n"
	"   <arg type=\"as\" name=\"actions\" direction=\"in\"/>\n"
	"   <arg type=\"a{sv}\" name=\"hints\" direction=\"in\"/>\n"
	"   <arg type=\"i\" name=\"expire_timeout\" direction=\"in\"/>\n"
	"   <arg type=\"u\" name=\"id\" direction=\"out\"/>\n"
	"  </method>\n"
	"  <method name=\"CloseNotification\">\n"
	"   <arg type=\"u\" name=\"id\" direction=\"in\"/>\n"
	"  </method>\n"
	"  <method name=\"GetCapabilities\">\n"
	"   <arg type=\"as\" name=\"capabilities\" direction=\"out\"/>\n"
	"  </method>\n"
	"  <method name=\"GetServerInformation\">\n"
	"   <arg type=\"s\" name=\"name\" direction=\"out\"/>\n"
	"   <arg type=\"s\" name=\"vendor\" direction=\"out\"/>\n"
	"   <arg type=\"s\" name=\"version\" direction=\"out\"/>\n"
	"   <arg type=\"s\" name=\"spec_version\" direction=\"out\"/>\n"
	"  </method>\n"
	"  <signal name=\"NotificationClosed\">\n"
	"   <arg type=\"u\" name=\"id\"/>\n"
	"   <arg type=\"u\" name=\"reason\"/>\n"
	"  </signal>\n"
	"  <signal name=\"ActionInvoked\">\n"
	"   <arg type=\"u\" name=\"id\"/>\n"
	"   <arg type=\"s\" name=\"action_key\"/>\n"
	"  </signal>\n"
	" </interface>\n"
	" <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
	"  <method name=\"Introspect\">\n"
	"   <arg type=\"s\" name=\"xml_data\" direction=\"out\"/>\n"
	"  </method>\n"
	" </interface>\n"
	"</node>\n";

/* Hinten desktop-entry (en sträng) ur a{sv} i it, NULL om den saknas. */
static const char *desktop_entry(DBusMessageIter *it)
{
	DBusMessageIter dict;
	dbus_message_iter_recurse(it, &dict);
	for (; dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&dict)) {
		DBusMessageIter kv, v;
		const char *key, *val;
		dbus_message_iter_recurse(&dict, &kv);
		dbus_message_iter_get_basic(&kv, &key);
		dbus_message_iter_next(&kv);
		dbus_message_iter_recurse(&kv, &v);
		if (!strcmp(key, "desktop-entry") && dbus_message_iter_get_arg_type(&v) == DBUS_TYPE_STRING) {
			dbus_message_iter_get_basic(&v, &val);
			return val;
		}
	}
	return NULL;
}

static DBusMessage *notify(struct pn_server *s, DBusMessage *call)
{
	if (!dbus_message_has_signature(call, "susssasa{sv}i"))
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS, "Notify(susssasa{sv}i)");
	DBusMessageIter it;
	const char *app_name, *icon, *summary, *body;
	dbus_uint32_t replaces;
	dbus_message_iter_init(call, &it);
	dbus_message_iter_get_basic(&it, &app_name);
	dbus_message_iter_next(&it);
	dbus_message_iter_get_basic(&it, &replaces);
	dbus_message_iter_next(&it);
	dbus_message_iter_get_basic(&it, &icon);
	dbus_message_iter_next(&it);
	dbus_message_iter_get_basic(&it, &summary);
	dbus_message_iter_next(&it);
	dbus_message_iter_get_basic(&it, &body);
	dbus_message_iter_next(&it); /* actions: inga knappar */
	dbus_message_iter_next(&it);
	const char *desktop = desktop_entry(&it);

	dbus_uint32_t id = replaces;
	if (!id) {
		if (!++s->last_id) /* varvet runt: 0 är inget id */
			s->last_id = 1;
		id = s->last_id;
	}

	char app[128], line[PN_LINE_MAX], reply[256];
	if (pn_map(s->map, s->forced, app_name, desktop, app, sizeof(app)) ||
	    pn_line(line, sizeof(line), app, summary, body)) {
		fprintf(s->log, "pknotis: %u från '%s' (%s): ingen app att visa den i\n", (unsigned)id, app_name,
			summary);
	} else {
		if (s->fd >= 0)
			pn_exchange(s->fd, line, reply, sizeof(reply));
		else
			pn_send(s->sock, line, reply, sizeof(reply));
		fprintf(s->log, "pknotis: %u till %s: %s: %s\n", (unsigned)id, app, summary, reply);
	}
	DBusMessage *m = dbus_message_new_method_return(call);
	if (m && !dbus_message_append_args(m, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID)) {
		dbus_message_unref(m);
		m = NULL;
	}
	return m;
}

static DBusMessage *close_notification(DBusMessage *call, DBusMessage **signal)
{
	dbus_uint32_t id, reason = 3; /* stängd med CloseNotification */
	if (!dbus_message_get_args(call, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID))
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS, "CloseNotification(u)");
	*signal = dbus_message_new_signal(PN_PATH, PN_NAME, "NotificationClosed");
	if (*signal && !dbus_message_append_args(*signal, DBUS_TYPE_UINT32, &id, DBUS_TYPE_UINT32, &reason,
						 DBUS_TYPE_INVALID)) {
		dbus_message_unref(*signal);
		*signal = NULL;
	}
	return dbus_message_new_method_return(call);
}

static DBusMessage *capabilities(DBusMessage *call)
{
	static const char *caps[] = { "body" };
	const char **p = caps;
	DBusMessage *m = dbus_message_new_method_return(call);
	if (m && !dbus_message_append_args(m, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING, &p, 1, DBUS_TYPE_INVALID)) {
		dbus_message_unref(m);
		m = NULL;
	}
	return m;
}

static DBusMessage *strings(DBusMessage *call, const char *a, const char *b, const char *c, const char *d)
{
	DBusMessage *m = dbus_message_new_method_return(call);
	if (m && !dbus_message_append_args(m, DBUS_TYPE_STRING, &a, DBUS_TYPE_STRING, &b, DBUS_TYPE_STRING, &c,
					   DBUS_TYPE_STRING, &d, DBUS_TYPE_INVALID)) {
		dbus_message_unref(m);
		m = NULL;
	}
	return m;
}

DBusMessage *pn_handle(struct pn_server *s, DBusMessage *call, DBusMessage **signal)
{
	*signal = NULL;
	if (dbus_message_get_type(call) != DBUS_MESSAGE_TYPE_METHOD_CALL ||
	    !dbus_message_has_path(call, PN_PATH))
		return NULL;
	if (dbus_message_is_method_call(call, PN_NAME, "Notify"))
		return notify(s, call);
	if (dbus_message_is_method_call(call, PN_NAME, "CloseNotification"))
		return close_notification(call, signal);
	if (dbus_message_is_method_call(call, PN_NAME, "GetCapabilities"))
		return capabilities(call);
	if (dbus_message_is_method_call(call, PN_NAME, "GetServerInformation"))
		return strings(call, "pknotis", "pekskal", PN_VERSION, "1.2");
	if (dbus_message_is_method_call(call, DBUS_INTERFACE_INTROSPECTABLE, "Introspect")) {
		const char *xml = introspect_xml;
		DBusMessage *m = dbus_message_new_method_return(call);
		if (m && !dbus_message_append_args(m, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID)) {
			dbus_message_unref(m);
			m = NULL;
		}
		return m;
	}
	return dbus_message_new_error(call, DBUS_ERROR_UNKNOWN_METHOD, dbus_message_get_member(call));
}
