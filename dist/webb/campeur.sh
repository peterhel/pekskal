#!/bin/sh
# Campeur-rutan i pekskal: campeur.eu som kiosk (inget adressfält; Esc i raden = bakåt).
# campeur.eu laddar ~135 000 GeoJSON-punkter: webbprocessen landar på ~420-480 MB, därför egen
# högre minnesgräns (WebKit rensar cacher över gränsen, dödar inte).
export PKW_MEM=${PKW_MEM:-500}
# ~/webb/campeur.url finns = annan adress (mätning mot en testserver).
URL=https://campeur.eu
[ -s $HOME/webb/campeur.url ] && URL=$(cat $HOME/webb/campeur.url)
exec /home/phablet/webb/pkwebb.sh --kiosk "$URL"
