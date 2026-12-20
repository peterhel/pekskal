/*
 * pknotis: notisservern (org.freedesktop.Notifications) på sessionsbussen. Varje Notify blir
 * 'notify APP|RUBRIK|TEXT' till skalets väckningssocket (server.h, notify.h).
 *
 *   pknotis            PEKSKAL_WAKE_SOCK (standard /run/pekskal-wake.sock), PKNOTIS_MAP
 *                      ('app_name=Namn;…'), PKNOTIS_APP (alla notiser till den appen)
 *
 * Slutstatus 1 om bussen inte nås eller namnet redan har en ägare.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbus/dbus.h>

#include "notify.h"
#include "server.h"

static DBusHandlerResult on_message(DBusConnection *conn, DBusMessage *msg, void *data)
{
	DBusMessage *signal;
	DBusMessage *reply = pn_handle(data, msg, &signal);
	if (!reply)
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	dbus_connection_send(conn, reply, NULL);
	dbus_message_unref(reply);
	if (signal) {
		dbus_connection_send(conn, signal, NULL);
		dbus_message_unref(signal);
	}
	return DBUS_HANDLER_RESULT_HANDLED;
}

int main(int argc, char **argv)
{
	if (argc > 1) {
		fprintf(stderr, "användning: %s (inga argument; PEKSKAL_WAKE_SOCK, PKNOTIS_MAP, PKNOTIS_APP)\n", argv[0]);
		return 2;
	}
	const char *sock = getenv("PEKSKAL_WAKE_SOCK");
	struct pn_server s = { .sock = sock && *sock ? sock : PN_WAKE_DEFAULT, .map = getenv("PKNOTIS_MAP"),
			       .forced = getenv("PKNOTIS_APP"), .fd = -1, .log = stderr };
	setvbuf(stderr, NULL, _IOLBF, 0);
	DBusError err;
	dbus_error_init(&err);
	DBusConnection *conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
	if (!conn) {
		fprintf(stderr, "pknotis: sessionsbussen: %s\n", err.message);
		dbus_error_free(&err);
		return 1;
	}
	int r = dbus_bus_request_name(conn, PN_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
	if (r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
		fprintf(stderr, "pknotis: %s: %s\n", PN_NAME,
			dbus_error_is_set(&err) ? err.message : "har redan en ägare (en annan notisserver?)");
		dbus_error_free(&err);
		return 1;
	}
	if (!dbus_connection_add_filter(conn, on_message, &s, NULL)) {
		fprintf(stderr, "pknotis: slut på minne\n");
		return 1;
	}
	fprintf(stderr, "pknotis: %s, notiserna till %s\n", PN_NAME, s.sock);
	while (dbus_connection_read_write_dispatch(conn, -1))
		;
	fprintf(stderr, "pknotis: bussen stängd\n");
	return 0;
}
