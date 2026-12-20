/*
 * org.freedesktop.Notifications på /org/freedesktop/Notifications (Desktop Notifications 1.2),
 * utan buss: ett anrop in, ett svar (och ibland en signal) ut, så att det går att prova utan
 * dbus-daemon.
 *   Notify(susssasa{sv}i) → u   'notify APP|RUBRIK|TEXT' till skalet (notify.h); id:t är
 *                               replaces_id om det inte är 0, annars nästa. Svaret kommer
 *                               också om skalet inte nås (felet loggas).
 *   CloseNotification(u)        signalen NotificationClosed(id, 3); skalet har inget att stänga
 *                               (notisen går av sig själv).
 *   GetCapabilities() → as      ['body']
 *   GetServerInformation() → ssss  pknotis, pekskal, version, 1.2
 * och org.freedesktop.DBus.Introspectable.Introspect. Loggen får app, rubrik och skalets svar,
 * aldrig texten.
 */
#ifndef PN_SERVER_H
#define PN_SERVER_H

#include <stdint.h>
#include <stdio.h>

#include <dbus/dbus.h>

#define PN_NAME "org.freedesktop.Notifications"
#define PN_PATH "/org/freedesktop/Notifications"
#define PN_VERSION "1"

struct pn_server {
	const char *sock;   /* skalets väckningssocket (PEKSKAL_WAKE_SOCK) */
	const char *map;    /* PKNOTIS_MAP, NULL = ingen */
	const char *forced; /* PKNOTIS_APP, NULL = ingen */
	int fd;             /* ansluten socket i stället för sock (tester), -1 = anslut till sock */
	uint32_t last_id;
	FILE *log;
};

/* Svaret på call (ett fel för okända metoder och fel argument), NULL om det inte är vårt eller
 * minnet tog slut. *signal: en signal att skicka efter svaret, annars NULL. */
DBusMessage *pn_handle(struct pn_server *s, DBusMessage *call, DBusMessage **signal);

#endif
