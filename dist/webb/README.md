# Webb (pkwebb)

`pkwebb` är en liten webbläsare (GTK4 + WebKitGTK 6.0, en fil C) för pekskal: en rad med
◀ ▶ adress ⟳ och webbsidan under, eller bara sidan i kioskläge. Den körs från Alpine-roten
(`/opt/alpine`, som Chatt) i `bwrap`, eftersom Ubuntu Touch saknar en aktuell WebKitGTK.

| Fil | Plats på plattan | Vad |
|---|---|---|
| `pkwebb.c` | (byggs till `~/webb/pkwebb`) | webbläsaren; inställningar via miljön (`PKW_*`, se filens huvud) |
| `pkwebb.sh` | `~/webb/pkwebb.sh` | bwrap-sandlådan; `GPU=0/1`, `JIT=0/1`, `PKW_*` skickas vidare |
| `webb.sh` | `~/webb/webb.sh` | Webb-rutan: öppnar `~/webb/öppna.url` (från `pk-oppna-url`, se `dist/chatt`) om den är färsk |
| `campeur.sh` | `~/webb/campeur.sh` | campeur.eu som kiosk, med högre minnesgräns (`PKW_MEM=500`) |

## Bygga och installera

Bygg i Alpine-roten (på värden i samma alpine:edge, eller i `/opt/alpine`) med
`webkit2gtk-6.0-dev`, `gtk4.0-dev` och `build-base`:

    cc -O2 -o pkwebb pkwebb.c $(pkg-config --cflags --libs webkitgtk-6.0 gtk4)

Roten behöver paketen `webkit2gtk-6.0`, `gtk4.0` och `mesa-dri-gallium`. Sedan, som phablet:

    install -d ~/webb
    install -m 755 pkwebb pkwebb.sh webb.sh campeur.sh ~/webb/

`pkwebb.sh` binder in `~/webb/pkwebb` som `/opt/pkwebb` i sandlådan. Text i adressfältet utan
punkt blir en sökning i DuckDuckGo (html-versionen). Skalet öppnar länkar i Webb-rutan via `pkopen`
när raden i applistan har `|länk` och `%u` (se huvud-README:n).

Mätverktyg: `~/webb/test.env` läses om den finns (tillfällig miljö), `~/webb/campeur.url` byter
Campeurs adress (t.ex. mot en testserver). Loggen hamnar i `/tmp/pkwebb.log`.

Läge (mätt 2026-12-17): med `GPU=1` ritar WebKit och GTK med GL (Mesa crocus, dmabuf); `GPU=0` är
programvara (Skia på CPU, GTK cairo på wl_shm). JIT: Baseline och DFG på, FTL av.

pkwebb.c lyder under repots licens (MIT).
