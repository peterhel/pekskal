#!/bin/sh
# Kan nätet väcka plattan ur s2idle? Körs på plattan (som phablet; sudo bara för --wowlan och
# --rtc). Utan flaggor läser skriptet bara: wifikortets drivrutin, WoWLAN-stöd (iw), vilka
# enheter som får väcka, mem_sleep och RTC-larmet.
#
#   sh wake-probe.sh                 läs och skriv ut
#   sh wake-probe.sh --wowlan        sudo iw phy PHY wowlan enable disconnect magic-packet, visa
#   sh wake-probe.sh --rtc SEK [N]   N cykler (1): larm om SEK s, s2idle, vakna, skriv tid och
#                                    batteriets spänning/laddning före och efter. Skärmen ska vara
#                                    av (pekskal: power short). Rör inga blockenheter.
set -u
dev=${WLAN:-wlan0}
sys=/sys/class/net/$dev
echo "== $dev"
if [ -e "$sys" ]; then
	echo "drivrutin: $(basename "$(readlink -f "$sys/device/driver")" 2>/dev/null)"
	echo "buss:      $(readlink -f "$sys/device")"
	phy=$(cat "$sys/phy80211/name" 2>/dev/null)
	echo "phy:       ${phy:-?}"
	for w in "$sys/device/power/wakeup" "$sys/device/../power/wakeup" "$sys/device/../../power/wakeup"; do
		[ -e "$w" ] && echo "wakeup:    $(readlink -f "$w") = $(cat "$w")"
	done
else
	echo "finns inte"
	phy=
fi
if [ -n "${phy:-}" ] && command -v iw >/dev/null; then
	echo "== WoWLAN (iw phy $phy info)"
	iw phy "$phy" info | sed -n '/WoWLAN support/,/^[[:space:]]*[A-Z][a-z]*[^:]*:$/p' | sed '$d'
	iw phy "$phy" info | grep -q 'WoWLAN support' || echo "inget WoWLAN-stöd i drivrutinen"
	echo "nu: $(iw phy "$phy" wowlan show 2>&1 | head -3 | tr '\n' ' ')"
fi
echo "== viloläge"
echo "mem_sleep: $(cat /sys/power/mem_sleep 2>/dev/null)"
echo "wakeup-källor som är på:"
for w in /sys/bus/*/devices/*/power/wakeup; do
	[ "$(cat "$w" 2>/dev/null)" = enabled ] && echo "  $(dirname "$(dirname "$w")")"
done
rtc=/sys/class/rtc/rtc0
if [ -w $rtc/wakealarm ]; then alarm=skrivbar; elif [ -e $rtc/wakealarm ]; then alarm="finns, kräver root"; else alarm="finns inte"; fi
echo "rtc0: $(cat $rtc/name 2>/dev/null), wakealarm: $alarm"

bat() {
	for b in /sys/class/power_supply/*; do
		[ "$(cat "$b/type" 2>/dev/null)" = Battery ] || continue
		printf '%s V=%s cap=%s%% charge=%s energy=%s status=%s' "$(basename "$b")" \
			"$(cat "$b/voltage_now" 2>/dev/null)" "$(cat "$b/capacity" 2>/dev/null)" \
			"$(cat "$b/charge_now" 2>/dev/null)" "$(cat "$b/energy_now" 2>/dev/null)" "$(cat "$b/status" 2>/dev/null)"
	done
}

case "${1:-}" in
--wowlan)
	[ -n "${phy:-}" ] || exit 1
	sudo iw phy "$phy" wowlan enable disconnect magic-packet && iw phy "$phy" wowlan show
	;;
--rtc)
	sek=${2:?--rtc SEK [N]}
	n=${3:-1}
	i=0
	while [ "$i" -lt "$n" ]; do
		i=$((i + 1))
		echo "== cykel $i: $(bat)"
		t0=$(date +%s)
		sudo sh -c "echo 0 > $rtc/wakealarm; echo +$sek > $rtc/wakealarm; echo freeze > /sys/power/state"
		t1=$(date +%s)
		echo "vaken efter $((t1 - t0)) s: $(bat)"
		# Hur lång tid tar wifi och pkpush på sig att vara uppe igen?
		t2=$(date +%s)
		while ! ip -4 addr show "$dev" | grep -q inet && [ $(($(date +%s) - t2)) -lt 30 ]; do sleep 0.2; done
		echo "wifi har adress efter $(($(date +%s) - t1)) s"
		journalctl -u pkpush --since "@$t1" -o cat 2>/dev/null | grep -m1 'strömmen är uppe' >/dev/null &&
			echo "pkpush uppe igen (journalen)"
	done
	;;
esac
