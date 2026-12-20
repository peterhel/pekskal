#!/bin/sh
# Chatt-rutan i pekskal: Fractal (GTK4/libadwaita, Matrix) i Alpine-rotfs (/opt/alpine) via bwrap, som phablet.
# Egen D-Bus-session + gnome-keyring (Secret Service) inne i sandlådan; data i ~/.local/share/fractal.
# GPU=1 (standard) → GSK_RENDERER=${GSKR:-gl}; GPU=0 → cairo på wl_shm.
ROOT=/opt/alpine
C=$HOME/chatt
exec >>"${CHATT_LOG:-/tmp/chatt.log}" 2>&1
[ -f "$C/test.env" ] && . "$C/test.env"
echo "=== $(date +%T) chatt.sh $* (GPU=${GPU:-1} GSKR=${GSKR:-gl})"
: "${XDG_RUNTIME_DIR:=/tmp/pekskal-runtime-$(id -u)}"
mkdir -p "$XDG_RUNTIME_DIR" "$HOME/.cache/apk-lab"
[ -s "$HOME/.cache/apk-lab/passwd" ] || { cat $ROOT/etc/passwd; getent passwd "$(id -u)"; } > "$HOME/.cache/apk-lab/passwd"
[ -s "$HOME/.cache/apk-lab/group" ] || { cat $ROOT/etc/group; getent group "$(id -g)"; } > "$HOME/.cache/apk-lab/group"
if [ "${GPU:-1}" = 1 ]; then
  ENV="--setenv GSK_RENDERER ${GSKR:-gl}"
else
  ENV="--setenv GSK_RENDERER cairo --setenv GDK_DISABLE gl,egl,vulkan,dmabuf --setenv LIBGL_ALWAYS_SOFTWARE 1 --setenv QT_QUICK_BACKEND software"
fi
# Notiser: pknotis (inne.sh) skickar till skalets väckningssocket, som binds in i sandlådans /run.
WAKE=/run/pekskal-wake.sock
[ -S "$WAKE" ] && ENV="$ENV --bind $WAKE $WAKE"
for kv in $CHATT_EXTRA; do ENV="$ENV --setenv ${kv%%=*} ${kv#*=}"; done
exec nice -n ${NICE:-0} bwrap --bind $ROOT / --proc /proc --dev-bind /dev /dev --ro-bind /sys /sys \
  --bind /tmp /tmp --tmpfs /run --tmpfs /home --bind "$XDG_RUNTIME_DIR" "$XDG_RUNTIME_DIR" --bind "$HOME" "$HOME" \
  --ro-bind /etc/resolv.conf /etc/resolv.conf --ro-bind "$HOME/.cache/apk-lab/passwd" /etc/passwd \
  --ro-bind "$HOME/.cache/apk-lab/group" /etc/group --bind $C/keyrings "$HOME/.local/share/keyrings" \
  --die-with-parent --unsetenv DBUS_SESSION_BUS_ADDRESS \
  --setenv GTK_A11Y none --setenv GDK_BACKEND wayland --setenv XDG_RUNTIME_DIR "$XDG_RUNTIME_DIR" \
  --setenv PATH /usr/bin:/bin --setenv GIO_USE_VFS local \
  --setenv GSETTINGS_BACKEND keyfile --setenv NO_AT_BRIDGE 1 --setenv LANG sv_SE.UTF-8 --setenv LANGUAGE sv \
  --setenv CHATT_APP ${CHATT_APP:-fractal} $ENV -- dbus-run-session -- sh $C/inne.sh "$@"
