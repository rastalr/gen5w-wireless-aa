#!/bin/sh
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
#
# Boot autostart for the pure no-USB profile.
# Called by aa-pure-ap.service after wifi1b/ApplicationLauncher.
# Starts the validated 5 GHz AP script (which starts aa_relay after 5180)
# and a watchdog that returns to client if no phone/AA appears in 5 minutes.
#
# Failsafe: create /rw_data/aa/aa_boot_ap_disable to skip the autostart.
set -u

D=/rw_data/aa
LOG=/tmp/aa_boot_ap.log

if [ -f "$D/aa_boot_ap_disable" ]; then
    echo "$(date -u) disabled by $D/aa_boot_ap_disable" >> "$LOG"
    exit 0
fi

# Wait for the wifi1b control API / status file.
i=0
while [ "$i" -lt 120 ]; do
    if [ -f /rw_data/wifi1b/status.json ]; then
        if (echo > /dev/tcp/127.0.0.1/8093) 2>/dev/null; then
            break
        fi
    fi
    sleep 1
    i=$((i + 1))
done

echo "$(date -u) boot AP start after ${i}s api (core in parallel)" >> "$LOG"
setsid /rw_data/aa/aa_ap_on_5g.sh >> "$LOG" 2>&1 &

# Detached watchdog: if no AP client and no AA session after 5 min, revert
# to client so the home-network SSH comes back.
setsid /bin/sh -c '
D=/rw_data/aa; LOG=/tmp/aa_boot_ap.log
i=0
while [ "$i" -lt 300 ]; do
    sleep 5; i=$((i + 5))
    if grep -q "core connected" /tmp/aa_relay.log 2>/dev/null; then
        echo "$(date -u) pure relay session seen, keep AP" >> "$LOG"
        exit 0
    fi
    CL=$(grep -o "\"ap_clients\":[0-9]*" /rw_data/wifi1b/status.json 2>/dev/null | head -1 | cut -d: -f2)
    SE=$(grep -o "\"carplay_session_observed\":[a-z]*" /rw_data/wifi1b/status.json 2>/dev/null | head -1)
    [ "${CL:-0}" -gt 0 ] && { echo "$(date -u) client on AP, keep AP" >> "$LOG"; exit 0; }
    [ "$SE" = "\"carplay_session_observed\":true" ] && { echo "$(date -u) AA session seen, keep AP" >> "$LOG"; exit 0; }
done
echo "$(date -u) no AP client/AA after 5 min, returning to client" >> "$LOG"
[ -x "$D/aa_ap_off.sh" ] && "$D/aa_ap_off.sh" >> "$LOG" 2>&1
' </dev/null >/dev/null 2>&1 &

exit 0
