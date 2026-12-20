#!/bin/sh
# NeoChat (KDE/Kirigami, Qt6) i samma sandlåda som Chatt (chatt.sh): Qt på Wayland, Kirigami i mobilläge.
export CHATT_APP=neochat CHATT_LOG=${CHATT_LOG:-/tmp/neochat.log}
export CHATT_EXTRA="QT_QPA_PLATFORM=wayland QT_QUICK_CONTROLS_MOBILE=1 QT_WAYLAND_DISABLE_WINDOWDECORATION=1 QT_IM_MODULE=wayland QT_SCALE_FACTOR=1.5 $CHATT_EXTRA"
exec /home/phablet/chatt/chatt.sh "$@"
