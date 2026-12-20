# System (wifi, ström, minne, SD-kort)

| Fil | Plats på plattan | Vad |
|---|---|---|
| `90-lamina-wifi.conf` | `/etc/NetworkManager/conf.d/` | wifi-strömsparläget av (`wifi.powersave = 2`), så att plattan svarar direkt över wifi (rtl8723bs) |
| `logind-pekskal.conf` | `/etc/systemd/logind.conf.d/pekskal.conf` | logind rör inte strömknappen; skalet tar den (EVIOCGRAB) |
| `zram-swap.service` | `/etc/systemd/system/` | 1536 MB zram (zstd) som swap med prioritet 100, före swapfilen på eMMC |
| `90-zram.conf` | `/etc/sysctl.d/` | `vm.swappiness=100` |
| `fstab-sd.txt` | en rad i `/etc/fstab` | SD-kortet på `/mnt/sd`, `nofail` |

## Installera

    sudo install -m 644 90-lamina-wifi.conf /etc/NetworkManager/conf.d/
    sudo install -D -m 644 logind-pekskal.conf /etc/systemd/logind.conf.d/pekskal.conf
    sudo install -m 644 zram-swap.service /etc/systemd/system/
    sudo install -m 644 90-zram.conf /etc/sysctl.d/
    sudo systemctl daemon-reload
    sudo systemctl enable zram-swap
    sudo mkdir -p /mnt/sd
    sudo blkid                              # kortets UUID
    grep -v '^#' fstab-sd.txt | sed 's/<SD_UUID>/DITT-UUID/' | sudo tee -a /etc/fstab

Ändringarna gäller fullt ut efter nästa uppstart. Wifi-nätet läggs in som vanligt med
`nmcli device wifi connect …`; inget nät, ingen BSSID-låsning och inget lösenord finns här.

Plattan har 890 MB RAM och en swapfil (`/swapfile`) på eMMC; zram tar det mesta av trycket
innan något skrivs dit.

## Gränser (limits)

Inga egna `limits.d`-filer behövs: pekskal kör som root från `dist/pekskal.service` och sätter sin
egen nice (`--nice`), och ljudet går via ALSA utan realtidsprioritet.

## Platshållare

- `<SD_UUID>`: SD-kortets filsystem-UUID (`sudo blkid`).
