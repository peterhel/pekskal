# pkpush

UnifiedPush-distributören i pekskal: **en** process med **en** nätanslutning (en JSON-ström mot
[ntfy](https://ntfy.sh)) för alla appar, så att resten kan sova. Appar registrerar sig över en
lokal socket och får en endpoint-URL att ge sin server; när servern skickar till den kommer
meddelandet i strömmen, och pkpush lämnar det till appen, eller ber skalet väcka eller starta
appen och håller meddelandet tills den lyssnar.

## Bygga

    make          # ./pkpush
    make test     # värdtester; inget nät utanför 127.0.0.1

Kräver libcurl (dev-paketet). JSON-tolken (jsmn, `json.c`) lånas från `apps/musik`.

`test_pkpush` provar push.conf och token-filen (0600, loggas aldrig), registreringarna och
state-filen, ntfy-strömmens tolkning (`tests/fixtures/ntfy-stream.json`, matad hel, en byte i
taget och i bitar), protokollet över socketpairs med en falsk `wake`, `wake` mot ett falskt skal,
strömmen mot en falsk ntfy-server (en lokal TCP-server i en barnprocess: meddelande i två bitar,
återanslutning med `since=`, keepalive-tiden, HTTP 403, återhämtning) och hela `pkpush` mot samma
server (`--fd` med en socketpair, eftersom sandlådan inte låter testerna binda unix-socketar).

## Köra

Installera `pkpush` i `/usr/local/bin`, `pkpush.service` och `pkpush.socket` i
`/etc/systemd/system/`, sedan

    systemctl daemon-reload && systemctl enable --now pkpush.socket pkpush.service

Konfigurationen är appanvändarens `~/.config/pekskal/push.conf` (se `push.conf.example`):

    server = https://ntfy.example.org
    token_file = ~/.config/pekskal/ntfy.token   # valfri; chmod 600, en rad
    keepalive = 110                             # s utan något från servern: koppla upp igen
    wake_sock = /run/pekskal-wake.sock          # skalets väckningssocket ("" = väck inte)

Registreringarna (APPID → ämne) och id:t på det senaste meddelandet sparas i
`~/.local/state/pkpush.json` (0600: den som känner ett ämne kan skicka till appen).

Utan systemd: `pkpush --socket SÖKVÄG` (standard `$XDG_RUNTIME_DIR/pkpush`).

## Protokollet

AF_UNIX `SOCK_SEQPACKET` på `/run/pkpush.sock`, ett kommando per paket, ett svar per paket som
börjar med `ok` eller `fel`:

| kommando | svar |
|---|---|
| `register APPID` | `ok https://SERVER/upXXXXXXXXXXXXXX?up=1` (samma igen för en registrerad app) |
| `unregister APPID` | `ok`; det som väntade slängs |
| `list` | `ok N`, sedan en rad per app: `APPID<tab>ENDPOINT` |
| `listen APPID` | `ok`, sedan ett paket per meddelande: `push PRIO\n` och meddelandets byte |
| `status` | `ok ström=ansluten\|ansluter\|väntar\|av appar=N köade=N` |

APPID är 1-63 tecken `A-Z a-z 0-9 . _ -`, samma som `|push=APPID` i skalets applista. Ett binärt
meddelande (ntfy skickar det base64-kodat) avkodas: appen får exakt de byte som skickades. Prova
för hand:

    socat - UNIX-CONNECT:/run/pkpush.sock,type=5    # register org.example.chatt
    curl -d hej https://SERVER/upXXXXXXXXXXXXXX?up=1

## Strömmen

`GET SERVER/ÄMNE1,ÄMNE2,…/json?since=…` med alla registrerade ämnen i en enda HTTP-förbindelse
(libcurl, i pkpush:s enda loop; TCP keepalive på). Medan den är uppe finns ingen timer utom
keepalive-tiden: ntfy skickar en keepalive-rad var 45 s, och har inget kommit på `keepalive`
sekunder kopplas den ned och upp igen. Går den ned: nytt försök efter 1, 2, 4 … högst 60 s;
`open` från servern nollställer. `since=` är id:t på det senaste meddelandet (eller tiden då
pkpush startade), så inget som kom medan strömmen var nere går förlorat (ntfy:s cache, 12 h som
standard). Ändras ämnena (register, unregister) kopplas den upp igen direkt. Inga ämnen, eller
ingen server: ingen anslutning alls.

Efter viloläge (s2idle) står poll:s tid stilla och förbindelsen är troligen död; pkpush märker
resume (en `timerfd` med `TFD_TIMER_CANCEL_ON_SET`, och skillnaden mellan `CLOCK_BOOTTIME` och
`CLOCK_MONOTONIC`) och kopplar upp igen direkt, med `since=`.

## Leverans och väckning

Ett meddelande på en apps ämne går till dess lyssnare (`listen`). Lyssnar ingen köas det (högst
64, högst 10 min). I båda fallen får skalet `wake APPID` (`wake APPID hög` vid ntfy-prioritet 4-5)
på väckningssocketen: skalet tinar appen (en fryst app läser inte sin socket), tänder skärmen vid
hög prioritet och startar appen i bakgrunden om den inte kör (se `wake.h` och `ctl.h` i skalet).
Appen ansluter, skickar `listen APPID` och får det som väntat.

Väckningssocketen är skalets (`/run/pekskal-wake.sock`, `pekskal --wake-sock`), ägd av
appanvändaren, 0600, och tar bara `wake`: pkpush kör som phablet och når inte skalets
kontrollsocket i `/run/pekskal` (root, 0700).

## Väcka plattan ur s2idle

En nätanslutning väcker inte plattan av sig själv: i s2idle tar ingen emot paketen förrän något
annat väcker CPU:n. Två vägar:

1. **WoWLAN**: wifikortet väcker på ett paket. Kräver stöd i drivrutinen (`iw phy PHY info` visar
   `WoWLAN support`) och att kortets avbrott är en wakeup-källa. För ntfy räcker inte
   `magic-packet` eller `disconnect`; det som behövs är väckning på ett paket på TCP-förbindelsen
   (`tcp`, nästan bara iwlwifi) eller på vilket paket som helst (`any`). Bay Trail-plattor av den
   här sorten har oftast RTL8723BS på SDIO (`r8723bs`, staging), som inte har WoWLAN i nl80211.
2. **Korta suspend-cykler**: RTC-larm om N minuter, s2idle; vid larmet: skärmen förblir av, wifi
   kopplar upp igen, pkpush märker resume och hämtar det som kommit (`since=`) och skalet väcker
   apparna; sedan s2idle igen. Fördröjningen blir högst N minuter.

Inget av dem är gjort än. Med skalets viloläge betyder det: med skärmen av men plattan vaken
(musik spelar, eller de första två minuterna) kommer push fram direkt och den frysta appen tinas;
när plattan sovit i s2idle kommer meddelandena först när den väcks av något annat (strömknappen),
och då inom några sekunder (resume märks, `since=`).

`tools/wake-probe.sh` körs på plattan och svarar på vilken som går: drivrutin, WoWLAN-stöd,
wakeup-källor, RTC-larmet (`sh tools/wake-probe.sh`), slår på WoWLAN (`--wowlan`), eller mäter
cykler (`--rtc SEK N`: tiden i viloläge, batteriets spänning/laddning före och efter, och hur
länge wifi tar på sig att få en adress igen). Suspend-cykeln hör till skalets viloläge (det som
bestämmer när plattan sover); pkpush:s del är att koppla upp direkt efter resume.
