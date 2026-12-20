#!/bin/sh
# Webb-rutan i pekskal: pkwebb med adressfält (◀ ▶ adress ⟳). Text utan punkt = sökning i DuckDuckGo (html).
# ~/webb/öppna.url (skrivs av pk-oppna-url, t.ex. Chatt/Fractal-inloggningen) öppnas en gång om den är högst 10 min gammal.
U=$HOME/webb/öppna.url
if [ $# = 0 ] && [ -s "$U" ]; then
  if [ -n "$(find "$U" -mmin -10)" ]; then url=$(head -n1 "$U"); rm -f "$U"; exec /home/phablet/webb/pkwebb.sh "$url"; fi
  rm -f "$U"
fi
exec /home/phablet/webb/pkwebb.sh "$@"
