# pkmusik

Musikappen för pekskal: Jellyfin, lokala filer och webbradio, i två processer:

- **pkspelare** spelar. Ingen Wayland: äger libmpv (bara ljud, ALSA `default`), spellistan,
  positionen, pausen och volymen. Lever vidare när skalet eller pkmusik startas om eller dör.
- **pkmusik** är fjärrkontrollen: en egen Wayland-klient (wl_shm, xdg_shell, wl_touch) som ritar i
  CPU med skalets fb- och font-kod, hämtar listor från Jellyfin via libcurl i sin egen loop och
  styr pkspelare över en unix-socket.

## Bygga

    make          # ./pkmusik ./pkspelare
    make test     # värdtester; inget nät, ingen Jellyfin, ingen ljudenhet

Kräver dev-paketen för freetype2, wayland-client, libcurl och libmpv (bara headern: pkspelare
laddar libmpv med dlopen vid första uppspelningen), samt wayland-scanner. Testerna bygger också
skalets Wayland-server (libdrm, wayland-server) och kör pkmusik mot den headless:

- `test_spelare`: pkspelare med riktig mpv (ao=null) mot en WAV som testet skriver, och
  socketaktivering (testet är systemd: fd 3, LISTEN_PID/LISTEN_FDS, omstart med en anslutning i
  kön, en andra pkspelare som avslutar).
- `test_wl_musik`: pkmusik mot en falsk pkspelare (testet själv).
- `test_overlev`: skal, pkmusik och pkspelare ihop; skalet och pkmusik dödas, musiken spelar
  vidare, och en ny pkmusik i ett nytt skal visar samma låt.

Går unix-socketar inte att skapa (sandlåda) använder testerna socketpairs (`pkspelare --fd`,
`PKSPELARE_SOCKET`) och säger det; det som hör till själva socketen (0600, en andra pkspelare,
pkmusik som startar pkspelare via skalets appstart, socketaktivering med en riktig socket) provas
då inte.

Valfritt i `build/`:

    MUSIK_JF_URL=http://127.0.0.1:8000 ./test_wl_musik ../pkmusik   # albumlista via curl

## Köra

Från skalet: `pekskal --app /väg/till/pkmusik`. Appen ansluter via `WAYLAND_SOCKET` eller
`WAYLAND_DISPLAY`, och till pkspelare på `/run/pkspelare.sock` om pkspelare.socket finns
(se nedan), annars `$XDG_RUNTIME_DIR/pkspelare`.

    pkmusik [--font TTF] [--conf FIL] [--socket SÖKVÄG] [--spelare PKSPELARE] [--ao alsa|null]
    pkmusik --headless [--dump FIL.ppm]

Svarar ingen på socketen startar pkmusik pkspelare själv (`--spelare`, standard: bredvid
pkmusik; `""` = starta inte), med `--ao`. Det är bara en reserv för när ingen tjänst finns: är
pkspelare.socket installerad (`/etc/systemd/system/pkspelare.socket`) eller lyssnar
`/run/pkspelare.sock`, eller står `spelare_start = nej` i konfigen, startar pkmusik aldrig
någon egen (gäller när `--socket` inte är angiven). Den får en egen session och är varken pkmusiks eller
skalets barn, så × på appen och ett nytt skal når den inte. Bryts förbindelsen ansluter
pkmusik igen direkt (startar pkspelare högst var 5:e sekund); går det inte står "Spelaren svarar
inte" på spelarens rad, och pkmusik fortsätter försöka. `--headless` ritar källvyn i minnet och skriver RSS.

    pkspelare [--socket SÖKVÄG] [--state FIL] [--ao alsa|null] [--fd N …] [--release-after SEK]

Helst som tjänst, socketaktiverad: `pkspelare.socket` och `pkspelare.service` (system,
`User=phablet`, lever utan inloggning; installation i filerna, `systemctl enable --now
pkspelare.socket`). systemd håller `/run/pkspelare.sock` (0600, phablets) och startar tjänsten
vid första anslutningen; pkspelare tar socketen som fd 3 (`LISTEN_PID`/`LISTEN_FDS`, ingen
libsystemd). Socketen finns kvar när tjänsten startas om, och en anslutning under tiden väntar i
kön tills den nya pkspelare tar den, så pkmusik ser aldrig en tom sökväg. Inte i `/run/pekskal`
(skalets kontrollkatalog, 0700 root) och inte i `/run/user/UID` (den skapar och tar bort logind
vid in- och utloggning).

