# dist: Lamina-plattans uppsättning runt pekskal

Det som behövs på Lamina T701BR (Ubuntu Touch / Ubuntu 26.04, användaren phablet) utöver
pekskal-binären, så att plattan går att sätta upp igen. Varje katalog har en README med vad filen
gör, var den ska ligga och fällorna.

| Katalog | Innehåll |
|---|---|
| `pekskal.service` | skalet som skärmens ägare från uppstart (i stället för LightDM) |
| `system/` | wifi utan strömspar, strömknappen till skalet (logind), zram-swap, SD-kortet i fstab |
| `ljud/` | ALSA: SST-drivlaget, softvol + dmix, BT-hörlurar via bluealsa och `lamina-bt-ljud` |
| `telefon/` | baresip för pktelefon, med en privat pulseaudio för ekosläckning |
| `chatt/` | NeoChat (eller Fractal) i en Alpine-sandlåda, notiser och push, patchar |
| `webb/` | pkwebb (GTK4 + WebKitGTK) i samma sandlåda: Webb och Campeur |
| `spel/` | ScummVM och RetroArch (i cage), spellistor från SD-kortet |
| `apps.conf.exempel` | applistan som binder ihop allt på hemskärmen |

Appar som finns i repot (`apps/musik` med pkspelare, `apps/pktelefon`, `apps/pknotis`,
`apps/pkpush`) har sina egna README:r och tjänstefiler.

## Installationsordning

1. **System** (`system/`): wifi, logind, zram och SD-kortet. Starta om en gång.
2. **Ljud** (`ljud/`): modprobe-, udev- och ALSA-filerna, sedan bluealsa och `lamina-bt-ljud`.
   Har SOF-drivlaget körts innan: stäng av plattan helt (strömmen bruten), inte bara omstart.
3. **pekskal**: `make` på värden, kopiera `pekskal` och `pkctl` till `/usr/local/bin/` (och
   `pkopen` som symlänk till `pkctl`), installera `pekskal.service` enligt kommentaren i filen.
4. **Appar ur repot**: pkspelare/pkmusik (`apps/musik`), pktelefon, pknotis, pkpush enligt deras
   README:r.
5. **Telefon** (`telefon/`): baresip, kontot i `~/.baresip/accounts`, `loginctl enable-linger phablet`.
6. **Alpine-roten** i `/opt/alpine`, sedan **chatt** (`chatt/`) och **webb** (`webb/`).
7. **Spel** (`spel/`): paketen, skripten, RetroArchs inställningar och katalogerna på SD-kortet.
8. **Applistan**: `apps.conf.exempel` till `~phablet/.config/pekskal/apps.conf`, och ikonerna i
   `/usr/local/share/pekskal/ikoner/`. Skalet läser listan vid start.

## Platshållare

Repot är publikt; inget här innehåller adresser, konton eller nycklar. Det som är personligt står
som platshållare och fylls i på plattan:

| Platshållare | Var | Vad |
|---|---|---|
| `<HEADPHONES_MAC>` | `ljud/` (dokumentation, hjälptext) | hörlurarnas Bluetooth-adress |
| `<SIP_USER>`, `<SIP_AUTH_USER>` | `telefon/accounts.exempel` | SIP-användare och ev. inloggningsnamn |
| `<ASTERISK_HOST>` | `telefon/accounts.exempel` | växelns värdnamn eller adress |
| `<SIP_PASSWORD>` | `telefon/accounts.exempel` | SIP-lösenordet |
| `<NTFY_URL>`, `<NTFY_TOKEN>` | `chatt/kunifiedpush-distributor.conf.exempel` | ntfy-server och token för push |
| `<SD_UUID>` | `system/fstab-sd.txt` | SD-kortets filsystem-UUID |

Skapas på plattan och checkas aldrig in: `~/.baresip/accounts`, `~/chatt/.nyckel` (slumpat
lösenord till chattens nyckelring), `~/chatt/keyrings/`, kunifiedpush-distributörens fil och
wifi-nätets anslutning i NetworkManager.
