#!/bin/sh
# Körs i Alpine-roten inne i dbus-run-session: Secret Service (oo7-daemon) med en egen login-nyckelring
# (~/chatt/keyrings, bunden över ~/.local/share/keyrings; lösenordet är slumpat i ~/chatt/.nyckel, 0600),
# sedan klienten (CHATT_APP: fractal eller neochat). Värdens egen gnome-keyring rörs inte.
# NeoChat: KUnifiedPush-distributören (ntfy, ~/.config/KDE/kunifiedpush-distributor.conf) på samma buss.
# Notiser: pknotis tar org.freedesktop.Notifications på bussen innan klienten startar; varje notis
# blir en toast i pekskal (rubrik och app loggas, aldrig texten). Ingen annan notisdaemon finns i roten.
PKNOTIS_APP=Chatt PEKSKAL_WAKE_SOCK=/run/pekskal-wake.sock /usr/local/bin/pknotis &
/usr/libexec/oo7-daemon --login < "$HOME/chatt/.nyckel" &
if [ "${CHATT_APP:-fractal}" = neochat ]; then
  kunifiedpush-distributor &
fi
gdbus wait --session --timeout 10 org.freedesktop.secrets
gdbus wait --session --timeout 5 org.freedesktop.Notifications
exec ${CHATT_APP:-fractal} "$@"