Utan aktivering är socketen `$XDG_RUNTIME_DIR/pkspelare` (`--socket`), och utan XDG_RUNTIME_DIR
samma katalog som skalet ger appen (`/run/user/UID` om den är användarens, annars
`/tmp/pekskal-runtime-UID`). Den är 0600, och bara samma användare släpps in (SO_PEERCRED). Kör
redan en pkspelare på socketen (också systemds) avslutar en ny direkt, så två kör aldrig samtidigt.

Senaste spellistan och spåret sparas i `~/.local/state/pkspelare.json` (0600; Jellyfins adresser
med nyckeln står där), positionen också utom för radio. En ny pkspelare läser in den pausad:
"spela" fortsätter där den slutade, och libmpv laddas först då.

libmpv och ffmpeg (~54 MB) går inte att lämna tillbaka utan att processen slutar, så pkspelare
avslutar sig (status 0, pausad och sparad) när den får `release` och när mpv varit laddad utan att
spela i `--release-after` s (standard 60, 0 = aldrig). Skalet skickar `release` när en app med
`|ljud` i applistan startas (Waydroid, ScummVM: andra som vill ha ljudkortet); bara samma
användare och root släpps in på socketen. Nästa anslutning startar en ny pkspelare (systemd via
pkspelare.socket, annars pkmusik), utan libmpv och pausad på samma spår. pkmusik ansluter igen
direkt och visar ingen felrad: "Spelaren svarar inte" står först när ett nytt försök inte går.

Protokollet (en rad per kommando, ett svar per kommando) står i `src/proto.h`: `play LISTA INDEX`,
`pause`, `resume`, `toggle`, `next`, `prev`, `seek SEK`, `stop`, `volume N`, `release`, `state` och
`subscribe` (tillståndet som JSON vid varje ändring, positionen högst en gång i sekunden).
Adresserna skickas till pkspelare men aldrig tillbaka, och loggas inte: fel loggas med spårets
namn.

Ett spår som inte går att öppna (filen saknas, strömmen svarar inte) hoppas över, och mpv går
vidare till nästa. Går ljudutgången inte att öppna (mpv:s ao-init, t.ex. när pulse håller
ljudkortet) faller alla spår likadant: då stannar pkspelare pausad på spåret, med "ljudet är
upptaget: …" i tillståndet, försöker igen efter 4 s (högst 3 gånger) och vid resume. pkmusik
visar felet så länge det står i tillståndet. `test_spelare` provar det med en falsk libmpv
(`tests/fake_mpv.c`, `build/fake/libmpv.so.2`) som felar i ao-init.

## Konfig

`~/.config/pekskal/musik.conf`, se `musik.conf.example`:

    jellyfin_url = http://server:8096
    jellyfin_user_id = <användarens id>
    jellyfin_token = <API-nyckel>
    music_dir = ~/Musik
    radio = Sveriges Radio P1|https://live1.sr.se/p1-mp3-192
    spelare_start = nej      # pkmusik startar aldrig pkspelare själv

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

Bara det som ändrats ritas om. pkmusik har ingen egen timer för tidslinjen: den ritas om när
pkspelare rapporterar, en gång i sekunden medan något spelar. I vila vaknar ingen av dem.

## Uppmätt på värden (x86_64, 800x840, 2026-12-16)

| | RSS |
|---|---|
| pkmusik i vila (Wayland, headless-servern) | ~14 MB |
| pkmusik under uppspelning (ingen libmpv i appen) | ~11–14 MB |
| pkspelare i vila (libmpv inte laddad) | ~2 MB |
| pkspelare under uppspelning (libmpv + ffmpeg laddade, WAV, ao=null) | ~54 MB |

## Tredjepartskod

`third_party/jsmn/`: jsmn (MIT), se `KÄLLA` och `LICENSE`.
