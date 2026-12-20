#!/bin/sh
# Startar ett ScummVM-spel (eller spellistan utan argument) i pekskal: Wayland, liggande.
# Användning: scummvm-spel.sh [target]   (target = sektionen i ~/.config/scummvm/scummvm.ini)
# ~/spel/steelsky.render: "sw" = Mesa llvmpipe via wl_shm, annars i915 (crocus) via dmabuf.
export SDL_VIDEODRIVER=wayland
export SDL_AUDIODRIVER=alsa
export AUDIODEV=default
[ -z "$RENDER" ] && [ -f "$HOME/spel/steelsky.render" ] && RENDER=$(cat "$HOME/spel/steelsky.render")
[ "$RENDER" = sw ] && export LIBGL_ALWAYS_SOFTWARE=1
T="${1:-launcher}"
LOG="$HOME/spel/logg-$T.log"
echo "start $(date +%s.%N)" >"$LOG"
if [ -n "$1" ]; then
	exec /usr/games/scummvm --config="$HOME/.config/scummvm/scummvm.ini" "$1" >>"$LOG" 2>&1
else
	exec /usr/games/scummvm --config="$HOME/.config/scummvm/scummvm.ini" >>"$LOG" 2>&1
fi
