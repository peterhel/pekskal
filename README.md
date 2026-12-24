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

    make          # ./pekskal och ./pkctl
    make test     # värdtester, rör aldrig /dev/dri eller /dev/input

Kräver libdrm, freetype2 och libwayland-server (dev-paketen) samt wayland-scanner.

## Köra

Stoppa det som äger skärmen (t.ex. `systemctl stop lightdm`) och kör som root:

    ./pekskal [--card /dev/dri/card1] [--input /dev/input/event0] [--mm BxH]
              [--apps FIL] [--app foot] [--app-user phablet] [--repaint-ms auto] [--log FIL]
              [--card-id rt5640] [--master ELEMENT] [--keys DEV] [--jack DEV] [--verbose] [--nice -10]
              [--ctl /run/pekskal/ctl] [--wake-sock /run/pekskal-wake.sock] [--power DEV] [--cgroup KATALOG]
              [--sleep-governor powersave] [--suspend-s 120] [--no-inhibit]

Hemmet är en dashboard under textraden, uppifrån och ned: **Spelas just nu** (apparna som kör,
en rad med större rutor, 20 mm), **Senast använda** (de senast visade som inte kör, högst en rad
och fem), och sedan en rubrik och ett rutnät (16 mm) per kategori ur `|kat=` i listan, i den
ordning kategorierna först förekommer; appar utan `kat=` hamnar sist under **Övrigt**. En tom
sektion syns inte. Ryms inte allt rullar hemmet med fingret (rör det sig mer än 3 mm är det en
rullning och inget tryck, ingen tröghet); ett tryck markerar då rutan direkt och startar appen när
fingret lyfts. Ryms allt verkar trycket direkt som förut. Rullningen flyttar bildens pixlar och
ritar bara remsan som blir synlig; textraden ritas inte om. Tangentbordet syns bara under en
stående app: på hemmet skrev det bara i textraden, och utan det får dashboarden ytan ned till
skärmens kant (på plattan 160 mm i stället för 120). Senast-listan sparas i
`/var/lib/pekskal/senast` (ett namn per rad, skriven till en ny fil och flyttad på plats), högst
var 30:e sekund och när skalet avslutas, och läses vid start. Listan läses från `/etc/pekskal/apps.conf` och sedan `--app-user`s `~/.config/pekskal/apps.conf` (samma
namn ersätts, nya läggs sist), eller bara från `--apps FIL`. `--app KOMMANDO` är en lista med en
rad. Ingen lista: en ruta `Terminal|foot`. En app per rad:

    # Namn|kommando[|#rrggbb][|landscape|stående][|ljud][|mus[=styr[:F]|=drag|=höjd|=MM]][|bakgrund][|vaken][|väck][|utantgb][|autostart][|länk][|tyst][|skala=N][|icon=VÄRDE][|kat=TEXT][|push=APPID]
    Terminal|foot|icon=foot
    Webb|/home/phablet/webb/pkwebb.sh %u|länk|#3366cc|icon=/opt/ikoner/webb.png
    Spel|android-translation-layer spel.apk|landscape
    Retro|retroarch|landscape|ljud|skala=2
    Chatt|chatt|push=org.example.chatt
    Telefon|pktelefon|bakgrund|vaken|väck|autostart
    Karta|campeur|utantgb

`länk` gör appen till den som öppnar länkar (den första med flaggan), se *Länkar* nedan. `%u` i
kommandot blir länken; utan `%u` läggs den sist, och ett vanligt tryck på rutan tar bort `%u`.

`autostart` startar appen dold direkt när skalet startat (eller när flaggan läggs till medan det
kör), utan laddare och utan att visa den; ett tryck på rutan visar den redan startade appen. Går den
(dör, eller stängs med ×) startas den dold igen, högst en gång var 30:e s räknat från förra starten.
Telefonen behöver det: den måste köra för att ett inkommande samtal ska visas (den ber om att visas
med `xdg_activation`, därav `väck`). En app med `autostart` räknas som körande för `vaken`, och
fryses när skärmen släcks som andra appar om den inte också har `bakgrund`.

`push=APPID` är appens id hos pkpush (`apps/pkpush`): ett push-meddelande till appen väcker den
(`wake APPID`), eller startar den om den inte kör.

`tyst` stänger av notiserna överst för appen; rutans räknare gäller ändå (se *Notiser* nedan).

`skala=N` (2, 3 eller 4) ger appen en N gånger mindre appyta: configure och `wl_output` säger
640x400 för en liggande app med `skala=2`. Skalet skalar upp bilden N gånger med närmaste granne
(i helskärm i samma pass som vridningen), och pek kommer i appens koordinater, delade med N. För
spel som ändå ritar få bildpunkter (RetroArch): bufferten som kopieras vid varje bild blir N² gånger
mindre. Går appytan inte jämnt upp (1280/3) blir det svart i kanten. Ändras flaggan gäller det
direkt.

En app som kör men inte visas kan be att få visas med `xdg_activation_v1` (Linphone gör det när
ett samtal kommer). Skalet visar den om tokenen är giltig, alltså utdelad till den app som då
visades, med skärmen på, för högst 10 s sedan och inte använd förut (en app lämnar över till en
annan). En dold app som ber om sin egen token får ingen giltig, och visas bara om den har `|väck`
i listan. Är skärmen av tänds den först, som efter ett kort tryck på strömknappen. Varje försök
står i loggen.

En app som skalet startar får en egen startnyckel i miljön, `XDG_ACTIVATION_TOKEN` och
`DESKTOP_STARTUP_ID` (GTK 4 och GTK 3 läser var sin), så att den inte står som 'vill visas utan
giltig token' när den visar sitt första fönster. Nyckeln gäller en gång, bara för den appens
klient och i 60 s. Med den visas appen när fönstret kommer om den fortfarande är vald; har man gått
Hem under starten, eller startades den i bakgrunden (`wake`), visas den inte (utom med `|väck`).

Listan läses om medan skalet kör när någon av filerna skrivs, byts ut (rename) eller tas bort
(inotify på katalogerna, 300 ms efter den senaste ändringen; en katalog som inte fanns vid start
bevakas inte). Nya appar får rutor och borttagna försvinner. En app som kör står kvar på sin ruta:
finns den kvar i listan gäller ändrade flaggor och ikon direkt och ett ändrat kommando vid nästa
start; är den borttagen blir den okänd (startas inte igen) tills den stängts, och då försvinner
rutan. `--app` läses aldrig om.

Felaktiga rader hoppas över med en rad på stderr. Ett tryck på rutan startar appen som
`--app-user` via `WAYLAND_SOCKET`, eller visar den om den redan kör (rutan har då en liten
markering). En app visas från skärmens överkant ned till tangentbordet, över textraden; batteri,
volym och labbläge syns bara på hemmet. Windows-knappen tar fram raden `< Hem  Esc  Meny  Tgb  namn  ×`
överst (se nedan); `×` stänger appen: `xdg_toplevel.close`, efter 3 s SIGTERM och efter 2 s till
SIGKILL. En app utan klient (eller med en som inte svarar, nedan) får SIGTERM direkt och SIGKILL
efter 3 s. Ett nytt tryck på rutan innan dess visar appen igen och avbryter stängningen (en
'spara ändringar?'-dialog), men inte en visning från samma tryck som `×`, och inte efter SIGTERM.

