#!/bin/sh
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
# Re-register the Android Auto SPP listener whenever vbtd restarts, keep the
# adapter connectable, and keep the SPP bridge in sync with vbtd.  The bridge
# must be restarted (and the stale txlock removed) after every vbtd restart,
# otherwise the patched vbtd TX thread never opens /run/iap2bt/tx and the
# phone never receives WifiStartRequest.
export DBUS_SESSION_BUS_ADDRESS=$(sed -n 's/^DBUS_SESSION_BUS_ADDRESS=//p' /tmp/session_appmgr.env 2>/dev/null)
A=org.bluez.Adapter.Adapter.v2_0_lge1
U=4DE17A00-52CB-11E6-BDF4-0800200C9A66
N="Android Auto"
D=/rw_data/aa
LOG=$D/keepalive.log
: >> "$LOG" 2>/dev/null
last=""
last_bridge=""

# One instance only: duplicate keepalives restart the bridge concurrently and
# race the SPP tap.  A stale lock from a dead PID is replaced.
LOCK=/run/aa_keepalive.lock
PIDFILE=/run/aa_keepalive.pid.$$
echo $$ > "$PIDFILE"
if ! ln "$PIDFILE" "$LOCK" 2>/dev/null; then
    old=$(cat "$LOCK" 2>/dev/null)
    if [ -n "$old" ] && kill -0 "$old" 2>/dev/null; then
        rm -f "$PIDFILE"
        exit 0
    fi
    rm -rf "$LOCK"
    ln "$PIDFILE" "$LOCK" 2>/dev/null || { rm -f "$PIDFILE"; exit 0; }
fi
rm -f "$PIDFILE"
trap 'rm -f "$LOCK"; exit 0' EXIT INT TERM

start_bridge() {
    b=$(pidof aa_spp_bridge 2>/dev/null)
    [ -n "$b" ] && kill $b 2>/dev/null
    sleep 1
    rm -f /run/iap2bt/txlock
    [ -x "$D/aa_spp_bridge" ] && setsid "$D/aa_spp_bridge" </dev/null >"$D/aa_spp_bridge.out" 2>&1 &
    sleep 1
}

while :; do
    pid=$(pidof vbtd 2>/dev/null | awk '{print $1}')
    if [ -n "$pid" ] && [ "$pid" != "$last_bridge" ]; then
        echo "$(date -u 2>/dev/null) vbtd=$pid restart bridge" >> "$LOG"
        start_bridge
        last_bridge="$pid"
    elif ! pidof aa_spp_bridge >/dev/null 2>&1; then
        echo "$(date -u 2>/dev/null) bridge missing; restart" >> "$LOG"
        start_bridge
    fi
    if [ "$pid" != "$last" ]; then
        echo "$(date -u 2>/dev/null) vbtd=$pid register ListenSPP" >> "$LOG"
        dbus-send --session --print-reply --reply-timeout=1500 --dest=$A /lge1 \
            org.bluez.Adapter.Adapter.v2_0.ListenSPP string:"$U" string:"$N" >> "$LOG" 2>&1
        last="$pid"
    fi
    dbus-send --session --print-reply --reply-timeout=1200 --dest=$A /lge1 \
        org.bluez.Adapter.Adapter.v2_0.setConnectableAttribute boolean:true >/dev/null 2>&1
    sleep 5
done
