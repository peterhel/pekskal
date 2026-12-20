#!/bin/sh
# Retro (RetroArch) i pekskal: spellistor från /mnt/sd/roms, sedan RetroArch i cage.
#
# Varför cage: RetroArch startar om videodrivern (en ny Wayland-anslutning) när ett spel startas
# eller stängs. pekskal tar bara en ny klient från appens processgrupp när den gamla är borta, och
# RetroArch:s nya anslutning kommer innan den gamla stängts, så spelet blev en egen app ('RetroArch
# mGBA …', stående). cage (kiosk-kompositor) håller den enda anslutningen till skalet och RetroArch
# får byta anslutning fritt inne i den.
[ -S /run/pekskal-rt/pk-labb ] && export WAYLAND_DISPLAY=/run/pekskal-rt/pk-labb
# Osynlig pekare: cage ritar annars en muspil där fingret senast var.
export XCURSOR_PATH="$HOME/.local/share/retro-pekare" XCURSOR_THEME=default
/usr/bin/python3 "$HOME/spel/retro-spellistor.py" 2>>/tmp/retro.log
exec cage -d -- "$HOME/spel/retro-inne.sh" "$@" >>/tmp/retro.log 2>&1