Dör appens första process medan dess fönster finns och något annat i processgruppen lever (NeoChat
kraschade och push-tjänsten den startat hade ärvt dess Wayland-socket), får klienten en
`xdg_wm_base.ping`. Medan svaret dröjer visar rutan laddaren, inte den gamla bilden. Utan svar på
2 s kopplas klienten bort, och laddaren visar `NAMN svarar inte` tills Hem eller `×`, som stänger
hela gruppen. Samma fel visar rutan när första processen är död och ingen klient finns.

Medan appen startar (Toca tar runt 100 s, ScummVM några sekunder) visas skalets laddare direkt,
i samma bild som trycket och i appens läge: stående från raden överst till skärmens nederkant,
liggande över hela skärmen. Den har appens ikon (eller bokstaven), namnet, pk-loggan med en ring
av punkter som går runt (8 bilder/s, bara de två punkter som ändras ritas) och ett diskret
`pekskal` nederst. Stående syns textraden `< Hem  namn  ×` ovanför (Windows-knappen går då Hem
direkt), liggande tar Windows-knappen fram raden. De fungerar som för en app: Hem döljer laddaren (appen startar vidare men visas inte av sig själv), `×` avbryter starten
med SIGTERM och sedan SIGKILL. Ett nytt tryck på rutan, eller `pkctl show`, visar laddaren igen
och startar inget. Appen lever så länge någon process i dess processgrupp lever, inte bara den
första: avslutas `sh` eller en startare medan det den startat lever kvar och ännu inte anslutit,
står appen kvar som startande och ett tryck startar ingen andra process. `×` och SIGTERM/SIGKILL
når hela gruppen, och en klient från gruppen som ansluter via socketen blir appens (ingen egen ruta).
Har appen redan en klient (RetroArch öppnar en ny anslutning för spelet innan menyns är stängd) blir
den nya appens när den mappar ett fönster: den visas i appens ställe med appens flaggor (`landscape`,
`mus`), och den gamla får finnas kvar tills den går. Går den visade klienten innan den nya mappat
visas den nya när den mappar. Ingen `cage` behövs runt RetroArch. En process som lämnat gruppen (`setsid`) räknas inte. Laddaren står kvar så länge appen lever och ersätts när den visar sin första
bild. Dör den innan dess står `Kunde inte starta NAMN` i 3 s, sedan Hem. Bilden finns bara medan
laddaren syns (4 MB). Dolda appar får inga bilder
kopierade och frame-callbacks en gång per sekund. En klient som ansluter via socketen blir en
egen app som heter som sin titel (`xdg_toplevel.set_title`); utan titel som appen i listan vars
namn eller program är dess `app_id`, annars som sitt `app_id`, och utan båda 'okänd'. Rutan och
raden överst följer med när titeln ändras. Avkartar den visade appen sitt fönster står den kvar (svart) i 1 s: gör
den bara om fönstret (ScummVM, ny toplevel) visas den vidare, annars går skalet Hem. Går
klienten går skalet Hem direkt.

`|icon=VÄRDE` ger rutan en ikon i stället för bokstaven: en absolut sökväg till en PNG, eller ett
namn som slås upp i `/usr/share/icons/hicolor/{256x256,…,48x48}/apps/NAMN.png` (största först)
och sist `/usr/share/pixmaps/NAMN.png`. Bilden skalas en gång vid start till rutan (areafilter),
blandas mot rutans färg och får rundade hörn; bara den skalade bilden (ca 70 kB) sparas. SVG stöds
inte. En ikon som saknas, är trasig, större än 4 MB eller över 4096 px ger en rad på stderr och
rutan får bokstaven. PNG-avkodningen är `third_party/stb_image.h` (v2.34, public domain/MIT).

Skärmen följer plattan. Skalet läser accelerometern direkt ur IIO (`--accel`, standard
`/sys/bus/iio/devices`, `""` = ingen; sensorfwd behövs inte), rättar värdena med
`in_accel_mount_matrix` och byter läge först när plattan lutar 35° bortom gränsen (45°) och
ligger stilla så i 500 ms; nästan plant räknas inte. Sensorn läses högst 4 gånger i sekunden och
bara med skärmen på och rotationen på auto; `in_accel_sampling_frequency` sätts till det lägsta
som räcker och återställs när skalet avslutas. Hela bilden vrids i CPU när den kopieras till
panelen (bara det skadade): hemmet, raden, laddaren, notiser, volymlisten, strömmenyn och
tangentbordet läggs ut för den vridna skärmen, och pek vrids tillbaka. Hemmet liggande har fler
kolumner. En app utan krav följer plattan: den får configure och `wl_output` i appytans nya
storlek (liggande 1280 x 800 minus tangentbordet, som ligger längs nederkanten).

`|landscape` gör appen liggande i helskärm: medan den visas täcker appytan hela skärmen (ingen
textrad, inget tangentbord) och appen får configure med bredd > höjd, på plattan 1280 x 800. Den
vänds efter hur plattan hålls liggande; står plattan visas den i det senaste liggande läget (från
start bilden vriden 90° medurs, plattan vriden moturs). `|stående` håller appen stående på samma
sätt. Läget väljs i listan, inte av appen: en Android-app med `screenOrientation="landscape"` eller
`userLandscape` får raden när den läggs in (ATL behöver inget eget protokoll, den ritar bara i den
storlek configure ger).

Rotationslåset: `Rotation: auto/låst` i strömmenyn låser skärmen i det läge den har (sensorn läses
inte), eller släpper den; `pkctl rotate 0|90|180|270` låser i ett visst läge och `pkctl rotate
auto` släpper. Låset sparas i `/var/lib/pekskal/rotation` (`auto` eller graderna).

Vägen tillbaka är Windows-knappen. Medan en app visas tar den fram raden `< Hem  Esc  Meny  Tgb  namn  ×`
överst på skärmen i dess vridning. Tryck på raden går aldrig till appen. Raden göms efter 4 s;
ett tryck på Esc, Meny eller Tgb räknar om tiden. `< Hem` och `×` gör som i textraden, `Esc` skickar Esc
och `Meny` Ctrl+F5 till appen (ScummVM: hoppa över intro, menyn). `Tgb` tar fram tangentbordet i en
liggande app (ScummVM:s spara-dialog), längst ned över appen utan att appytan ändras, och gömmer det
igen; det göms också vid Hem och appbyte. I en stående app döljer `Tgb` tangentbordet (t.ex. i
webbläsaren) och appen får hela höjden ned till skärmens nederkant (ny storlek och configure);
`Tgb` igen visar det och ger samma yta som förut. Läget hör till appen och står kvar när man byter
app och går tillbaka. En start börjar med tangentbordet synligt, eller dolt med `|utantgb` i
listan (Campeur, kartan).

