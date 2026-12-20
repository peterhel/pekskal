#!/bin/sh
# pkwebb.sh [--kiosk] [URL]: WebKitGTK-webbläsaren pkwebb i Alpine-rotfs (/opt/alpine) via bwrap, som phablet.
# pekskal startar den med WAYLAND_SOCKET; bwrap ärver fd:n.
# Läge (mätt 2026-12-17): GPU=1 → WebKit och GTK ritar med GL (Mesa crocus, dmabuf);
# GPU=0 → programvara (Skia CPU, GTK cairo på wl_shm).
ROOT=/opt/alpine
W=$HOME/webb
exec >>"${PKW_LOG:-/tmp/pkwebb.log}" 2>&1
# Mätningar (körtest.sh) lägger tillfällig miljö här
[ -f "$W/test.env" ] && . "$W/test.env"
[ -n "$PKW_ARGS" ] && set -- $PKW_ARGS
echo "=== $(date +%T) pkwebb.sh $* (GPU=${GPU:-1} JIT=${JIT:-1})"
: "${XDG_RUNTIME_DIR:=/tmp/pekskal-runtime-$(id -u)}"
mkdir -p "$XDG_RUNTIME_DIR" "$HOME/.cache/pkwebb" "$HOME/.cache/apk-lab"
[ -s "$HOME/.cache/apk-lab/passwd" ] || { cat $ROOT/etc/passwd; getent passwd "$(id -u)"; } > "$HOME/.cache/apk-lab/passwd"
[ -s "$HOME/.cache/apk-lab/group" ] || { cat $ROOT/etc/group; getent group "$(id -g)"; } > "$HOME/.cache/apk-lab/group"
ENV=""
if [ "${GPU:-1}" = 1 ]; then
  ENV="--setenv GSK_RENDERER ${GSKR:-gl} --setenv PKW_GPU 1"
else
  ENV="--setenv GSK_RENDERER cairo --setenv GDK_DISABLE gl,egl,vulkan,dmabuf --setenv PKW_GPU 0 --setenv WEBKIT_SKIA_ENABLE_CPU_RENDERING 1 --setenv WEBKIT_DISABLE_DMABUF_RENDERER 1 --setenv LIBGL_ALWAYS_SOFTWARE 1"
fi
# JIT=0: bara tolken (LLInt), ingen Baseline/DFG/FTL. JIT=1: Baseline+DFG, men inte FTL (dyr kompilering).
if [ "${JIT:-1}" = 0 ]; then
  ENV="$ENV --setenv JSC_useJIT false"
else
  ENV="$ENV --setenv JSC_useFTLJIT false"
fi
# Extra miljö för mätning: PKW_EXTRA="NAMN=VÄRDE …"
for kv in $PKW_EXTRA; do ENV="$ENV --setenv ${kv%%=*} ${kv#*=}"; done
for v in PKW_CACHE PKW_MEM PKW_NETMEM PKW_MEDIA PKW_WEBGL PKW_ZOOM PKW_UA; do
  eval "x=\${$v}"; [ -n "$x" ] && ENV="$ENV --setenv $v $x"
done
exec nice -n ${NICE:-0} bwrap --bind $ROOT / --proc /proc --dev-bind /dev /dev --ro-bind /sys /sys \
  --bind /tmp /tmp --tmpfs /run --tmpfs /home --bind "$XDG_RUNTIME_DIR" "$XDG_RUNTIME_DIR" --bind "$HOME" "$HOME" \
  --ro-bind /etc/resolv.conf /etc/resolv.conf --ro-bind "$HOME/.cache/apk-lab/passwd" /etc/passwd \
  --ro-bind "$HOME/.cache/apk-lab/group" /etc/group --tmpfs /opt --ro-bind $W/pkwebb /opt/pkwebb \
  --die-with-parent --unsetenv DBUS_SESSION_BUS_ADDRESS \
  --setenv GTK_A11Y none --setenv GDK_BACKEND wayland --setenv XDG_RUNTIME_DIR "$XDG_RUNTIME_DIR" \
  --setenv PATH /usr/bin:/bin --setenv WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS 1 \
  --setenv GIO_USE_VFS local --setenv GTK_IM_MODULE simple --setenv GSETTINGS_BACKEND memory --setenv NO_AT_BRIDGE 1 \
  $ENV -- ${PKW_BIN:-/opt/pkwebb} "$@"
