#!/bin/bash
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
# Auto-start the AA SPP bridge and its ListenSPP keepalive after boot.
D=/rw_data/aa

# Wait for the app-manager session bus env and vbtd to exist.
for i in $(seq 1 60); do
    [ -f /tmp/session_appmgr.env ] && pidof vbtd >/dev/null 2>&1 && break
    sleep 2
done
sleep 2

# The Broadcom driver keeps its own CLM country; cfg80211 stays 00 because
# there is no CRDA/regdb.  Set AZ at boot so a later CarPlay AP start (UI or
# script) can use 5 GHz even before the daemon's own AP-start path runs.
command -v wl >/dev/null 2>&1 && wl -i wlan0 country AZ 2>/dev/null

# A stale txlock prevents the patched vbtd TX thread from starting.
rm -f /run/iap2bt/txlock

# Bridge must be running before the phone opens SPP (it drains /run/iap2bt/rx).
if ! pidof aa_spp_bridge >/dev/null 2>&1; then
    setsid "$D/aa_spp_bridge" </dev/null >"$D/aa_spp_bridge.out" 2>&1 &
fi
sleep 1

if ! pgrep -f aa_keepalive.sh >/dev/null 2>&1; then
    setsid /bin/sh "$D/aa_keepalive.sh" </dev/null >/dev/null 2>&1 &
fi

exit 0