Appar som talar `zwp_text_input_v3` (GTK4 och WebKitGTK, alltså pkwebb, Qt, foot) styr
tangentbordet själva: när appen skapar sitt textfält döljs tangentbordet, när ett textfält får
fokus (enable) visas det och när det tappar fokus (disable) döljs det igen, stående som med `Tgb`
(appytan byter storlek) och liggande över appens nederkant. `Tgb` gäller tills nästa enable eller
disable, och `|utantgb` spelar bara roll för appar utan textfält. Ett fält för siffror, tal,
telefonnummer eller pin öppnar tangentbordet i 123-läget, andra i bokstäver. Tangenttrycken går
som förut via `wl_keyboard`; skalet skickar ingen text över protokollet. Ett andra tryck på
Windows-knappen medan raden syns går Hem. På hemmet gör den inget. Själva tangenten går aldrig till appen. Skalet tar den från pekskärmens ström (Goodix
annonserar KEY_LEFTMETA som hemknapp) och från den första andra enheten med KEY_LEFTMETA som inte
är pekskärmen, volymknapparna eller strömknappen (på plattan `gpio-keys`); den enheten tas med
EVIOCGRAB. Skärmen av: knappen gör inget.

`|ljud` är för appar som spelar ljud själva (Waydroid, ScummVM): när en sådan startas (inte när
en som redan kör visas igen) skickar skalet `release` till pkspelare på `/run/pkspelare.sock`.
pkspelare sparar spåret och positionen pausat och avslutar sig, så att ljudkortet och libmpv med
ffmpeg (~54 MB) går tillbaka; se `apps/musik/README.md`. Skalet väntar inte på svar, och finns
ingen pkspelare blir det en rad på stderr.

Sätet har `wl_pointer` för toolkits som kräver den. En app utan `wl_touch` men med `wl_pointer`
får ett finger i taget som vänster musknapp: enter, knapp ned, motion, knapp upp, leave.

`|mus` är för appar som vill ha en mus (ScummVM): sätet annonserar då ingen `wl_touch` till appen,
och fingret blir pekaren, så att man kan peka på saker utan att klicka (läsa namn i peka-och-klicka-
spel):

- svep med ett finger flyttar bara pekaren (ingen knapp), och pekaren står kvar där när fingret
  lyfts; ett svep klickar inte;
- ett kort tryck (under 450 ms, darrar mindre än 5 mm, räknat i mm från panelens storlek) är ett
  vänsterklick där pekaren är. Ett riktigt finger på Goodix-skärmen darrar och ligger kvar längre
  än man tror; med de gamla 300 ms och 3 mm blev många tryck i ScummVM bara en hover;
- ett kort svep (släppt inom 450 ms) som står still (inom 5 mm) de sista 150 ms före lyftet är
  också ett klick, där fingret står: fingret som glider lite när det sätts ned ska inte äta klicket;
- ett tryck som ligger still i 500 ms är ett högerklick (direkt, medan fingret ligger kvar);
- två fingrar: ett tryck är ett högerklick (när det första fingret lyfts), ett svep ett drag med
  vänster knapp nere, med pekaren efter det första fingret, tills ett av dem lyfts.

`|mus=höjd` (10 mm) eller `|mus=MM` (0–40) lägger pekaren så många mm ovanför fingret, så att
fingret inte skymmer det man pekar på; ett tryck klickar där pekaren är. `|mus=drag` är det gamla
läget: ett kort tryck är ett vänsterklick där fingret gick ned, 500 ms ett högerklick och ett
finger som rör sig 3 mm ett drag med vänster knapp nere, med enter och leave runt varje tryck.

`|mus=styr` är ett styrplatteläge, tänkt för spelen: pekaren hoppar aldrig till fingret.

- den står där den stod (mitt i appen första gången, kvar när appen döljs och visas igen) och
  hålls inom appytan;
- ett svep flyttar den relativt: fingrets förflyttning gånger en faktor (`|mus=styr:1.5`, 0.1–5.0,
  1 utan), och gånger 1 + fart/200 mm/s, högst dubbelt, så att ett långsamt svep är exakt och ett
  snabbt tar pekaren över skärmen;
- ett tryck (under 450 ms, inom 5 mm) är ett vänsterklick där pekaren stod när fingret gick ned;
  darret under trycket flyttar inte klicket. Ett svep klickar aldrig, inte heller ett som står
  still på slutet;
- långt tryck (500 ms) och tryck med två fingrar är högerklick där pekaren står; svep med två
  fingrar är ett drag med vänster knapp nere, där pekaren flyttas relativt efter det första
  fingret.
Ändras flaggan i listan gäller det direkt, även för en app som kör. Appar utan `|mus` påverkas
inte.

Ett klick i alla lägena är tidsstyrt (en timer i loopen, ingenting väntar): motion till pekarens
läge, knappen ned en bildruta (16 ms) senare och upp 100 ms efter det, var och en med sin
`wl_pointer.frame`. Beneath a Steel Skys kontrollpanel (Save, Restore, effekter) läser knappens
tillstånd en gång per bildruta, inte händelsekön; ned och upp i samma ögonblick syntes aldrig
där, och hela menyn var död fast klick i själva spelet gick fram. Under klicket står pekaren
still hos appen (den hämtar ikapp efteråt), leave efter ett tryck i `|mus=drag` väntar tills
knappen är uppe, och går ett nytt finger ned (eller appen döljs) görs klicket klart direkt.

Med `--verbose` skriver skalet en rad per gest i musläget på stderr: tid från ned till upp, var
fingret slutade och längst bort det var (mm från där det gick ned), hur länge det stod still och
beslutet, t.ex. `mus hover: 240 ms, 8.3 mm (längst 8.3 mm), still 160 ms: svep, still sedan:
klick` eller `mus hover: 475 ms, 0.0 mm (längst 0.0 mm), still 475 ms: för långt för klick`.
I styrplatteläget står `mus styr` och ingen stillatid, t.ex. `mus styr: 400 ms, 3.9 mm (längst
3.9 mm): klick`.

GPU-renderade appar (EGL/Mesa) får `zwp_linux_dmabuf_v1` version 4 med kortets renderingsnod som
main_device: bara XRGB8888, ARGB8888, XBGR8888 och ABGR8888 med modifier LINEAR. Ingen scanout:
skalet mappar bufferten och kopierar det skadade till appens bild, som för wl_shm, omgivet av
`DMA_BUF_IOCTL_SYNC`. `--verbose` loggar kopieringstiden (snitt och längsta) per 100 bilder.
Kopian läser bufferten rad för rad i ordning (med SSE4.1 `movntdqa` när processorn har det), och
vridningen till panelen läser sedan ur appens bild i vanligt minne. Att vrida direkt ur GPU-bufferten
(kolumnvis) testades och gav på plattan 16,6 ms per målning i stället för 8–9 ms.

Fyller appens fönster appytan ensamt (ingen underyta, samma storlek, som en app i helskärm) visas
dess bild direkt och kopieras inte en gång till till appytan; vridningen görs i samma steg som
målningen, med SSE2. `make bench` kör `build/bench_scanout`: en liggande app 1280x800 (dmabuf) i
helskärm, och skalets tid per bild för commit och målning. Bilden är kall som standard (tömd ur
cachen, som efter GPU:n), `varm` som fjärde argument låter den ligga kvar, och ett femte argument N
kör appen med `skala=N`. Raden `repaint-fönster` är fönstret skalet skulle välja av de uppmätta
målningarna. Utan sjätte argument rör den inga enheter och kan köras på plattan; värden (stor cache,
bra förhämtning) visar inte skillnaden. Med ett DRM-kort som sjätte argument
(`build/bench_scanout 600 1 0 kall 2 /dev/dri/card1`) målar den i två riktiga dumb buffers i stället
för i vanligt minne, alltså write-combined som skalets backbuffert. Dumb buffers kräver inte
DRM-master: lightdm får vara kvar, bänken flippar inte till skärmen. På värden går WC inte att få
utan /dev/dri, som tester och bänk inte rör där.

