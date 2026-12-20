# Spel (ScummVM och RetroArch)

Spelen ligger på SD-kortet (`/mnt/sd`, se `dist/system`): ScummVM-spelen i `/mnt/sd/spel/<spel>`,
ROM:ar i `/mnt/sd/roms/<system>` och RetroArchs sparade spel, spellistor och overlays i
`/mnt/sd/retro`. Inga spel eller ROM:ar finns i repot.

| Fil | Plats på plattan | Vad |
|---|---|---|
| `scummvm-spel.sh` | `~/spel/scummvm-spel.sh` | ett ScummVM-spel (eller spellistan) på Wayland med ljud via ALSA default |
| `retro.sh` | `~/spel/retro.sh` | Retro-rutan: skriver spellistorna, startar RetroArch i cage |
| `retro-inne.sh` | `~/spel/retro-inne.sh` | körs i cage: sätter utgången till 1280x800 och startar RetroArch |
| `retro-spellistor.py` | `~/spel/retro-spellistor.py` | en `.lpl` per system från `/mnt/sd/roms/<system>/` |
| `retroarch.cfg` | `~/.config/retroarch/retroarch.cfg` | inställningarna uppsättningen bygger på (resten är standard) |
| `retro-pekare/` | `~/.local/share/retro-pekare/` | ett osynligt pekartema (1x1, genomskinlig), så att cage inte ritar en pil |

## Installera

    sudo apt install scummvm retroarch cage wlr-randr libretro-core-info \
        libretro-nestopia libretro-snes9x libretro-gambatte libretro-mgba \
        libretro-genesisplusgx libretro-beetle-pce-fast
    install -d ~/spel ~/.config/retroarch ~/.local/share
    install -m 755 scummvm-spel.sh retro.sh retro-inne.sh retro-spellistor.py ~/spel/
    install -m 644 retroarch.cfg ~/.config/retroarch/retroarch.cfg
    cp -a retro-pekare ~/.local/share/
    mkdir -p /mnt/sd/roms/{nes,snes,gb,gbc,gba,megadrive,pce,psx} \
             /mnt/sd/retro/{playlists,saves,states,screenshots,bios,thumbnails,overlays,downloads}

PS1-kärnan PCSX-ReARMed (lightrec, HLE-BIOS) byggs från källkod och läggs som
`/usr/lib/x86_64-linux-gnu/libretro/pcsx_rearmed_libretro.so`; Ubuntus Beetle PSX
(`libretro-beetle-psx`) går också men vill ha BIOS och mer CPU än Atomen har. Pekknapparna är
`neo-retropad` ur libretros overlays (common-overlays), kopierade till `/mnt/sd/retro/overlays`.

ScummVM-spelen läggs in i `~/.config/scummvm/scummvm.ini` (ScummVM:s egen "Lägg till spel" eller
`scummvm --add --path=/mnt/sd/spel/<spel>`). En ruta per spel är ett skript på två rader:

    #!/bin/sh
    exec "$HOME/spel/scummvm-spel.sh" queen        # sektionen i scummvm.ini

`~/spel/steelsky.render` med `sw` ger Mesa llvmpipe i stället för i915. Loggen per spel:
`~/spel/logg-<spel>.log`.

## Varför cage

RetroArch öppnar en ny Wayland-anslutning varje gång ett spel startas eller stängs, innan den
gamla är stängd. pekskal tar bara en ny klient från appens processgrupp när den gamla är borta, så
spelet blev en egen app. cage (en kioskkompositor) håller den enda anslutningen till skalet, och
RetroArch byter fritt inne i den. `retro.sh` letar efter skalets socket
`/run/pekskal-rt/pk-labb` (från `dist/pekskal.service`). wlroots tappar skalets första configure och
ger utgången 1280x720, därför sätter `retro-inne.sh` storleken med `wlr-randr` (`RETRO_STORLEK`).
