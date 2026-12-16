# pkmusik

Musikappen för pekskal: Jellyfin, lokala filer och webbradio. En egen Wayland-klient (wl_shm,
xdg_shell, wl_touch) som ritar i CPU med skalets fb- och font-kod. Uppspelning via libmpv
(bara ljud, ALSA `default`), listor från Jellyfin via libcurl i appens egen loop.

## Bygga

    make          # ./pkmusik
    make test     # värdtester; inget nät, ingen Jellyfin, ingen ljudenhet

Kräver dev-paketen för freetype2, wayland-client, libcurl och libmpv (bara headern: libmpv laddas
med dlopen vid första uppspelningen), samt wayland-scanner. Testerna bygger också skalets
Wayland-server (libdrm, wayland-server) och kör pkmusik mot den headless.

Valfritt i `build/`:

    MUSIK_MP3=fil.mp3 ./test_wl_musik ../pkmusik          # spela via mpv (ao=null)
    MUSIK_JF_URL=http://127.0.0.1:8000 ./test_wl_musik ../pkmusik   # albumlista via curl

## Köra

Från skalet: `pekskal --app /väg/till/pkmusik`. Appen ansluter via `WAYLAND_SOCKET` eller
`WAYLAND_DISPLAY`.

    pkmusik [--font TTF] [--conf FIL] [--ao alsa|null]
    pkmusik --headless [--dump FIL.ppm] [--play FIL|URL] [--seconds N] [--ao null]

`--headless` ritar källvyn i minnet, spelar ev. `--play` i N sekunder och skriver RSS.

## Konfig

`~/.config/pekskal/musik.conf`, se `musik.conf.example`:

    jellyfin_url = http://server:8096
    jellyfin_user_id = <användarens id>
    jellyfin_token = <API-nyckel>
    music_dir = ~/Musik
    radio = Sveriges Radio P1|https://www.sverigesradio.se/topsy/direkt/srapi/132.mp3

Rader som börjar med `#` är kommentarer; `#` längre in hör till värdet.
Filen kan innehålla en API-nyckel: är den läsbar för grupp eller andra varnar pkmusik på stderr
(`chmod 600`). Saknas Jellyfin-raderna visar Jellyfin-vyn "inte konfigurerad". Lokalt: varje mapp i
`music_dir` är ett album, ljudfilerna i den (mp3, flac, ogg, opus, m4a) är spåren.

## Vyer

Källor → Jellyfin/Lokalt → album → spår; källor → Radio. Tryck på ett spår spelar albumet från
det spåret; tryck på en kanal spelar den (föregående/nästa byter kanal). Spelaren längst ned:
tidslinjen (tryck = hoppa dit), titel och artist (för radio: låten ur strömmen),
föregående / spela-paus / nästa. Listor rullas med fingret; rör sig fingret mer än 3 mm är det
ett drag, annars ett tryck.

Bara det som ändrats ritas om. I vila finns ingen timer; medan något spelar uppdateras
tidslinjen en gång i sekunden.

## Uppmätt på värden (x86_64, 800x840, 2026-12-16)

| | RSS |
|---|---|
| I vila (Wayland, headless-servern) | ~15 MB |
| Under uppspelning (libmpv + ffmpeg laddade) | ~60–63 MB |

## Tredjepartskod

`third_party/jsmn/`: jsmn (MIT), se `KÄLLA` och `LICENSE`.