`wp_viewporter` (version 1) finns: en klient får skicka en mindre buffert än ytan (`set_destination`
= ytans storlek, `set_source` för en del av bufferten, avrundad till hela bildpunkter). Bilden
skalas med närmaste granne när den ritas; i helskärm direkt i vridningen, 2x, 3x och 4x med SSE2. `wl_surface.damage` på en yta med
viewport skadar hela bufferten, `damage_buffer` bara det skadade. `wp_fractional_scale_v1` annonseras
inte. `skala=N` ovan gör samma sak för appar som inte använder viewporter.

På värden (`build/bench_scanout 600 1 0 kall N`, 2026-12-21): utan skala commit 0,28 ms och målning
0,20 ms per bild; med `skala=2` (640x400) commit 0,07 ms och målning 0,27 ms. På plattan var det
1280x800 med RetroArch 7,5 ms kopia och 7,6 ms målning (30,7 bilder/s, 77 av 100 missade vblank);
med `skala=2` väntas kopian bli ungefär en fjärdedel (~2 ms) och målningen ungefär densamma (den
skriver lika många bildpunkter), och med det anpassade fönstret (8–9 ms) hinner målningen till sin
vblank. Mätt på plattan (RetroArch NES, `skala=2`): kopian 1,7 ms, men målningen 8,6 ms i snitt och
15,7 ms som längst, fönstret 10,8 ms, 44,7 bilder/s och 34 av 100 missade vblank.

Målningen är då flaskhalsen, och det är backbufferten som kostar: en dumb buffer på i915 är
write-combined. Där kostar varje läsning en tur till minnet, och skrivningar töms i hela 64-byte
linjer bara när de kommer i ordning; skrivningar som hoppar mellan rader eller lämnar halva linjer
töms i små bitar. Den uppskalade vridningen skriver därför dst rad för rad i panelens ordning: varje
panelrad byggs först i en kachad rad (3,2 kB, i L1) och strömmas sedan ut med `movntdq` i hela
16-byte block i följd, och `sfence` sist. Vridningen sker i läsningen: en panelrad är en kolumn i den
lilla, kachade appbilden (640x400, 1 MB), och vid skala k är k panelrader lika, så raden byggs en gång
och strömmas k gånger. Ingenting läses ur backbufferten. Förut skalades rutor om 64 x 64 upp i L1 och
vreds 4 x 4 åt gången, vilket skrev 16 byte i fyra rader i taget. Att måla allt i en kachad
mellanbuffert och sedan kopiera den sekventiellt ger samma skrivmönster men kostar 4 MB till
(målet är under 40 MB) och ett pass till genom minnet; en rad räcker.

På värden är målningen densamma som förut, 0,24–0,27 ms (kachat minne, där WC inte finns). På
plattan väntas den gå från 8,6 ms till ungefär vad 4 MB i följd till WC-minne kostar, uppskattat
2–4 ms, och då 60 bilder/s med `skala=2`; inte mätt än. Mät med bänken och kortet ovan.

Profilerat på plattan (perf, 2026-12-21): schedutil klockar ner skalets korta målningsskurar, så
samma blit tog 9–10 ms i stället för 5,5 ms. Skalets tråd får därför `uclamp_min` 1024 (full
frekvens när den kör; `sched_setattr`, kräver `CONFIG_UCLAMP_TASK`), satt för hand gav det 5,5–5,7 ms
och lägre CPU (~36 % i stället för ~46 %). Med skärmen av sätts den till 0 så att vilan inte kostar
batteri, och apparna det startar får 0 (ärvs inte). Går det inte loggas felet en gång och skalet går
ändå. Bänken sätter den som skalet; ett sjunde argument väljer värdet (`0` för att jämföra, `-` =
rör inte; sjätte argumentet `-` = inget kort): `build/bench_scanout 600 1 0 kall 2 /dev/dri/card1 0`.

Sist kör bänken i takt (åttonde argumentet, antal bilder, 600; 0 hoppar över): skärmen får en vblank
var 16,7 ms och flippen landar vid den första efter målningen, skalet målar i repaint-fönstret som
main (anpassat, med kopian, callbacks vid målningen), och en klient i egen tråd ritar nästa bild i
förväg och committar i NES-takt, 60,0988 Hz. Fasen vandrar då 28 us per bild, ett varv på 600, så
alla lägen i perioden provas. Skalets `repaint:`-rader skrivs var 100:e bild och sist hur många
commits som blev flippar; takten själv tappar en bild på 600. Bänken avslutar med 1 om någon
missade sin vblank eller fler tappades. På värden (`build/bench_scanout 600 1 0 kall 2`,
2026-12-21): 600 commits, 599 flippar, 0 missade, start efter fönstret 0,05 ms i snitt. På plattan:
`build/bench_scanout 600 1 0 kall 2 /dev/dri/card1`.

Två saker i själva målningen från samma profil: uppskalningen räknade källans index med en division
(`(v0 + i) / k`, en `idiv` per fyra källpunkter, ~25 cykler på Silvermont; ungefär en fjärdedel av
målningen) och räknar nu stegvis. Och vid udda kvartsvarv lästes källan en kolumn i taget: 400
punkter i var sin cachelinje (25,6 kB, mer än Silvermonts L1 på 24 kB), så nästa kolumn fick läsa
samma linjer från L2 igen. Nu läses alla 16 kolumner i en cachelinje på en gång till ett block
(16 x 2064 punkter, en cachelinje extra per kolumn så att de inte hamnar i samma cache-set; utan den
blev det dubbelt så långsamt), och de följande panelraderna tar sin kolumn ur blocket.

På värden (`build/bench_scanout 2000 Q 0 kall 2`, 2026-12-21, kall källa, kachat minne): rak 2x
0,085 → 0,05 ms av divisionen; vriden 2x (q = 1 och 3) 0,24 → 0,19 ms av divisionen och → 0,15 ms
av blocken. `uclamp_min` syns inte på värden (bänken går i 100 % och governorn är redan uppe). På
plattan väntas uclamp ta målningen från 9–10 ms till ~5,5 ms, divisionen ungefär en fjärdedel av det
som är kvar, och blocken mer än på värden (L1 24 kB mot 48 kB, L2 delad mellan två kärnor); inte mätt
än. Icke-heltalsskalor (t.ex. `skala=3` på 1280x800, 800 / 3) läser fortfarande en kolumn i taget.

Den längsta målningen (15,7 ms, nästan två snitt) har ingen allokering eller loggning i sig: loggen
går till minnet och töms först när loopen är ledig, och `pk_comp_paint` allokerar inget. En skada som
täcker tidigare skador ersätter dem nu, så att samma yta inte målas två gånger i en målning (en liten
skada före en helskärmsskada målades förut också). Det som återstår att utesluta på plattan är att
skalet trängs undan av RetroArchs trådar eller väntar på minnesbussen.

