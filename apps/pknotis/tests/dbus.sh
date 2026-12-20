#!/bin/sh
# Körs under dbus-run-session av test_pknotis: pknotis på en egen sessionsbuss, anropen med gdbus.
# Skalets falska väckningssocket (PEKSKAL_WAKE_SOCK) ägs av test_pknotis, som kontrollerar raderna.
# Slutstatus 0 = allt stämde, 77 = hoppas över (inget gdbus), annars fel.
set -u
PKNOTIS=$1
LOG=$2
command -v gdbus >/dev/null || exit 77

"$PKNOTIS" 2>"$LOG" &
pid=$!
n=0
until gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
	--method org.freedesktop.DBus.NameHasOwner org.freedesktop.Notifications 2>/dev/null | grep -q true; do
	n=$((n + 1))
	if [ $n -gt 50 ]; then
		echo "FEL: pknotis tog aldrig namnet"
		cat "$LOG"
		kill $pid 2>/dev/null
		exit 1
	fi
	sleep 0.1
done

fail=0
# check FÖRVÄNTAT METOD ARG …: svaret ska innehålla FÖRVÄNTAT.
check() {
	want=$1
	method=$2
	shift 2
	got=$(gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications \
		--method "org.freedesktop.Notifications.$method" "$@" 2>&1)
	case $got in
	*"$want"*) ;;
	*) echo "FEL: $method gav '$got', väntade '$want'"; fail=1 ;;
	esac
}

# Tomma strängar som GVariant-text (''), och inga negativa tal: gdbus tar '-1' för en flagga.
check "(uint32 1,)" Notify NeoChat 0 "''" 'Anna' 'hemlig text' '[]' '{}' 5000
check "(uint32 2,)" Notify "''" 0 "''" 'Rubrik' 'x|y' '[]' '{"desktop-entry": <"org.kde.neochat">}' 0
check "(uint32 7,)" Notify Post 7 "''" 'Faktura' "''" '["default", "Öppna"]' '{"urgency": <byte 1>}' 0
check "(['body'],)" GetCapabilities
check "('pknotis', 'pekskal', '1', '1.2')" GetServerInformation
check "()" CloseNotification 7

kill $pid 2>/dev/null
wait $pid 2>/dev/null
if grep -q hemlig "$LOG" || ! grep -q Anna "$LOG"; then
	echo "FEL: loggen ska ha rubriken men inte texten:"
	cat "$LOG"
	fail=1
fi
exit $fail
