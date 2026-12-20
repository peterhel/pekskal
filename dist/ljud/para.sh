#!/bin/bash
# para.sh: Bluetooth-hörlurar på Lamina-plattan.
#   para.sh sok [SEK]      sök i SEK sekunder (standard 15) och lista enheter som hittades
#   para.sh lista          kända enheter (parkopplade/betrodda/anslutna)
#   para.sh para MAC       parkoppla, lita på och anslut (hörlurarna i parkopplingsläge)
#   para.sh anslut MAC     anslut en redan parkopplad enhet
#   para.sh koppla-fran MAC
#   para.sh glom MAC       ta bort parkopplingen
#   para.sh status         ljudväg (högtalare/hörlurar) och bluealsa-PCM:er
# Betrodda (trust) hörlurar ansluter själva när de slås på; tjänsten lamina-bt-ljud ser det,
# byter ljudväg och skickar notis.
set -u
cmd=${1:-status}
mac=${2:-}

kraver_mac() {
    [[ $mac =~ ^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$ ]] || { echo "ange MAC, t.ex. $0 $cmd <HEADPHONES_MAC>" >&2; exit 2; }
    mac=${mac^^}
}

info() { bluetoothctl info "$mac" 2>/dev/null; }

lista() {
    bluetoothctl devices | while read -r _ m namn; do
        i=$(bluetoothctl info "$m" 2>/dev/null)
        flaggor=""
        grep -q 'Paired: yes' <<<"$i" && flaggor+=" parkopplad"
        grep -q 'Trusted: yes' <<<"$i" && flaggor+=" betrodd"
        grep -q 'Connected: yes' <<<"$i" && flaggor+=" ANSLUTEN"
        grep -q 'UUID: Audio Sink' <<<"$i" && flaggor+=" (ljud)"
        rssi=$(sed -n 's/^\s*RSSI: .*(\(-\?[0-9]*\))/\1/p;s/^\s*RSSI: \(-\?[0-9]*\)$/\1/p' <<<"$i" | head -1)
        printf '%s  %-28s%s%s\n' "$m" "$namn" "$flaggor" "${rssi:+  rssi $rssi}"
    done
}

case $cmd in
sok)
    sek=${2:-15}
    echo "söker i $sek s ..."
    bluetoothctl --timeout "$sek" scan on >/dev/null 2>&1
    lista
    ;;
lista) lista ;;
para)
    kraver_mac
    if ! info | grep -q '^Device'; then
        echo "enheten är okänd, söker upp till 20 s ..."
        { echo "scan on"; for _ in $(seq 20); do sleep 1; bluetoothctl info "$mac" >/dev/null 2>&1 && break; done; echo "scan off"; sleep 1; echo quit; } | bluetoothctl >/dev/null 2>&1
        info | grep -q '^Device' || { echo "hittade inte $mac; är hörlurarna i parkopplingsläge?" >&2; exit 1; }
    fi
    echo "parkopplar $mac ..."
    { echo "pairable on"; echo "agent NoInputNoOutput"; echo "default-agent"; sleep 1
      echo "pair $mac"; for _ in $(seq 25); do sleep 1; bluetoothctl info "$mac" 2>/dev/null | grep -q 'Paired: yes' && break; done
      echo "trust $mac"; sleep 1
      echo "connect $mac"; for _ in $(seq 15); do sleep 1; bluetoothctl info "$mac" 2>/dev/null | grep -q 'Connected: yes' && break; done
      echo "pairable off"; sleep 1; echo quit; } | bluetoothctl >/tmp/para-$$.log 2>&1
    i=$(info)
    grep -E 'Name|Alias|Paired|Bonded|Trusted|Connected' <<<"$i"
    if grep -q 'Connected: yes' <<<"$i"; then
        echo "klart. ljudväg: $(cat /run/lamina-ljud/ut 2>/dev/null)"; rm -f /tmp/para-$$.log
    else
        echo "inte ansluten; logg: /tmp/para-$$.log" >&2; exit 1
    fi
    ;;
anslut) kraver_mac; bluetoothctl --timeout 20 connect "$mac" ;;
koppla-fran) kraver_mac; bluetoothctl disconnect "$mac" ;;
glom) kraver_mac; bluetoothctl remove "$mac" ;;
status)
    echo "ljudväg: $(cat /run/lamina-ljud/ut 2>/dev/null || echo 'okänd (lamina-bt-ljud körs inte, högtalaren gäller)')"
    bluealsa-cli list-pcms 2>/dev/null
    lista | grep -E 'ANSLUTEN|parkopplad' || true
    ;;
*) sed -n '2,10p' "$0"; exit 2 ;;
esac
