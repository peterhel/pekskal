#!/bin/sh
# Körs inne i cage. wlroots tappar skalets första configure (1280x800) och ger utgången 1280x720,
# så sätt storleken med wlr-output-management innan RetroArch öppnar sitt fönster.
wlr-randr --output WL-1 --custom-mode "${RETRO_STORLEK:-1280x800}" 2>&1
exec retroarch --verbose "$@"
