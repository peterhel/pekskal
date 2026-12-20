# Ljud på Lamina-plattan

Plattans ljud utan PulseAudio/PipeWire: ALSA direkt, med ett gemensamt `default` som alla appar
(pekskal, pkspelare, librespot, ScummVM, RetroArch, baresip) delar. Bluetooth-hörlurar går via
bluealsa, och ljudvägen byts av en liten tjänst när hörlurarna ansluter eller kopplas från.

    default (plug) -> lamina_master (softvol, "Master Playback Volume")
                   -> lamina_ut -> lamina_dmix (hw:rt5640,0, 48 kHz)      högtalare/uttag
                                -> bluealsa:DEV=<HEADPHONES_MAC>          BT-hörlurar (A2DP)

| Fil | Plats på plattan | Vad |
|---|---|---|
| `asound.conf` | `/etc/asound.conf` | softvol + dmix på rt5640-kortet, `lamina_ut` och hooken till `/run/lamina-ljud/ut.conf` |
| `lamina-ljud.conf` | `/etc/modprobe.d/lamina-ljud.conf` | väljer DSP-drivlaget: SST (`dsp_driver=2`) |
| `70-lamina-ljud.rules` | `/etc/udev/rules.d/` | kortet heter `rt5640` i båda drivlagen (SST kallar det `bytcrrt5640`) |
| `alsa-restore-lamina.conf` | `/etc/systemd/system/alsa-restore.service.d/lamina.conf` | sparar mixern vid avstängning bara under det konfigurerade drivlaget |
| `lamina-bt-ljud` | `/usr/local/sbin/lamina-bt-ljud` (0755) | följer `bluealsa-cli monitor` och skriver/tar bort `ut.conf` |
| `lamina-bt-ljud.service` | `/etc/systemd/system/` | kör skriptet ovan, `/run/lamina-ljud` som RuntimeDirectory |
| `bluealsa-lamina.conf` | `/etc/systemd/system/bluealsa.service.d/lamina.conf` | bluealsa bara som A2DP-källa, SBC + aptX(-HD) |
| `para.sh` | `~/bt/para.sh` (phablet) | söka, parkoppla, ansluta och glömma hörlurar från terminalen |

## Installera

    sudo apt install alsa-utils bluez bluez-alsa-utils
    sudo install -m 644 asound.conf /etc/asound.conf
    sudo install -m 644 lamina-ljud.conf /etc/modprobe.d/lamina-ljud.conf
    sudo install -m 644 70-lamina-ljud.rules /etc/udev/rules.d/
    sudo install -D -m 644 alsa-restore-lamina.conf /etc/systemd/system/alsa-restore.service.d/lamina.conf
    sudo install -D -m 644 bluealsa-lamina.conf /etc/systemd/system/bluealsa.service.d/lamina.conf
    sudo install -m 755 lamina-bt-ljud /usr/local/sbin/
    sudo install -m 644 lamina-bt-ljud.service /etc/systemd/system/
    sudo systemctl daemon-reload
    sudo systemctl enable --now bluealsa lamina-bt-ljud
    install -D -m 755 para.sh ~/bt/para.sh

Drivlaget byts först vid nästa uppstart (se klockfällan nedan). Parkoppla hörlurarna (i
parkopplingsläge) med `~/bt/para.sh sok` och `~/bt/para.sh para <HEADPHONES_MAC>`; betrodda hörlurar
ansluter sedan själva, och `lamina-bt-ljud` skickar en notis via `pkctl notify`.

## Fällor

**Klockfällan (SOF -> SST).** SOF (`dsp_driver=3`) ställer SSP0:s klocka på 19,2 MHz via PMC,
och den inställningen överlever en varm omstart. SST räknar med uppstartsläget 25 MHz och spelar då
i 36 864 i stället för 48 000 ramar/s (allt låter 0,768 gånger för lågt). Har SOF körts måste
plattan **stängas av helt** (strömmen bruten, hård avstängning) innan SST används; en omstart räcker
inte. SOF används inte: det spelar rätt men hänger sig (hw_ptr står still) några gånger per
tio minuter när strömmar startas och stoppas.

**Samplingsfällan (bluealsa).** `lamina_ut` till hörlurarna måste vara en `plug` med fast slave
`S16_LE`, `48000`, `2` kanaler (det `lamina-bt-ljud` skriver). bluealsa-PCM:en har ett fast format
från codec-förhandlingen; utan fast slave låter plug appens takt och format gå rakt igenom, och då
blir det fel eller tystnad i hörlurarna.

**Byte under uppspelning.** Valet av väg görs när en app öppnar ljudet. En app som redan spelar
byter inte till hörlurarna (eller tillbaka) förrän den öppnar ljudet igen.

**rtl8723bs.** BT delar radio med wifi över UART; LDAC är avstängt för att bitraten är för hög.

## Platshållare

- `<HEADPHONES_MAC>`: hörlurarnas Bluetooth-adress (`para.sh sok` visar den). Står bara i
  dokumentation och hjälptext; skripten läser adressen från bluealsa/bluetoothctl.
