#!/bin/sh
# Install the SPP tap (patched vbtd) + capture bridge.
# Run ON THE CAR as root. Inputs are expected in /tmp/aa-deploy:
#   vbtd-51.patched  (or vbtd-51.spp-tap.patched /
#                     vbtd-51.spp-tap-connectable.patched)
#   aa_spp_bridge
# Known-good taps: 7be16555… (buildable with scripts/vbtd/mkpatch.py) and
# 459d9147… (later connectable variant from a car backup). Bridge reference:
# 5c9e87c3….
set -u
SRC=${1:-/tmp/aa-deploy}
D=/rw_data/aa
B="$D/backup-$(date -u +%Y%m%dT%H%M%SZ)"
LOG="$D/install.log"
mkdir -p "$D" "$B"
: >> "$LOG"
log(){ echo "$(date -u) $*" | tee -a "$LOG"; }

VBTD=""
for f in "$SRC"/vbtd-51.patched "$SRC"/vbtd-51.spp-tap.patched \
         "$SRC"/vbtd-51.spp-tap-connectable.patched; do
    [ -f "$f" ] && { VBTD=$f; break; }
done
[ -n "$VBTD" ] || { log "missing patched vbtd in $SRC"; exit 1; }
[ -f "$SRC"/aa_spp_bridge ] || { log "missing $SRC/aa_spp_bridge"; exit 1; }

log "vbtd:   $(sha256sum "$VBTD" | sed 's/ .*//')  ($VBTD)"
log "bridge: $(sha256sum "$SRC"/aa_spp_bridge | sed 's/ .*//')"

log "=== backup ==="
if [ -L /tmp/vbtd ]; then
    log "current /tmp/vbtd -> $(readlink /tmp/vbtd)"
    echo "symlink:$(readlink /tmp/vbtd)" > "$B/vbtd.state"
elif [ -f /tmp/vbtd ]; then
    cp -f /tmp/vbtd "$B/vbtd.real"
    log "current /tmp/vbtd is a real file; backed up"
    echo "file" > "$B/vbtd.state"
fi

log "=== stop old bridge ==="
if [ -f "$D/aa_spp_bridge.pid" ]; then
    /sbin/start-stop-daemon --stop --pidfile "$D/aa_spp_bridge.pid" --retry TERM/2/KILL/1 2>/dev/null || true
    rm -f "$D/aa_spp_bridge.pid"
fi

log "=== install/start bridge ==="
cp -f "$SRC"/aa_spp_bridge "$D/aa_spp_bridge" || exit 2
chmod 755 "$D/aa_spp_bridge"
/sbin/start-stop-daemon --start --background --make-pidfile \
    --pidfile "$D/aa_spp_bridge.pid" --exec "$D/aa_spp_bridge"
sleep 1
log "bridge=$(pidof aa_spp_bridge) fifos=$(ls -l /run/iap2bt 2>/dev/null | tr '\n' ' ')"

# Real-file /tmp/vbtd install (copy -> chsmack -> atomic mv): follows the
# iap2_bridge.sh.in workaround for vbtd's private mount namespace from
# LocalPaperAI/ioniq6-carplay (templates/iap2_bridge.sh.in). The upstream
# ioniq5-mods approach bind-mounted over /app/bin/vbtd-51, which the systemd
# service cannot see inside its namespace; a real file at /tmp/vbtd is.
log "=== install patched vbtd as a real /tmp/vbtd ==="
cp -f "$VBTD" /tmp/vbtd.new || exit 3
chmod 755 /tmp/vbtd.new
command -v chsmack >/dev/null 2>&1 && {
    chsmack -e App::bluetooth /tmp/vbtd.new 2>/dev/null
    chsmack -a '_' /tmp/vbtd.new 2>/dev/null
}
mv -f /tmp/vbtd.new /tmp/vbtd || { log "mv /tmp/vbtd failed"; exit 4; }
rm -f /run/iap2bt/txlock
log "installed=$(sha256sum /tmp/vbtd | sed 's/ .*//')"

log "=== restart vbtd ==="
systemctl restart vbtd.service 2>>"$LOG" || systemctl restart vbtd 2>>"$LOG" || true
sleep 4
p=$(pidof vbtd)
log "vbtd pid=$p exe=$(readlink /proc/$p/exe 2>/dev/null)"

log "=== AA SPP listen ==="
BUS=$(sed -n 's/^DBUS_SESSION_BUS_ADDRESS=//p' /tmp/session_appmgr.env 2>/dev/null)
if [ -n "$BUS" ]; then
    export DBUS_SESSION_BUS_ADDRESS="$BUS"
    A=org.bluez.Adapter.Adapter.v2_0_lge1
    U=4DE17A00-52CB-11E6-BDF4-0800200C9A66
    dbus-send --session --print-reply --dest=$A /lge1 \
        org.bluez.Adapter.Adapter.v2_0.StopListenSPP string:"$U" string:"Android Auto" >>"$LOG" 2>&1 || true
    dbus-send --session --print-reply --dest=$A /lge1 \
        org.bluez.Adapter.Adapter.v2_0.ListenSPP string:"$U" string:"Android Auto" >>"$LOG" 2>&1 || true
    dbus-send --session --print-reply --dest=$A /lge1 \
        org.bluez.Adapter.Adapter.v2_0.setConnectableAttribute boolean:true >>"$LOG" 2>&1 || true
fi

if [ -f "$SRC/aa_keepalive.sh" ]; then
    cp -f "$SRC/aa_keepalive.sh" "$D/aa_keepalive.sh" || true
    chmod 755 "$D/aa_keepalive.sh" 2>/dev/null || true
    if [ -f "$D/aa_keepalive.pid" ]; then
        /sbin/start-stop-daemon --stop --pidfile "$D/aa_keepalive.pid" --retry TERM/2/KILL/1 2>/dev/null || true
        rm -f "$D/aa_keepalive.pid"
    fi
    /sbin/start-stop-daemon --start --background --make-pidfile \
        --pidfile "$D/aa_keepalive.pid" --exec "$D/aa_keepalive.sh"
    sleep 1
    log "keepalive_pid=$(cat "$D/aa_keepalive.pid" 2>/dev/null)"
fi

if [ -z "$p" ]; then
    log "vbtd failed to start -> rollback"
    sh "$(dirname "$0")/rollback_spp_tap.sh"
    exit 5
fi
log "done; open Android Auto and check $D/aa_spp.log"
