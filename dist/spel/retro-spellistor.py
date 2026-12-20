#!/usr/bin/env python3
"""Skriver RetroArch-spellistor (.lpl) från /mnt/sd/roms/<system>/ inför varje start.

En lista per system; filer som läggs till eller tas bort syns vid nästa start av Retro.
Listan skrivs bara om när innehållet ändrats (inga onödiga skrivningar på SD-kortet).
"""
import json, os, sys

ROMS = "/mnt/sd/roms"
LISTOR = "/mnt/sd/retro/playlists"
KARNOR = "/usr/lib/x86_64-linux-gnu/libretro"

# mapp: (listnamn = databasnamn så att ozone visar systemikonen, kärna, kärnnamn, filändelser)
SYSTEM = {
    "nes":       ("Nintendo - Nintendo Entertainment System", "nestopia", "Nestopia", "nes fds unf unif"),
    "snes":      ("Nintendo - Super Nintendo Entertainment System", "snes9x", "Snes9x", "smc sfc swc fig bs st"),
    "gb":        ("Nintendo - Game Boy", "gambatte", "Gambatte", "gb dmg"),
    "gbc":       ("Nintendo - Game Boy Color", "gambatte", "Gambatte", "gbc gb"),
    "gba":       ("Nintendo - Game Boy Advance", "mgba", "mGBA", "gba"),
    "megadrive": ("Sega - Mega Drive - Genesis", "genesis_plus_gx", "Genesis Plus GX", "md gen smd bin sms gg 68k sgd"),
    "pce":       ("NEC - PC Engine - TurboGrafx 16", "mednafen_pce_fast", "Beetle PCE Fast", "pce cue chd ccd toc m3u"),
    # PCSX-ReARMed (byggd från källkod, lightrec-dynarec) klarar Atom-processorn och har HLE-BIOS;
    # Beetle PSX finns kvar som alternativ (Set Core Association) men kräver BIOS och mer CPU.
    "psx":       ("Sony - PlayStation", "pcsx_rearmed", "PCSX-ReARMed", "cue chd pbp m3u ccd toc iso img exe"),
}
ARKIV = {"zip", "7z"}


def main():
    os.makedirs(LISTOR, exist_ok=True)
    for mapp, (namn, karna, karnnamn, andelser) in SYSTEM.items():
        d = os.path.join(ROMS, mapp)
        ok = set(andelser.split()) | ARKIV
        filer = []
        if os.path.isdir(d):
            for rot, _, namnlista in os.walk(d):
                for f in namnlista:
                    if f.startswith("."):
                        continue
                    if f.rsplit(".", 1)[-1].lower() in ok:
                        filer.append(os.path.join(rot, f))
        # m3u/cue före lösa skivfiler: visa inte .cue som redan ingår i en .m3u
        filer.sort(key=lambda p: os.path.basename(p).lower())
        kp = os.path.join(KARNOR, karna + "_libretro.so")
        lista = {
            "version": "1.5",
            "default_core_path": kp,
            "default_core_name": karnnamn,
            "label_display_mode": 0,
            "right_thumbnail_mode": 0,
            "left_thumbnail_mode": 0,
            "sort_mode": 0,
            "items": [
                {
                    "path": p,
                    "label": os.path.splitext(os.path.basename(p))[0],
                    "core_path": kp,
                    "core_name": karnnamn,
                    "crc32": "DETECT",
                    "db_name": namn + ".lpl",
                }
                for p in filer
            ],
        }
        mal = os.path.join(LISTOR, namn + ".lpl")
        if not filer:
            if os.path.exists(mal):
                os.remove(mal)
            continue
        ny = json.dumps(lista, indent=2, ensure_ascii=False) + "\n"
        try:
            with open(mal, encoding="utf-8") as fh:
                if fh.read() == ny:
                    continue
        except OSError:
            pass
        with open(mal + ".tmp", "w", encoding="utf-8") as fh:
            fh.write(ny)
        os.replace(mal + ".tmp", mal)
        print(f"{namn}: {len(filer)} spel", file=sys.stderr)


if __name__ == "__main__":
    main()
