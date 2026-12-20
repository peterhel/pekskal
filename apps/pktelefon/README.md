# pktelefon

Telefonen för pekskal, i stället för Linphone (en skrivbordsapp: 171 MB och 87 % CPU på
plattan). SIP sköts av **baresip**, en egen process; pktelefon är en Wayland-klient (wl_shm,
xdg_shell, wl_touch) som ritar i CPU med skalets fb- och font-kod och styr baresip över dess
ctrl_tcp. I vila vaknar ingen av dem: pktelefon pollar Wayland och baresip-socketen, och timrarna
för ringsignal och samtalstid går bara medan det ringer eller pågår ett samtal.

## Bygga

    make          # ./pktelefon
    make test     # värdtester; ingen baresip, inget ljudkort, ingen mixer

Kräver dev-paketen för freetype2, wayland-client och alsa (libasound, bara för ringsignalen),
samt wayland-scanner. JSON-koden (jsmn) och fingergesten lånas från `apps/musik`, ritningen och
mixern (volymen) från skalets `src/`. Testerna bygger också skalets Wayland-server (libdrm,
wayland-server):

- `test_telefon`: netstrings, baresips meddelanden och kommandon, listcalls-svaret, samtalets
  tillstånd (in, ut, avvisat, avbrutet, förbindelsen bruten, ett samtal som redan finns), vyernas
  träffytor i mm och ringsignalens mönster. Vyerna dumpas som `build/vy_*.ppm`.
- `test_ctrl`: förbindelsen mot en falsk ctrl_tcp-server (testet, TCP på 127.0.0.1): reginfo och
  listcalls vid anslutning, meddelanden i bitar, kommandon ut, avbrott och ny anslutning, trasig
  netstring, och startskriptet (körs en gång, sedan ansluter appen tätt utan att visa ett avbrott;
  högst var 5:e sekund).
- `test_wl_telefon`: pktelefon mot skalet headless och en falsk baresip: knappsats → dial,
  samtalsvyn med tid, mute, DTMF och hangup, ett inkommande samtal medan appen är dold (appen ber
  skalet visa den via xdg_activation, ringsignalen på och av), Svara → accept, Avvisa → hangup,
  ett samtal som redan ringer när appen ansluter (listcalls → Svara/Avvisa; accept med id när
  baresip har två), ingen bild och ingen CPU i vila, och statusraden när baresip försvinner.

## Köra

I applistan, med `|väck` så att ett inkommande samtal visar appen och tänder skärmen, `|bakgrund`
och `|vaken` som för Linphone:

    Telefon|/väg/till/pktelefon|bakgrund|vaken|väck

    pktelefon [--font TTF] [--host 127.0.0.1] [--port 4444]
              [--start SKRIPT] [--ring ALSA-ENHET | none] [--card-id rt5640] [--master ELEMENT]
    pktelefon --headless [--dump FIL.ppm] [--view knappsats|samtal|dtmf|inkommande]

Svarar ingen på ctrl_tcp kör pktelefon startskriptet: `--start`, annars `$PKTELEFON_START`,
annars `~/.baresip/start.sh` (`""` = kör inget). Skriptet startar baresip i bakgrunden om den inte
redan kör; pktelefon kör det högst var 5:e sekund, i en egen session, så att baresip lever vidare
när appen stängs eller skalet dödar appens processgrupp. Tills baresip svarar står "Ansluter till
baresip…" på statusraden, efter 5 s utan svar "baresip svarar inte"; appen fortsätter försöka (var
2:a sekund). Bryts förbindelsen under ett samtal försvinner samtalet ur appen.

Kontot hanteras inte i appen: det står i `~/.baresip/accounts`. baresip behöver `ctrl_tcp`
(`module ctrl_tcp.so`, `ctrl_tcp_listen 127.0.0.1:4444` i `~/.baresip/config`). Registreringen
frågas med `reginfo` vid varje anslutning och följs sedan via REGISTER_OK/REGISTER_FAIL:
statusraden säger "Registrerad" eller "Inte registrerad".

Ringsignalen (1 s ton, 800/1000 Hz, 2 s tyst) spelas till ALSA `default` (`--ring`) medan ett
samtal kommer in; PCM:en öppnas när det börjar ringa och stängs när det slutar, så att baresip har
ljudkortet under samtalet. Volym −/+ (10 %) ändrar skalets Master på kortet `--card-id` (samma
element som skalets volymknappar; `""` = ingen volym, knapparna gråa).

## Vyer

- **Knappsats**: statusraden (registrering), nummerfältet med Radera, 3x4 tangenter, Ring (grön).
  Numret står kvar efter ett samtal, med en rad om hur det slutade.
- **Samtal**: numret (och namnet om baresip vet det), "Ringer upp…", "Det ringer…" eller tiden,
  Mikrofon av, Knappsats, Volym −, Volym +, Lägg på (röd). Statusraden visar högtalarens volym och
  "Mikrofon av". Knappsatsen skickar DTMF (`sndcode`), visar de skickade tecknen, och döljs med Dölj.
- **Inkommande**: hela ytan, namn och nummer, Avvisa (röd) och Svara (grön). Svara tystar
  ringsignalen direkt.

Startar appen (eller ansluter den igen) medan baresip redan har ett samtal, till exempel när det
ringde med skärmen av och Telefon öppnades först efteråt, visas det direkt: frågan `listcalls` vid
varje anslutning ger samtalen, och appen visar ett pågående (med tiden från baresip) före ett
utgående före ett inkommande (Svara/Avvisa, ringsignalen på); bland lika det baresip markerat med
`>`.

Ett samtal i taget: ett andra inkommande under ett samtal visas inte (baresip håller det). När
samtalet slutar frågar appen `listcalls` igen och visar det som väntar.

## Protokollet

ctrl_tcp (baresip 1.1.0 på plattan): netstrings `LÄNGD:JSON,` åt båda hållen på 127.0.0.1:4444.

    → {"command":"dial","params":"NUMMER","token":"dial"}
    ← {"response":true,"ok":true,"data":"…","token":"dial"}
    ← {"event":true,"class":"call","type":"CALL_INCOMING","id":"…","peeruri":"sip:…","peerdisplayname":"…","param":"…"}

Kommandon: `dial NUMMER`, `accept`, `hangup`, `mute` (växlar mikrofonen; svaret "Call muted" /
"Call un-muted" rättar det appen visar), `sndcode TECKEN`, `reginfo` och `listcalls`. Har baresip
fler samtal än det appen visar får `accept` och `hangup` samtalets id som params, annars inga.
listcalls-svaret (baresip 1.1.0):

    \n--- Active calls (1) ---\n> [line 1, id 2371b1e0-…]  0:00:00   INCOMING             sip:1000@…\n\n

Radbrytningarna blir mellanslag i JSON-tolkningen; varje samtal letas upp på `[line `, och efter
`]` kommer tiden, tillståndet (INCOMING, OUTGOING, RINGING, EARLY, ESTABLISHED) och adressen. Händelser: CALL_INCOMING,
CALL_OUTGOING, CALL_RINGING, CALL_PROGRESS, CALL_ANSWERED, CALL_ESTABLISHED, CALL_CLOSED (param =
orsaken, visas efter samtalet), REGISTER_OK, REGISTER_FAIL. Se `src/ctrl.h`.