Volym: skalet läser mixern direkt (`/dev/snd/controlC<N>` för kortet `--card-id`, utan
libasound) och styr en Master, gemensam för högtalare och hörlurar: `--master ELEMENT`, annars det
första som finns av `… Master Playback Volume` (SOF:s, eller softvol i `/etc/asound.conf`),
kodekens `Speaker Playback Volume` och `HP Playback Volume`, och sist SST:s `codec_out0 Gain 0
Volume`. softvol:s kontroll finns först efter `alsactl restore` eller när en klient öppnat
`default`; läggs en bättre Master till medan skalet kör byter skalet till den. Volymen är i procent i dB-skala
över −60..0 dB: 0 % är tyst (elementets min) och 100 % är 0 dB, aldrig förstärkning över det
(SST:s förstärkning går till +36 dB och distorderar). Volymknapparna (första `/dev/input/event*` med `KEY_VOLUMEUP`, eller `--keys DEV`)
stegar 6 %, upprepar efter 400 ms och sedan var 120 ms; båda samtidigt eller ned till 0 = tyst.
Vid ändring syns en volymlist under textraden i 1,5 s, där tryck och drag ändrar volymen; på
hemmet visar högtalarfältet till höger i textraden nivån och visar listen vid tryck. Hörlurar in
(`SW_HEADPHONE_INSERT`, eller `--jack DEV`): högtalaren av och hörlurarna på, ut: tvärtom.
Nivån sparas inte av skalet. `--verbose` loggar kortens och mixerns elementnamn, och switchar som
saknas (på SST finns de bara i UCM).

Batteri: på hemmet står batteriet till vänster om högtalarfältet (ikon och procent). Skalet letar
vid start i `/sys/class/power_supply` efter ett batteri (`type` = Battery med `capacity`, på plattan
`axp288_fuel_gauge`) och laddare (andra typer med `online`, `axp288_charger`), och läser dem var
30:e s; fältet ritas om bara när något ändras. Inget batteri = inget fält. Blixten syns bara när en
laddare har `online` = 1 (plattans `status` kan säga Charging ändå); övergångarna loggas. Plattans
mätare kan fastna (7 % i timmar medan `voltage_now` sa ~4,07 V): har `capacity` stått still i mer
än 30 min under urladdning visas i stället en uppskattning ur spänningen (Li-ion-kurva, medelvärde
över 1 min, steg om 5), som `~80 %`, och det loggas. Under 15 % utan laddare blir fältet rött och
en notis syns under textraden i 6 s (tryck gömmer den), en gång; under 5 % en gång till.

Batteriskydd: ett tak för laddningen, `Batteriskydd: av/80 %/90 %` i strömmenyn (av → 80 % → 90 %),
sparat i `/var/lib/pekskal/batteriskydd` (`av`, `80` eller `90`; saknas filen är det av). Skalet
styr den första laddaren som har `constant_charge_voltage` (plattans `axp288_charger`, AXP288) och
sätter inställningen vid start, när den ändras och var 30:e s (kärnan kan sätta värdena på nytt när
laddaren ansluts: då sänks de igen):
- 90 %: `constant_charge_voltage` = 4100000 (4,1 V, hårdvarans lägsta steg, ~90 %).
- 80 %: samma tak, och en regulator: med laddaren i och skattningen på 80 % eller mer sätts
  `constant_charge_current` till 200000 (lägsta) och `input_current_limit` till 500000, så att
  plattan drivs från laddaren men batteriet knappt laddas; under 75 % släpps det. Högst en ändring
  per minut; laddaren ur släpper direkt.
- av: värdena tillbaka. Ett värde läses precis innan det sänks, och det är det som skrivs tillbaka
  (kärnan sätter `input_current_limit` efter laddartypen när laddaren ansluts). De gamla står i
  `/run/pekskal-batteriskydd` medan något är sänkt, så att nästa skal skriver tillbaka dem om
  skalet dött; vid avslut skrivs de tillbaka.

Skattningen är `voltage_ocv` (AXP288 räknar själv bort strömmen genom cellens inre resistans),
annars `voltage_now` minus `current_now` gånger 150 mΩ medan det laddar, medelvärde över 1 min,
genom samma Li-ion-kurva som fältets uppskattning. Kurvan är allmän, inte plattans cell: runt 80 %
är den ungefär 12 mV per procent, så skattningen är på ungefär ±5 procentenheter när, och 80 %
håller i praktiken batteriet någonstans mellan 75 och 85 %. Med skärmen av drar plattan mindre än
500 mA, så den lägsta laddströmmen kan ändå ladda långsamt; då är taket på 4,1 V (~90 %) gränsen.
Batterifältet visar en grön sköld i stället för blixten när skyddet håller tillbaka (80 %:
regulatorn håller; 90 %: laddaren i och `status` inte Charging). Ändringarna loggas.

Strömknappen (första `/dev/input/event*` med `KEY_POWER` som inte är pekskärmen eller
volymknapparna, eller `--power DEV`; `--power ""` = rör den inte) tas ifrån logind med
`EVIOCGRAB`, annars stänger logind av plattan vid ett tryck (`HandlePowerKey=poweroff`). Går det
inte att ta den skriver skalet en rad på stderr och låter knappen vara. Kort tryck (under 700 ms):
skärmen av (DPMS) eller på igen. Medan den är av målas och flippas inget, appernas
frame-callbacks stryps som för dolda appar och tryck på pekskärmen kastas; volymknapparna
fungerar. Långt tryck (700 ms, medan knappen hålls): en meny mitt på skärmen med Starta om skalet,
Starta om, Stäng av, Starta om ljudet, Labbläge: på/av, Rotation: auto/låst, Notisljud: på/av,
Batteriskydd: av/80 %/90 % och Avbryt (tänder först om skärmen var av). Labbläge, Rotation,
Notisljud och Batteriskydd växlar läget (se ovan och nedan) och menyn står
kvar med det nya; liggande blir knapparna lägre (och mellanrummen halva) så att menyn ryms. Ett kort tryck
eller Avbryt stänger den. De tre första valen skickar close till apparna och väntar tills de gått
(högst 2 s). Starta om och
Stäng av kör sedan `systemctl reboot` respektive `systemctl poweroff` (fork + exec, utdata till
loggen); går kommandot fel stängs menyn och skalet går vidare. Starta om skalet avslutar skalet
rent (CRTC:n återställs) med status 75, och systemd startar det igen (se nedan); musiken i
pkspelare är en egen tjänst och spelar vidare.

### Skärmen av: allt sover utom ljudet

Med skärmen av ska bara musiken (pkspelare, en egen tjänst) kosta batteri:

- Apparna fryses. Varje app som skalet startar läggs i en egen cgroup, `app-<ruta>` under skalets
  egen (`/proc/self/cgroup`, eller `--cgroup KATALOG`; `--cgroup ""` = av), och barnet flyttar
  sig dit självt före exec. Skärmen av: `1` till `cgroup.freeze`, på: `0`. Appar med
  `|bakgrund` i listan fryses inte (t.ex. en telefon), inte heller klienter som skalet inte
  startat (en rad i loggen). En app som stängs tinas först. `pekskal.service` har
  `Delegate=yes`. Vid start och avslut tinas och tas `app-*` bort.
- CPU:n: governor `powersave` (`--sleep-governor NAMN`, t.ex. `conservative` om ljudet hackar;
  `""` = rör inte) i alla `cpufreq/policy*`, tillbaka till den gamla när skärmen tänds och vid
  avslut. De gamla står i `/run/pekskal-governor` medan skärmen är av; dör skalet läser nästa
  skal filen och skriver tillbaka dem.
