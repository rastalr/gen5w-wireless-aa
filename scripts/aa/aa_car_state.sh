#!/bin/sh
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
#
# Car-side state helper.
#
#   aa_car_state.sh status
#   aa_car_state.sh install-lib <path>
#   aa_car_state.sh restore-stock
#
# restore-stock: remove the pure gate/relay/sink-id, restore AppLauncher.sh,
# switch Wi-Fi back to client, and remount / read-only.  It does NOT change
# the installed liblinux; use install-lib for that.
set -u

D=/rw_data/aa

status() {
    echo "lib      : $(md5sum /app/lib/liblinux-head-unit.so 2>/dev/null)"
    echo "app      : $(pidof AppProjection)  launcher: $(pidof AppLauncher)"
    echo "gate     : $([ -f "$D/aa_autostart_enable" ] && echo present || echo absent)"
    echo "sink_id  : $(cat "$D/aa_sink_surface_id" 2>/dev/null || echo none)"
    echo "relay    : $(pidof aa_relay)"
    echo "mode     : $(grep -o '"mode":"[a-z]*"' /rw_data/wifi1b/status.json 2>/dev/null | head -1)"
    echo "freq     : $(grep -o '"ap_frequency":[0-9]*' /rw_data/wifi1b/status.json 2>/dev/null | head -1)"
    echo "listener : 5277=$(grep -c ':149D' /proc/net/tcp) 5278=$(grep -c ':149E' /proc/net/tcp)"
    echo "config   : $(grep -E '^carplay_(band|channel)=' /rw_data/wifi1b/config.conf 2>/dev/null | tr '\n' ' ')"
    echo "root     : $(mount | grep ' / ')"
    echo "env      : $(grep -hE 'QT_WAYLAND|WAYLAND_DEBUG|GST_DEBUG' /app/bin/AppLauncher.sh 2>/dev/null | tr '\n' ' ')"
}

install_lib() {
    src="${1:-}"
    [ -n "$src" ] && [ -f "$src" ] || { echo "usage: $0 install-lib <path>" >&2; exit 2; }
    ts=$(date -u +%Y%m%dT%H%M%SZ)
    cp -f /app/lib/liblinux-head-unit.so "$D/liblinux_before_$ts.so" 2>/dev/null
    cp -f "$src" /app/lib/liblinux-head-unit.so.new
    mv -f /app/lib/liblinux-head-unit.so.new /app/lib/liblinux-head-unit.so
    sync
    md5sum /app/lib/liblinux-head-unit.so
    systemctl restart ApplicationLauncher.service
}

restore_stock() {
    rm -f "$D/aa_autostart_enable" "$D/aa_sink_surface_id"
    R=$(pidof aa_relay); [ -n "$R" ] && kill $R
    if [ -f "$D/AppLauncher.sh.orig" ]; then
        cat "$D/AppLauncher.sh.orig" > /app/bin/AppLauncher.sh
        systemctl restart ApplicationLauncher.service
    fi
    /rw_data/aa/aa_ap_off.sh >/dev/null 2>&1
    sleep 6
    sync
    mount -o remount,ro /
    echo "restored: gate/sink/relay cleared, client mode, rootfs ro"
    status
}

case "${1:-status}" in
    status) status ;;
    install-lib) install_lib "${2:-}" ;;
    restore-stock|restore-daily) restore_stock ;;
    *) echo "usage: $0 status|install-lib <path>|restore-stock" >&2; exit 2 ;;
esac
