# Telefon (baresip för pktelefon)

`pktelefon` (i `apps/pktelefon`) är telefonens gränssnitt; SIP och ljud sköts av baresip, som körs
som en systemd --user-tjänst och styrs över `ctrl_tcp` på `127.0.0.1:4444`. Samtalsljudet går genom
en egen, privat pulseaudio med webrtc-ekosläckning (`module-echo-cancel`); resten av plattan kör
ALSA utan pulse (se `dist/ljud`).

    baresip -> alsa:baresip_ec_play/rec (~/.asoundrc, type pulse)
            -> privat pulseaudio (ec.pa, socket /run/user/UID/lamina-ec/native)
               -> echo-cancel -> ALSA default (dmix) / dsnoop:rt5640 (mikrofonen)

| Fil | Plats på plattan | Vad |
|---|---|---|
| `baresip-config` | `~/.baresip/config` | moduler, ljud via pulsen, ctrl_tcp, opus/g711, ingen ringsignal (pktelefon ringer) |
| `accounts.exempel` | `~/.baresip/accounts` (0600) | mall för SIP-kontot |
| `start.sh` | `~/.baresip/start.sh` | slår på mikrofonvägen i rt5640 och startar tjänsterna; reserv utan systemd --user |
| `ctl.py` | `~/.baresip/ctl.py` | prova ctrl_tcp för hand: `python3 ctl.py "reginfo" "dial 100"` |
| `baresip.service` | `~/.config/systemd/user/` | baresip i förgrunden, mikrofonbrytarna i ExecStartPre |
| `baresip-ec.service` | `~/.config/systemd/user/` | den privata pulseaudion med `ec.pa` |
| `ec.pa` | `~/.baresip/pulse/ec.pa` | pulsens enda konfiguration: ALSA-sink/source, echo-cancel, suspend-on-idle |
| `asoundrc` | `~/.asoundrc` | PCM:erna `baresip_ec_play` och `baresip_ec_rec` |

## Installera (som phablet)

    sudo apt install baresip-core pulseaudio alsa-utils libasound2-plugins
    install -d -m 700 ~/.baresip ~/.baresip/pulse
    install -m 644 baresip-config ~/.baresip/config
    install -m 600 accounts.exempel ~/.baresip/accounts      # fyll i kontot
    install -m 755 start.sh ~/.baresip/start.sh
    install -m 644 ctl.py ~/.baresip/ctl.py
    install -m 644 ec.pa ~/.baresip/pulse/ec.pa
    install -m 644 asoundrc ~/.asoundrc
    install -D -m 644 baresip.service baresip-ec.service -t ~/.config/systemd/user/
    systemctl --user mask pulseaudio.service pulseaudio.socket   # ingen pulse för resten av plattan
    systemctl --user daemon-reload
    systemctl --user enable --now baresip-ec baresip
    sudo loginctl enable-linger phablet                          # tjänsterna kör utan inloggning

`32011` i `ec.pa` och `asoundrc` är phablets uid på Ubuntu Touch. Har användaren ett annat uid:
byt det (`id -u`), båda filerna måste peka på samma socket.

## Varför ekosläckning

Utan den hörde motparten (en röstagent) sin egen röst via plattans mikrofon, pausade sin
uppspelning och ljudet blev 1 s på, 2 s tyst. Pulsen stänger hårdvaruströmmarna 1 s efter samtalet
(`module-suspend-on-idle`), så den kostar inget mellan samtalen.

## Platshållare

- `<SIP_USER>`: SIP-användaren (anknytningen) i växeln.
- `<ASTERISK_HOST>`: växelns värdnamn eller adress.
- `<SIP_PASSWORD>`: kontots lösenord. Står bara i `~/.baresip/accounts` på plattan, aldrig i repot.
- `<SIP_AUTH_USER>`: inloggningsnamn, om det skiljer sig från `<SIP_USER>`.