- Pekskärmen stängs av i kärnan (`1` till `inputN/inhibited`; `--no-inhibit` = läs och kasta som
  förut). Nästa skal sätter den på igen om ett skal dött med skärmen av.
- Inga timrar i onödan: ingen omritning, ljudvakten läser status-filerna var sekund bara medan en
  pcm spelar (öppen men pausad: var 5:e s, ingen öppen: inte alls).
- Har ingen pcm spelat (`RUNNING`) på 2 min (`--suspend-s S`, `0` = aldrig) med skärmen av:
  suspend till s2idle (`freeze` till `/sys/power/state`). Spelar något blir det ingen suspend,
  och inte heller medan någon är inloggad över SSH (en process `sshd-session`, eller `sshd: …@…`
  i äldre OpenSSH): plattan vore annars onåbar tills knappen trycks. En app med `|vaken` i listan
  håller också plattan vaken medan den kör (process eller ansluten klient), t.ex. en telefon som
  ska hålla SIP-registreringen och ta emot samtal. Skärmen släcks ändå som vanligt, och appen
  fryses om den inte också har `|bakgrund`. Loggen säger en gång per släckning varför:
  `ingen suspend: app Telefon; nytt försök om 120 s` (och igen om skälet byts), och
  `pkctl sleep-state` visar `suspend=hålls (app Telefon)`. Går det inte, eller hålls
  den vaken, försöker skalet igen efter 2 min. Strömknappen väcker plattan (skalet ser till att
  knappens `power/wakeup` är `enabled` vid start), och efter väckningen tänds skärmen som vid
  ett kort tryck; trycket som väckte plattan släcker den inte igen.

`pkctl sleep-state` visar läget: `ok skärm=av frysta=Spel governor=policy0:powersave(var
schedutil) suspend=om 87 s suspends=0 pek=avstängd`.

Labbläget: medan det är på blir det aldrig någon suspend, så att plattan går att nå över SSH
också när ingen session är öppen (SSH-skyddet ovan gäller bara medan en är det). Allt annat sover
som vanligt: apparna fryses, governor `powersave`, pekskärmen av. Läget växlas i strömmenyn
(Labbläge: på/av) eller med `pkctl lab on|off`, och sparas i `/var/lib/pekskal/labblage` (`på`
eller `av`); finns filen inte är labbläget på. Medan det är på står ett orange `L` till vänster om
batteriet i textraden, och `pkctl sleep-state` säger `suspend=av (labbläge)`. Stängs det av med
skärmen av räknas de 2 minuterna från då.

### Wifi-vakten

Plattans rtl8723bs (SDIO) tappar ibland nätet, efter s2idle och ibland i vaket läge, och
NetworkManager får inte alltid tillbaka det. Skalet skickar därför ett ICMP-eko till gatewayen
för `wlan0` (default-rutten) var 30:e s. Har den inte svarat på 60 s: `nmcli device connect wlan0`
(efter ett misslyckat handslag aktiverar NetworkManager inte alltid anslutningen igen); svarar den
inte en minut efter det: `nmcli radio wifi off`, på igen; en minut till: `modprobe -r r8723bs`,
`modprobe r8723bs`; båda följs av samma `nmcli device connect`. Inte efter det heller: vila 10
minuter (inget nät i närheten?), sedan om från början. Efter varje väckning ur
suspend ska gatewayen svara inom 10 s, annars första steget direkt. Stegen körs i ett barn och
loggas, liksom tappet (med om skärmen var av, då governorn är `powersave`) och hur länge nätet var
borta. `--wifi IFACE` byter gränssnitt, `--wifi ""` stänger av vakten; finns gränssnittet inte
vid start blir det ingen vakt (men symbolen och menyn nedan finns). `pkctl wifi-state` visar
`ok wifi=på svar=för 12 s sedan steg=- tapp=0 steg=0 läge=ok adress=… signal=-54 dBm fel=-` (steg
`anslut`, `radio`, `modul` eller `vila` medan det pågår; `wifi=av` när ekot inte går; `fel=för N s
sedan: …` med senaste felet).

På hemmets textrad står en wifisymbol till vänster om batteriet: svart när gatewayen svarar (bågarna
efter signalen i `/proc/net/wireless`, grå för det som saknas), gul när ekot inte kommer tillbaka,
blå med stegets nummer (1 anslut, 2 radio, 3 modul) medan vakten återansluter, och röd och
överstruken när `wlan0` saknas eller är nere (radion av). Tryck på den öppnar wifimenyn i
strömmenyns stil: läget, adressen (eller `ingen adress`), signalen, senaste felet och hur länge
sedan, och knapparna Anslut igen (`nmcli device connect`), Starta om wifi (radion av och på) och
Starta om drivrutinen (modulen ur och i), samt Stäng. Knapparna kör vaktens egna kommandon i ett
barn, ett i taget, och loggas (`wifi: för hand: steg N: …`); medan ett steg kör är de gråa och
menyn visar vad som pågår. Svarar gatewayen inte efter steget går vakten vidare därifrån som vanligt.
Symbolen syns inte medan en app visas, och inte alls med `--wifi ""`.

Wifi-kretsens strömsparläge ska vara av: `wifi.powersave = 2` under `[connection]` i en fil i
`/etc/NetworkManager/conf.d/`.

### Ljudet hänger sig

