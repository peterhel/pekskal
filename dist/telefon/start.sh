#!/bin/sh
# Startar baresip (motorn för pktelefon) i bakgrunden, styrs via ctrl_tcp 127.0.0.1:4444.
# Slår först på den interna mikrofonens väg i rt5640 (IN3, som UCM:s HiFi "Mic"): bara mixer-
# brytare, DAPM driver vägen först när en inspelning öppnas. Utan dem ger capture EIO.
for s in "RECMIXL BST3 Switch" "RECMIXR BST3 Switch" "Stereo ADC MIXL ADC1 Switch" \
         "Stereo ADC MIXR ADC1 Switch" "Mono ADC MIXL ADC1 Switch" "Mono ADC MIXR ADC1 Switch" \
         "Internal Mic Switch"; do
	amixer -q -c rt5640 cset name="$s" on
done
# Privat pulseaudio med webrtc-ekosläckning för baresip (egen socket, se ~/.baresip/pulse/ec.pa och ~/.asoundrc).
ECRT=/run/user/$(id -u)/lamina-ec
# Normalt kör den som systemd --user-enheten baresip-ec.service (Restart=always, linger på).
XDG_RUNTIME_DIR=/run/user/$(id -u) systemctl --user start baresip-ec.service 2>/dev/null
if ! PULSE_SERVER=unix:$ECRT/native pactl info >/dev/null 2>&1; then
	sleep 2
fi
if ! PULSE_SERVER=unix:$ECRT/native pactl info >/dev/null 2>&1; then
	# reserv om systemd --user inte går att nå
	mkdir -p $ECRT
	PULSE_RUNTIME_PATH=$ECRT PULSE_STATE_PATH=$HOME/.baresip/pulse pulseaudio -n -F $HOME/.baresip/pulse/ec.pa \
		--daemonize=yes --exit-idle-time=-1 --use-pid-file=no --system=no --log-target=file:$HOME/.baresip/pulse/log
	sleep 2
fi
pgrep -u "$(id -u)" -x baresip >/dev/null && exit 0
XDG_RUNTIME_DIR=/run/user/$(id -u) systemctl --user start baresip.service
