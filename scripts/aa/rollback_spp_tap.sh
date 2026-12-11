#!/bin/sh
# Roll back the SPP tap: stop the capture bridge and restore stock /tmp/vbtd.
set -u
D=/rw_data/aa
LOG="$D/rollback.log"
mkdir -p "$D"
: >> "$LOG"
log(){ echo "$(date -u) $*" | tee -a "$LOG"; }

if [ -f "$D/aa_keepalive.pid" ]; then
    /sbin/start-stop-daemon --stop --pidfile "$D/aa_keepalive.pid" --retry TERM/2/KILL/1 2>/dev/null || true
    rm -f "$D/aa_keepalive.pid"
fi
if [ -f "$D/aa_spp_bridge.pid" ]; then
    /sbin/start-stop-daemon --stop --pidfile "$D/aa_spp_bridge.pid" --retry TERM/2/KILL/1 2>/dev/null || true
    rm -f "$D/aa_spp_bridge.pid"
fi
log "bridge stopped"

# Symlink/real-file restore mirrors the iap2_bridge.sh.in workaround for
# vbtd's private mount namespace (LocalPaperAI/ioniq6-carplay).
B=$(ls -dt "$D"/backup-* 2>/dev/null | head -1)
if [ -n "$B" ] && [ -f "$B/vbtd.state" ]; then
    state=$(cat "$B/vbtd.state")
    case "$state" in
        symlink:*)
            tgt=${state#symlink:}
            rm -f /tmp/vbtd
            ln -s "$tgt" /tmp/vbtd
            log "restored /tmp/vbtd -> $tgt"
            ;;
        file)
            [ -f "$B/vbtd.real" ] && cp -f "$B/vbtd.real" /tmp/vbtd && chmod 755 /tmp/vbtd
            log "restored /tmp/vbtd real file"
            ;;
        *) log "unknown state: $state" ;;
    esac
else
    rm -f /tmp/vbtd
    ln -s /app/bin/vbtd-51 /tmp/vbtd
    log "no backup state; defaulted /tmp/vbtd -> /app/bin/vbtd-51"
fi

rm -f /run/iap2bt/txlock
systemctl restart vbtd.service 2>>"$LOG" || systemctl restart vbtd 2>>"$LOG" || true
sleep 3
log "vbtd=$(pidof vbtd) exe=$(readlink /proc/$(pidof vbtd)/exe 2>/dev/null)"
log "done"