Plattans ljudprocessor (SOF-DSP:n) kan hänga sig mitt i uppspelning:
pcm:en står som `RUNNING` i `/proc/asound/cardN/pcm0p/sub0/status`, men `hw_ptr` rör sig inte, en
ton loopar och volymen verkar inte. Skalet läser status-filerna var sekund medan någon pcm
spelar och var 5:e s medan en är öppen utan att spela (att en öppnas syns med inotify på
`/dev/snd`; i vila läses inget). Står en
`RUNNING` med samma `hw_ptr` i mer än 2 s loggas det (med `--verbose` loggas också varje öppnad
pcm:s `hw_params` en gång: format, rate, kanaler, period och buffert), menyn visas som notis ('Ljudet hängde sig /
Startar om ljudet …', bara om skärmen är på) och ljudet startas om. Starta om ljudet i menyn och
`pkctl restart-audio` gör samma sak för hand:

1. skalet släpper mixern och skickar `release` till pkspelare;
2. de som fortfarande håller kortets pcm och som skalet får röra (processer i en apps session,
   med sin processgrupp, och pkspelare; aldrig skalet själv, andra loggas) får SIGTERM efter
   0,5 s och SIGKILL efter ytterligare 1 s. `/proc` skannas en gång per steg, däremellan följs
   bara de kända pid:arna;
3. drivrutinen startas om, efter vad kortet har i sysfs (kortets enhet
   `/sys/class/sound/cardN/device` är maskindrivrutinens, och dess förälder är ljudprocessorn):
   - SST (förälderns `driver/module` är `snd_intel_sst*`, som inte går att ladda ur):
     `modprobe -r` maskindrivrutinen (kortets enhets egen modul, t.ex.
     `snd_soc_sst_bytcr_rt5640`), ljudprocessorns enhet (`80860F28:00`) skrivs till `unbind` och
     sedan `bind` i förälderns `driver` (t.ex. `/sys/bus/platform/drivers/intel_sst_acpi`), och
     `modprobe` maskindrivrutinen;
   - annars `modprobe -r MODUL`, `modprobe MODUL`: `--audio-module NAMN` (vinner alltid),
     annars förälderns modul (t.ex. `snd_sof_acpi_intel_byt`), annars `snd_sof_acpi_intel_byt`.

   Vilket det blev loggas vid start;
4. skalet väntar på kortet (högst 10 s), kör `alsactl restore` och öppnar mixern, volymknapparna
   och hörlursuttaget igen.

Allt går i loopen: modprobe, alsactl och skrivningarna till sysfs är barnprocesser (fork, ingen shell) vars slut kommer
via SIGCHLD; ett barn som inte svarat på 15 s lämnas och nästa steg tas ändå. Går ett steg fel
loggas det och resten körs, så mixern öppnas alltid igen; går den ändå inte att öppna försöker
skalet igen var 30 s och när en pcm öppnas. Menyn stängs när det är klart; under tiden går
skärmen att släcka och tända med strömknappen.

En omstart har misslyckats om ett steg gick fel eller om ljudet hänger sig igen innan något
spelat efter den. Då väntar nästa automatiska omstart 30 s, efter två misslyckade i rad 2 min,
och efter tre i rad görs ingen automatisk omstart alls förrän något spelat igen (`hw_ptr` rör sig)
eller ljudet startats om för hand (menyn, `pkctl restart-audio`). Notisen och den utförliga
loggraden kommer bara vid första försöket. Bara hållare av det kort som laddas om dödas, och
pkspelare bara om den kör som appanvändaren. Modulen som laddas om måste heta `snd_sof_*` eller
`snd_intel_sst*`, annars används standardmodulen.

Under last (tar/gzip mot eMMC, swap) ska skalet inte stanna: det går med nice `--nice` (-10),
ioprio best-effort 0 och `uclamp_min` 1024 (0 med skärmen av, se målningen ovan), och apparna det
startar får nice 0, vanlig ioprio och `uclamp_min` 0. Efter start låses
skalets minne (`mlockall`, antalet MB loggas) och egna ytor som skapas senare låses var för sig;
klienternas shm låses inte. stderr och `--log` samlas i minnet och skrivs högst var 5:e s, bara
när loopen är ledig efter en flip; blir bufferten full slängs de äldsta raderna och antalet
loggas. Tidsloggen får en rad per 100 bildrutor med längsta varvet i loopen (från poll-retur till
nästa poll), med `--verbose` även på stderr.
Det som skadas målas inte direkt utan i ett repaint-fönster före nästa vblank, så att klientens
commit efter ett tryck hinner med i samma flip. Fönstret följer målningstiden (`--repaint-ms auto`,
standard): p90 av de 32 senaste målningarna plus 1 ms, inom 4–12 ms (6 ms tills något målats).
En app i helskärm som målas på 7,6 ms får alltså 8,6 ms och hinner till sin vblank; hemmet
(snabba målningar) får 4 ms. Varje målning räknas med den längsta commit (dmabuf-kopian) sedan
förra målningen: kopian görs i loopen när klienten committar, och kommer commiten strax före
fönstret skjuter den målningen lika mycket. `--repaint-ms N` ger ett fast fönster på N ms, 0 målar
direkt. Frame-callbacks skickas när skalet har målat (flippen begärd), inte när flippen landar,
som i weston: en klient med vsync har då tiden till nästa målning och inte bara till nästa fönster.
Det som committas medan flippen är på väg får sin callback vid nästa målning.

Per 100 målade bildrutor skriver skalet också en `repaint:`-rad på stderr: hur många som missade
sin vblank (flippen landade senare än den vblank som låg närmast efter målningens start), fönstret,
bilder/s över de 100 (pauser inräknade) och målningstiden till backbufferten (snitt och längsta).
Har appen committat kommer en rad till: antalet commits, hur många som skrevs över innan de målats,
hur många som kom medan en flip var på väg, var i perioden de kom (0–4, 4–8, 8–12 och 12– ms före
nästa vblank), tiden från commit till flippen som visade den, och hur sent målningen startade
efter att fönstret öppnat (snitt och längsta).

Varför RetroArch missade vblank fast målningen rymdes (2026-12-21, NES med `skala=2`: målning
2,8 ms, fönster 4,3 ms, kopian 1,8 ms, 31 av 100 missade och 44 bilder/s med `video_vsync=false`):
en commit som kom upp till kopians längd före fönstret kopierades först, och målningen blev klar
efter vblank. Flippen låg då kvar en period, nästa commit kom åter strax före fönstret och skrev
över bilden som väntade, och så varannan bild. En simulering av loopen (i `make test`, alla faser
med 250 us mellanrum, kopian 1,8 ms och målningen 2,8–3,8 ms) gav 45 bilder/s när commiten kom
4,7 ms före vblank; med kopian i fönstret 60 bilder/s i alla faser. Med `video_vsync=true` fick
RetroArch sin done vid flippen och hade ~9 ms (perioden minus fönster och kopia) till nästa
fönster; i samma simulering (med vsync-klienten, inte i testerna) tappade en klient som behövde
10–13 ms från done till commit var tredje bild. Med done vid målningen och kopian i fönstret räcker
upp till ~12 ms. Inte mätt på plattan än: kör bänken i
takt (nedan) och titta på `repaint:`-raderna med RetroArch.


### Starta vid uppstart

`dist/pekskal.service` gör pekskal till det som äger skärmen från uppstart, i stället för LightDM:

    install -m 644 dist/pekskal.service /etc/systemd/system/
    systemctl daemon-reload && systemctl disable lightdm && systemctl enable pekskal

Skalet startas om om det dör; dör det fem gånger på en minut startar LightDM (Lomiri) som reserv.
Status 75 (Starta om skalet, `pkctl restart-shell`) är inget fel: `SuccessExitStatus=75`, och
`ExecStopPost` kör `systemctl reset-failed` så att räknaren för StartLimit börjar om. Omstarten
kommer efter `RestartSec` (2 s), som efter ett fel.
Loggen hamnar i `/var/log/pekskal.log` (tidslogg) och `/var/log/pekskal.out` (stderr).

## Fjärrstyrning: pkctl

Skalet lyssnar på en kontrollsocket, `--ctl` (standard `/run/pekskal/ctl`, `""` = av): AF_UNIX
SOCK_SEQPACKET i en katalog 0700, socketen 0600, och bara klienter med uid 0 (SO_PEERCRED)
släpps in. Över SSH:

    sudo ./pkctl shot                  # ok /run/pekskal/shot.png 800x1280
    sudo ./pkctl shot -ppm /tmp/s.ppm
    sudo ./pkctl tap 400 600           # DOWN, 50 ms, UP; panelens koordinater, som pekskärmen
    sudo ./pkctl drag 400 900 400 300 500
    sudo ./pkctl key 'hej\n'           # \n enter, \b radera, \\ bakstreck
    sudo ./pkctl key '\{ctrl+f5}'      # specialtangent till appen: \{esc} \{f1}…\{f12} \{enter}
                                       # \{tab} \{up} … med ctrl+/shift+ före, eller ett tecken
    sudo ./pkctl key-meta              # som Windows-knappen: ok rad | ok hem | ok inget
    sudo ./pkctl vol 40
    sudo ./pkctl back                  # Hem
    sudo ./pkctl show Musik            # visa, eller starta som ett tryck på rutan
    sudo ./pkctl close Musik           # stäng som × i raden; svar när den är borta:
                                       # ok stängd Musik (fel … har inte stängt på 8.0 s)
    sudo ./pkctl apps                  # en rad per app: namn, tillstånd, pid, senast=N, kat=Rubrik
    sudo ./pkctl state                 # volym, skalets RSS, visad app
    sudo ./pkctl power short           # som ett kort tryck på strömknappen: ok skärm av|på
    sudo ./pkctl power long            # som ett långt: ok meny
    sudo ./pkctl screen                # ok on|off
    sudo ./pkctl restart-shell         # som Starta om skalet: ok startar om skalet
    sudo ./pkctl restart-audio         # som Starta om ljudet: ok startar om ljudet
    sudo ./pkctl sleep-state           # skärmen, frysta appar, governor, suspend-nedräkning
    sudo ./pkctl wifi-state            # wifi-vakten: senaste svar från gatewayen, steg, antal tapp
    sudo ./pkctl lab off               # labbläget av (on, state): ok labbläge av
    sudo ./pkctl rotate 90             # låst liggande (0 90 180 270 auto state):
                                       # ok rotation=låst läge=90 skärm=90
    sudo ./pkctl wake org.ex.chatt hög # som pkpush: väck appen med push=org.ex.chatt
    sudo ./pkctl open https://a.se/    # som pkopen: länken i appen med |länk
    sudo ./pkctl notify 'Chatt|Anna|Hej!'  # som pknotis: notis överst och en oläst på rutan

`wake APPID [hög]` kommer från pkpush (`apps/pkpush`) när ett push-meddelande kommit till en app
som inte lyssnar: skalet tinar appen, tänder skärmen om prioriteten är hög, och startar appen i
bakgrunden om den inte kör. En fryst app (viloläget, skärmen av) tinas för sig och kör sedan tills
skärmen släcks nästa gång; skärmen förblir av. Det fungerar så länge plattan inte sover: i s2idle
(efter två minuter utan ljud) tar ingen emot nätet, och push kommer först när något annat väcker
plattan (strömknappen), då pkpush hämtar det som kommit. Push under s2idle kräver RTC-cykler eller
WoWLAN, som inte är gjorda (`apps/pkpush/README.md`). pkpush kör som appanvändaren och når inte `/run/pekskal`; den
skickar till väckningssocketen `/run/pekskal-wake.sock` (`--wake-sock`, "" = av), som ägs av
appanvändaren (0600) och bara tar `wake`, `open` och `notify` (se *Länkar* och *Notiser* nedan),
från appanvändaren eller root.

Svaret skrivs på stdout och börjar med `ok` (status 0) eller `fel` (status 1); status 2 om skalet
inte gick att nå. Skärmdumpen är det skalet komponerat (det som visas eller visas i nästa
bildruta), som PNG utan komprimering (3 MB) eller PPM. En barnprocess med nice 10 komponerar,
skriver och svarar; skalet gör bara `fork`. Tryck och drag går samma väg som pekskärmen (volymlist,
app, tangentbord, tidslogg) med en egen slot utanför pekskärmens tio, ett åt gången; drag skickar
MOTION var 16 ms. `key` går dit tangentbordet skriver: hemmets textrad eller den visade appen.

### Länkar: pkopen

En app (utan root) öppnar en länk i Webb med `pkopen`, som är `pkctl` under ett annat namn
(`make` lägger länken `./pkopen`). Den skickar `open URL` till väckningssocketen, som appanvändaren
når. Installera den också som `xdg-open` före `/usr/bin` i appanvändarens `PATH`, så går appar som
anropar xdg-open dit:

    pkopen https://example.org/         # ok startar Webb | ok startar om Webb
    pkopen ~/karta.html                 # en fil som finns blir file:///home/phablet/karta.html
    ln -s /usr/local/bin/pkctl ~/.local/bin/xdg-open
    sudo ./pkctl open https://example.org/   # samma sak från root, på kontrollsocketen

Skalet tar appen med `|länk` i listan. Kör den inte startas den med länken (`%u` i kommandot, eller
sist) och laddaren visas, som efter ett tryck på rutan. Kör den stängs den som med `×` och startas
med den nya länken när den gått (pkwebb tar bara en länk vid start). Är skärmen av tänds den.
Länken citeras för `sh` (`'…'`), högst 479 byte, utan blanksteg och styrtecken och inte `-` först.
Svar: `ok startar NAMN`, `ok startar om NAMN`, `fel ingen app med |länk` eller `fel NAMN gick inte
att starta`. Det ersätter omvägen via `~/webb/öppna.url`. En app i en bwrap-sandlåda med egen
`/run` (som pkwebb.sh) når inte `/run/pekskal-wake.sock` utan att den binds in.

### Notiser: pknotis

`notify APP|RUBRIK|TEXT` på väckningssocketen (eller kontrollsocketen) visar en notis överst: en
list över hela bredden med appens ikon, rubriken i fetstil och en rad text (det som inte ryms slutar
med `…`). Den syns i 4 s; högst tre åt gången, den nyaste överst, och en fjärde tar bort den äldsta.
Tryck på den gör som ett tryck på rutan (appen visas, eller startas), svep uppåt tar bort den.
`APP` är namnet i applistan (exakt, annars utan hänsyn till versaler) eller appens push-id; tom
rubrik blir appens namn, och `TEXT` får innehålla `|`. Rutan på hemmet får en röd räknare med
olästa (9+ över nio) som står kvar tills appen visas.

- Den app som syns (eller vars laddare syns) får ingen notis och ingen oläst: `ok syns redan NAMN`.
- `|tyst` i applistan: bara räknaren, `ok tyst NAMN`.
- Skärmen av: den tänds inte. Notisen väntar och visas när skärmen tänds (`ok väntar NAMN`), som
  batteriets; det som syntes när skärmen släcktes tas bort.
- Annars `ok visas NAMN`; `fel ingen app APP` om ingen app heter så.

Notisljud: när en notis visas eller väntar (alltså också med skärmen av, som då inte tänds) spelar
skalet en kort, diskret signal, två toner (880 och 1320 Hz) på 0,3 s, syntetiserad i skalet. Den
spelas till ALSA `default` (dmix) av `aplay` i ett barn som kör som appanvändaren (samma dmix som
apparna; aldrig som root), med samplen från en memfd på stdin, så skalets loop väntar aldrig. Den
går genom Master som allt annat ljud, med en egen lägre nivå (−12 dB). Hänger `aplay` dödas den av
ett alarm efter 3 s. Ingen signal med `|tyst` eller när appen syns, högst en gång per 2 s, inte
medan förra spelar och inte under ett samtal: står någon av kortets pcm för inspelning öppen
(`/proc/asound/cardN/pcm*c/sub*/status` inte `closed`, baresip har mikrofonen) spelas inget.
Strömmenyns Notisljud: på/av stänger av och på; det sparas i `/var/lib/pekskal/notisljud` (`on`
eller `off`, saknas filen är det på). Varje försök loggas med utfallet (spelas, av, nyss spelad,
spelar redan, samtal pågår). Kräver `aplay` (alsa-utils) på plattan.

Bara app och rubrik loggas, aldrig texten. `pknotis` (`apps/pknotis`) är notisservern på
sessionsbussen (org.freedesktop.Notifications): apparnas notiser (libnotify, NeoChat, Firefox …)
blir `notify` till skalet. Se `apps/pknotis/README.md`.
