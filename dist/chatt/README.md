# Chatt (Matrix: NeoChat eller Fractal)

Chatt-rutan kör en Matrix-klient från en Alpine-rotfs (`/opt/alpine`, musl, aktuella GTK4/Qt6) i
`bwrap`, som phablet, med en egen D-Bus-session. Värdens Ubuntu Touch rörs inte. NeoChat är den som
används (`neochat.sh` i applistan); Fractal finns kvar som standard i `chatt.sh`.

Inne i sandlådan (`inne.sh`) startas, på sessionens buss:

- `pknotis` (`apps/pknotis`, byggd mot musl): tar `org.freedesktop.Notifications` och gör varje
  notis till en toast i pekskal via väckningssocketen `/run/pekskal-wake.sock`.
- `oo7-daemon --login`: Secret Service med en egen nyckelring (`~/chatt/keyrings`, inbunden över
  `~/.local/share/keyrings`), upplåst med lösenordet i `~/chatt/.nyckel`.
- för NeoChat: `kunifiedpush-distributor` (UnifiedPush via ntfy).
- sedan klienten.

| Fil | Plats på plattan | Vad |
|---|---|---|
| `chatt.sh` | `~/chatt/chatt.sh` | bwrap-sandlådan (rotfs, $HOME, XDG_RUNTIME_DIR, väckningssocketen), GPU eller cairo |
| `inne.sh` | `~/chatt/inne.sh` | körs inne i `dbus-run-session`: pknotis, oo7, distributören, klienten |
| `neochat.sh` | `~/chatt/neochat.sh` | NeoChat i mobilläge på Wayland, skala 1,5 |
| `pk-oppna-url` | `/opt/alpine/usr/local/bin/pk-oppna-url` | länkar från klienten: sparas i `~/webb/öppna.url`, Webb-rutan öppnar dem |
| `kunifiedpush-distributor.conf.exempel` | `~/.config/KDE/kunifiedpush-distributor.conf` | ntfy-server och token för push |
| `patchar/` | | lokala patchar mot libQuotient och NeoChat, se nedan |

## Installera

1. Alpine-roten i `/opt/alpine` (alpine:edge, byggd på värden med docker och uppackad på plattan),
   med bland annat `neochat`, `fractal`, `oo7-server` (ger `/usr/libexec/oo7-daemon`),
   `kunifiedpush`, `dbus`, `glib` (gdbus), typsnitt och Mesa. libQuotient och NeoChat byggda
   med patcharna nedan och installerade med `apk add --allow-untrusted`.
2. `pknotis` byggd i Alpine (`apps/pknotis`, `dbus-dev`) till `/opt/alpine/usr/local/bin/pknotis`,
   och `pk-oppna-url` till `/opt/alpine/usr/local/bin/`.
3. Som phablet:

       install -d -m 700 ~/chatt ~/chatt/keyrings
       install -m 755 chatt.sh inne.sh neochat.sh ~/chatt/
       (umask 077; openssl rand -hex 16 > ~/chatt/.nyckel)    # nyckelringens lösenord, slumpat
       install -D -m 600 kunifiedpush-distributor.conf.exempel ~/.config/KDE/kunifiedpush-distributor.conf
                                                              # fyll i <NTFY_URL> och <NTFY_TOKEN>

4. I applistan: `Chatt|/home/phablet/chatt/neochat.sh|stående|utantgb|bakgrund|…` (se
   `dist/apps.conf.exempel`).

`chatt.sh` läser `~/chatt/test.env` om den finns (miljö för mätningar), och loggar till
`/tmp/chatt.log` (`/tmp/neochat.log` för NeoChat). Miljö: `GPU=0` ger cairo på wl_shm,
`GSKR=` väljer GTK-renderare, `NICE=` processens nice.

## Patcharna

Båda är byggda som Alpine-paket med `pkgrel=90` (APKBUILD från aports, patchen tillagd i `source=`).
De lyder under respektive projekts licens (libQuotient: LGPL-2.1-or-later, NeoChat: GPL).

- `libquotient-0001-room-updateStats-empty-timeline.patch` (libQuotient 0.9.6.1):
  `Room::Private::updateStats` tog `timeline.front()` på en tom tidslinje för inbjudna rum när all
  historik var laddad, och NeoChat kraschade (abort). Patchen hoppar över läsmarkören när
  tidslinjen är tom.
- `neochat-0001-notifications-fallback-from-sync.patch` (NeoChat 26.08.3): NeoChat visar notiser
  bara från `GET /notifications`, som Continuwuity inte har (404 `M_UNRECOGNIZED`). Med patchen
  slås en reservväg på vid 404: efter varje sync gås rummen igenom och det nyaste meddelandet från
  någon annan (även krypterade) sedan förra gången blir en notis. Inbjudningar får en notis per rum;
  tysta rum och "bara nämningar" respekteras, läskvittensen likaså. Serverns egna push-regler
  utvärderas inte. Meddelandetexten loggas inte.

## Platshållare

- `<NTFY_URL>`: ntfy-servern (t.ex. `https://ntfy.example.org`).
- `<NTFY_TOKEN>`: åtkomsttoken till ntfy. Står bara i filen på plattan (0600).
- `~/chatt/.nyckel` skapas på plattan och checkas aldrig in.
