# pekskal

Ett minimalt pekskal för gamla phablets, först Lamina T701BR (Atom Z3735G, 890 MB RAM, i915,
DSI-1 800x1280 stående, Goodix-pekskärm). Idén (från nix4alle-grok, 2026-12-16): en enda process
som själv tar KMS och läser pekskärmen, ritar bokstaven i samma bildruta som trycket, och ligger
under 40 MB RSS med hem + tangentbord. Lomiri var för tungt.

## Mål för version 1

- En process, C (C11), inga trådar som inte behövs, inga hjälparprocesser.
- Tre ytor: bakgrund/hem, en app (en Wayland-klient), tangentbord. Byte = byt vilken yta som
  visas, ingen animering, ingen genomskinlighet, ingen oskärpa.
- Pekzoner i millimeter, en rektangellista för träff.
- RSS < 40 MB med hem + tangentbord synligt.
- Tryck → bokstav synlig i nästa page flip; skalet loggar input-händelsens tid och flip-tiden.

## Beroenden (bara dessa, utan att fråga)

- libdrm (KMS, dumb buffers, page flip). Ingen EGL/GL/gbm i version 1: rita i CPU i dumb buffers.
- Pekskärm via evdev direkt (`linux/input.h`, `/dev/input/event0`). Inte libinput.
- libwayland-server för den enda klienten (wl_shm, xdg_shell minimalt). Inte wlroots.
- freetype för text. Tangentbordskartan till klienten skickas som en statisk xkb-keymap-sträng;
  libxkbcommon behövs inte i skalet.
- Inget Qt, GTK, SDL, cairo eller pixman om det inte frågats om först (`q ask`).

## Bygga och testa

- `make` bygger på värden (Ubuntu 25.10, x86_64; binären körs på plattans Ubuntu 26.04 x86_64).
  Headers som finns på värden: libdrm-dev, libwayland-dev, libfreetype-dev. Saknas något: fråga,
  installera inte.
- `make test` kör värdtesterna. Allt som går ska kunna testas utan plattan: rendering till en
  minnesbuffert (dumpa PPM), träffytor, layout i mm, protokollkod mot en klient på värden.
- Värdens /dev/dri och /dev/input rörs aldrig av tester.

## Plattan

- Arbetare (sandlåda) når normalt inte plattan. Det gör orkestreraren: den kör på enheten.
- SSH-värd, användare och nyckel: se CLAUDE.local.md (checkas inte in).
  Wifi är tappigt; försök igen innan du dömer länken.
- LightDM/lomiri-system-compositor äger DRM-master på /dev/dri/card1. Stoppas med
  `sudo systemctl stop lightdm`, tillbaka med `sudo systemctl start lightdm`. Sudo kräver Peters
  lösenord. Använd inte /usr/local/sbin/back-to-lomiri.
- Bygg aldrig stort på plattan (890 MB RAM). Starta aldrig om från SSH.
- Rör aldrig mmcblk*boot0/boot1, SD-kortet (SL32G), sda på plattan (USB-stickan) eller någon
  blockenhet alls.
- Låser skalet skärmen: döda processen över SSH och starta lightdm.
- Kopiera aldrig plattans privata filer (lösenord, bilder, återställning) in i repot.

## Git

- Basgren `main`, publikt på github.com/peterhel/pekskal. Små, fokuserade commits: en sak per
  commit, bygger och testar grönt var för sig.
- Arbetare committar på sin gren och pushar aldrig. Orkestreraren granskar, slår ihop med
  `--no-ff` och pushar `main` direkt efter varje ihopslagning. q/-grenar pushas inte.
- Repot är publikt: inga IP-adresser, lösenord, nycklar eller sökvägar till privata mappar i
  commits. Sådant står i CLAUDE.local.md, som inte checkas in.
- Commit-identitet: `Peter <2047120+peterhel@users.noreply.github.com>` (satt i repots config).
