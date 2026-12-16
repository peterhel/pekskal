# pekskal

Ett minimalt pekskal för gamla phablets. Först ut är Lamina T701BR: Atom Z3735G, 890 MB RAM,
i915, en 800x1280-panel och Goodix-pekskärm.

Skalet är en enda process i C. Den tar skärmen själv via KMS och läser pekskärmen via evdev,
ritar i CPU och har en minimal Wayland-server för en app i taget. Målet: en bokstav syns i
bildrutan direkt efter trycket, och skalet ryms under 40 MB.

Uppmätt på plattan (2026-12-16):

| | |
|---|---|
| Binär | 47 KB (plus libdrm, freetype, libwayland-server) |
| RSS, hem + tangentbord | ~11 MB |
| RSS, med foot synlig | ~20 MB |
| Tryck → bildruta, skalets tangentbord | median 12–17 ms |
| Tryck → bokstav i foot | median 18 ms |

## Bygga

    make          # ./pekskal
    make test     # värdtester, rör aldrig /dev/dri eller /dev/input

Kräver libdrm, freetype2 och libwayland-server (dev-paketen) samt wayland-scanner.

## Köra

Stoppa det som äger skärmen (t.ex. `systemctl stop lightdm`) och kör som root:

    ./pekskal [--card /dev/dri/card1] [--input /dev/input/event0] [--mm BxH]
              [--app foot] [--app-user phablet] [--repaint-ms 6] [--log FIL]

App-rutan startar `--app` som `--app-user` via `WAYLAND_SOCKET`. Raden överst blir en
Hem-knapp när appen visas.
