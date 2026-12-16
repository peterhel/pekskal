# pekskal

Ett minimalt pekskal för gamla phablets. Först ut är Lamina T701BR: Atom Z3735G, 890 MB RAM,
i915, en 800x1280-panel och Goodix-pekskärm.

Skalet är en enda process i C. Den tar skärmen själv via KMS och läser pekskärmen via evdev,
ritar i CPU och har en minimal Wayland-server för apparna: flera kan köra samtidigt, en visas åt
gången. Målet: en bokstav syns i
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
              [--apps FIL] [--app foot] [--app-user phablet] [--repaint-ms 6] [--log FIL]
              [--card-id rt5640] [--keys DEV] [--jack DEV] [--verbose] [--nice -10]

Hemmet visar en ruta per app (så många som ryms mellan textraden och tangentbordet). Listan
läses från `/etc/pekskal/apps.conf` och sedan `--app-user`s `~/.config/pekskal/apps.conf` (samma
namn ersätts, nya läggs sist), eller bara från `--apps FIL`. `--app KOMMANDO` är en lista med en
rad. Ingen lista: en ruta `Terminal|foot`. En app per rad:

    # Namn|kommando[|#rrggbb]
    Terminal|foot
    Webb|epiphany|#3366cc

Felaktiga rader hoppas över med en rad på stderr. Ett tryck på rutan startar appen som
`--app-user` via `WAYLAND_SOCKET`, eller visar den om den redan kör (rutan har då en liten
markering). Medan en app visas är raden överst `< Hem`, appens namn och `×`, som stänger appen:
`xdg_toplevel.close`, efter 3 s SIGTERM och efter 2 s till SIGKILL. Dolda appar får inga bilder
kopierade och frame-callbacks en gång per sekund. En klient som ansluter via socketen blir en
egen app, 'okänd'.

GPU-renderade appar (EGL/Mesa) får `zwp_linux_dmabuf_v1` version 4 med kortets renderingsnod som
main_device: bara XRGB8888, ARGB8888, XBGR8888 och ABGR8888 med modifier LINEAR. Ingen scanout:
skalet mappar bufferten och kopierar det skadade till appens bild, som för wl_shm, omgivet av
`DMA_BUF_IOCTL_SYNC`. `--verbose` loggar kopieringstiden (snitt och längsta) per 100 bilder.

Volym: skalet läser mixern direkt (`/dev/snd/controlC<N>` för kortet `--card-id`, utan
libasound) och styr `… Master Playback Volume`, gemensam för högtalare och hörlurar, i procent i
dB-skala. Volymknapparna (första `/dev/input/event*` med `KEY_VOLUMEUP`, eller `--keys DEV`)
stegar 6 %, upprepar efter 400 ms och sedan var 120 ms; båda samtidigt eller ned till 0 = tyst.
Vid ändring syns en volymlist under textraden i 1,5 s, där tryck och drag ändrar volymen; på
hemmet visar högtalarfältet till höger i textraden nivån och visar listen vid tryck. Hörlurar in
(`SW_HEADPHONE_INSERT`, eller `--jack DEV`): högtalaren av och hörlurarna på, ut: tvärtom.
Nivån sparas inte av skalet. `--verbose` loggar kortens och mixerns elementnamn.

Under last (tar/gzip mot eMMC, swap) ska skalet inte stanna: det går med nice `--nice` (-10) och
ioprio best-effort 0, och apparna det startar får nice 0 och vanlig ioprio. Efter start låses
skalets minne (`mlockall`, antalet MB loggas) och egna ytor som skapas senare låses var för sig;
klienternas shm låses inte. stderr och `--log` samlas i minnet och skrivs högst var 5:e s, bara
när loopen är ledig efter en flip; blir bufferten full slängs de äldsta raderna och antalet
loggas. Tidsloggen får en rad per 100 bildrutor med längsta varvet i loopen (från poll-retur till
nästa poll), med `--verbose` även på stderr.
