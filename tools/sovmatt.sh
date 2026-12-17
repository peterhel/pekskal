#!/bin/sh
# Vad plattan gör under S sekunder (standard 60), t.ex. med skärmen av och musik: CPU-belastning,
# avbrott per sekund (alla CPU:er), skalets och pkspelares väckningar per sekund (frivilliga
# kontextbyten) och CPU-tid, och batteriets spänning, effekt och ström före och efter.
# Körs på plattan som root (eller som vem som helst: då syns bara egna processers byten):
#   sudo sh sovmatt.sh 300
S=${1:-60}

cpu() { awk '/^cpu /{ print $2+$3+$4+$7+$8, $5+$6 }' /proc/stat; }
irq() { awk 'NR==1{ n=NF; next } { for (i=2; i<=n+1; i++) if ($i ~ /^[0-9]+$/) s+=$i } END{ print s }' /proc/interrupts; }
# 'frivilliga ofrivilliga utime+stime (tick)' för första processen med namnet $1, "- - -" om ingen.
proc() {
	pid=$(pgrep -xo "$1") || { echo "- - -"; return; }
	v=$(awk '/^voluntary_ctxt_switches/{ v=$2 } /^nonvoluntary_ctxt_switches/{ n=$2 } END{ print v, n }' /proc/$pid/status)
	t=$(awk '{ print $14+$15 }' /proc/$pid/stat)
	echo "$v $t"
}
bat() {
	for d in /sys/class/power_supply/*; do
		[ "$(cat $d/type 2>/dev/null)" = Battery ] || continue
		printf '%s: ' "${d##*/}"
		for f in capacity voltage_now power_now current_now; do
			[ -r $d/$f ] && printf '%s=%s ' $f "$(cat $d/$f)"
		done
		echo
	done
}

echo "före:"; bat
c0=$(cpu); i0=$(irq); p0=$(proc pekskal); m0=$(proc pkspelare)
sleep "$S"
c1=$(cpu); i1=$(irq); p1=$(proc pekskal); m1=$(proc pkspelare)
echo "efter $S s:"; bat
hz=$(getconf CLK_TCK)
echo "$c0 $c1" | awk '{ b=$3-$1; i=$4-$2; printf "CPU: %.1f %% upptagen\n", (b+i) ? 100*b/(b+i) : 0 }'
echo "$i0 $i1 $S" | awk '{ printf "avbrott: %.1f/s\n", ($2-$1)/$3 }'
for n in pekskal pkspelare; do
	[ $n = pekskal ] && a="$p0 $p1" || a="$m0 $m1"
	echo "$n $a $S $hz" | awk '$2 == "-" || $5 == "-" { print $1 ": kör inte"; next }
		{ printf "%s: %.2f väckningar/s (+%d ofrivilliga), CPU %.2f %%\n", $1, ($5-$2)/$8, $6-$3, 100*($7-$4)/$9/$8 }'
done
