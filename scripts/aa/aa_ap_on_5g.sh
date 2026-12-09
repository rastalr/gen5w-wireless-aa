#!/bin/sh
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
#
# Bring up the wireless-AA AP on 5 GHz with a verified retry.
#
# The first `carplay` apply right after a USB unplug (or boot) often loses the
# 5 GHz AP-readiness race: wpa_supplicant starts, the AP never becomes ready
# (`AP stage=start-attempt role=0 freq=0`), and the daemon falls back to 2.4
# ch6.  The fallback also persists `carplay_band=2.4` in config.conf.
#
# A second request sent while status.json says `applying:true` is lost, so
# this script waits for `applying:false` between applies.  The second apply
# runs on a settled system and reaches 5180 MHz in the tested unit.
#
# The 5/36 preference is re-imported before the first apply and again
# at the end, so a 2.4 fallback never becomes the saved setting.  `/import`
# updates the running daemon's g_cfg without restarting it (a restart would
# save the old in-memory band on SIGTERM).
#
# Arm the return-to-client watchdog separately, e.g.:
#   sleep 900; POST /mode?value=client
D=/rw_data/aa
C=/rw_data/wifi1b/config.conf
LOG=$D/ap_5g_retry.log

post() {
    exec 3<>/dev/tcp/127.0.0.1/8093
    printf 'POST %s HTTP/1.0\r\nContent-Length: 0\r\n\r\n' "$1" >&3
    cat <&3 >/dev/null
}

idle() {
    i=0
    while [ $i -lt 60 ]; do
        a=$(grep -o '"applying":[a-z]*' /rw_data/wifi1b/status.json | head -1)
        [ "$a" = '"applying":false' ] && return 0
        sleep 1
        i=$((i+1))
    done
    return 1
}

freq() {
    grep -o '"ap_frequency":[0-9]*' /rw_data/wifi1b/status.json | head -1 | cut -d: -f2
}

# Import 5 GHz/ch36 while preserving the client credentials (and ssid2..4).
import5() {
    S=$(sed -n 's/^ssid=//p' "$C" | head -1)
    P=$(sed -n 's/^psk=//p' "$C" | head -1)
    [ -n "$S" ] || return 1
    mkdir -p /media/usb
    {
        echo "ssid=$S"
        echo "psk=$P"
        for n in 2 3 4; do
            s=$(sed -n "s/^ssid$n=//p" "$C" | head -1)
            p=$(sed -n "s/^psk$n=//p" "$C" | head -1)
            [ -n "$s" ] && { echo "ssid$n=$s"; echo "psk$n=$p"; }
        done
        echo "carplay_band=5"
        echo "carplay_channel=36"
    } > /media/usb/wifi.txt
    chmod 600 /media/usb/wifi.txt
    post /import
    rm -f /media/usb/wifi.txt
    sleep 2
}

import24() {
    S=$(sed -n 's/^ssid=//p' "$C" | head -1)
    P=$(sed -n 's/^psk=//p' "$C" | head -1)
    [ -n "$S" ] || return 1
    mkdir -p /media/usb
    {
        echo "ssid=$S"
        echo "psk=$P"
        for n in 2 3 4; do
            s=$(sed -n "s/^ssid$n=//p" "$C" | head -1)
            p=$(sed -n "s/^psk$n=//p" "$C" | head -1)
            [ -n "$s" ] && { echo "ssid$n=$s"; echo "psk$n=$p"; }
        done
        echo "carplay_band=2.4"
        echo "carplay_channel=6"
    } > /media/usb/wifi.txt
    chmod 600 /media/usb/wifi.txt
    post /import
    rm -f /media/usb/wifi.txt
    sleep 2
}

[ -x /rw_data/aa/aa_spp_bridge ] || exit 1
command -v wl >/dev/null 2>&1 && wl -i wlan0 country AZ 2>/dev/null
pgrep -f aa_keepalive.sh >/dev/null 2>&1 || \
    setsid /bin/sh "$D/aa_keepalive.sh" </dev/null >/dev/null 2>&1 &

import24
post /mode?value=carplay
idle
sleep 2
f1=$(freq)

if [ "${f1:-0}" -lt 5000 ]; then
    echo "$(date -u 2>/dev/null) first=$f1 2.4 fallback; retry" >> "$LOG"
    # Do NOT switch to client: the client apply clears
    # ENABLE_WIRELESS_CARPLAY and the next carplay would restart vbtd,
    # dropping the phone's BT profiles.  Re-import 5/36 in place and restart
    # only the AP; the flag is already true, so vbtd is left alone.
    import5
    post /carplay/restart
    idle
    sleep 2
fi

f2=$(freq)
echo "$(date -u 2>/dev/null) first=$f1 final=$f2 mode=$(grep -o '"mode":"[a-z]*"' /rw_data/wifi1b/status.json | head -1)" >> "$LOG"

# Pure no-USB: start the connect-on-accept relay only after the AP is on 5 GHz.
if [ "${f2:-0}" -ge 5000 ] && ! pidof aa_relay >/dev/null 2>&1; then
    setsid /rw_data/aa/aa_relay </dev/null >/dev/null 2>&1 &
fi

# Never let a 2.4 fallback become the persisted preference.
import5
