# pknotis

Notisservern i pekskal: en liten `org.freedesktop.Notifications` på appanvändarens sessionsbuss.
Varje notis från en app (libnotify, `notify-send`, NeoChat, Firefox …) blir
`notify APP|RUBRIK|TEXT` till skalets väckningssocket, och skalet visar den överst och räknar
den som oläst på appens ruta (se *Notiser* i skalets README). En process, C, bara libdbus-1
(inte sd-bus: den ska också gå att bygga mot musl/Alpine).

## Bygga

    make          # ./pknotis
    make test     # värdtester

Kräver libdbus-1 (dev-paketet: `libdbus-1-dev`, på Alpine `dbus-dev`).

`test_pknotis` provar namnet i applistan, raden till skalet (styrtecken, `|`, kapning utan att dela
UTF-8), utbytet med skalet över en socketpair, och D-Bus-metoderna utan buss (meddelanden byggda
med libdbus). Sist körs hela `pknotis` på en egen buss med `dbus-run-session` och `gdbus`
(`tests/dbus.sh`) mot ett falskt skal på en unix-socket; den delen hoppas över om bussen eller
socketen inte går att skapa (sandlådan).

## Köra

Installera `pknotis` i `/usr/local/bin`, `org.freedesktop.Notifications.service` i
`/usr/local/share/dbus-1/services/` och `pknotis.service` i `/etc/systemd/user/`. Sessionsbussen
startar pknotis vid första notisen (D-Bus-aktivering; med systemd --user som `pknotis.service`).
Appanvändaren behöver en sessionsbuss som apparna hittar: med systemd --user (`loginctl
enable-linger phablet`) ligger den på `/run/user/UID/bus`, som libdbus och GLib tar när
`DBUS_SESSION_BUS_ADDRESS` saknas, och skalet ger apparna `XDG_RUNTIME_DIR=/run/user/UID` när den
katalogen finns. För hand: `pknotis &` i appanvändarens session.

Miljön (i `pknotis.service`):

| variabel | |
|---|---|
| `PEKSKAL_WAKE_SOCK` | skalets väckningssocket, standard `/run/pekskal-wake.sock` |
| `PKNOTIS_MAP` | `nyckel=Namn;nyckel=Namn`: notisens `app_name`, och sedan hinten `desktop-entry`, till namnet i applistan (nycklarna utan hänsyn till versaler) |
| `PKNOTIS_APP` | alla notiser till den här appen, oavsett avsändare |

Utan träff i kartan används `app_name` som det är (skalet tar det också som push-id), och utan
`app_name` `desktop-entry`. Finns ingen app med namnet svarar skalet `fel ingen app …`; notisen
syns inte, men appen får sitt id ändå. Prova:

    notify-send -a Chatt Anna 'Hej!'
    PKNOTIS_MAP='notify-send=Chatt' pknotis

## Protokollet

| metod | |
|---|---|
| `Notify(app_name, replaces_id, app_icon, summary, body, actions, hints, expire_timeout) → id` | `notify APP\|summary\|body` till skalet. id är `replaces_id` om den inte är 0, annars nästa (1, 2, …). Svaret kommer också om skalet inte nås. Ikonen är rutans (skalets), inte `app_icon`; inga knappar (`actions`), och skalet bestämmer tiden (4 s). |
| `CloseNotification(id)` | signalen `NotificationClosed(id, 3)`; skalets notis går av sig själv |
| `GetCapabilities() → as` | `['body']` (ingen markup: texten visas som den är) |
| `GetServerInformation() → ssss` | `pknotis`, `pekskal`, `1`, `1.2` |

och `org.freedesktop.DBus.Introspectable.Introspect`. Raden till skalet är högst 511 byte:
styrtecken blir mellanslag, `|` i appnamnet och rubriken blir `/`, ogiltig UTF-8 blir `?`, och det
som inte ryms kapas, texten först, aldrig mitt i ett tecken.

Loggen (stderr, i journalen med systemd) får notisens id, appen, rubriken och skalets svar, aldrig
texten.
