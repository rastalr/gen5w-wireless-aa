# Deploy — rooted car to the validated pure no-USB profile

This is a **guide**, not an installer. You need the car's stock vendor
binaries and your own secrets. Replace every `<...>` placeholder. Keep the
USB recovery stick and backups.

Target: 2024 EU Ioniq 5 Gen5W **S5W_L**, firmware
`NE_E.EUR.S5W_L.001.001.260128`, x86-64, rooted. Other firmware may have
different offsets/hashes; verify before applying hooks.

## 0. Prerequisites/backups

- Root SSH in client mode (`dropbear` port 2224), USB recovery stick, ability
  to switch wifi1b to `client` from the UI.
- Back up:
  - `/app/lib/liblinux-head-unit.so` (stock; SHA-256 `110481…`),
  - `/app/lib/libreceiver-lib.so`,
  - `/app/bin/vbtd-51` (stock),
  - `/rw_data/wifi1b/` (daemon, config, status, SSH keys),
  - `/rw_data/aa/` (bridge, keepalive, scripts, backups),
  - the working SPP bridge and the patched vbtd, if already present.
- `mount -o remount,rw /` only while installing; `sync`;
  `mount -o remount,ro /` afterwards.

## 1. Extract the stock components (not in this package)

You need the unmodified vendor files to build/rollback:

- `liblinux-head-unit.so`: from the car's original backup or the rootfs
  image. Verify SHA-256
  `11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267`.
- `libreceiver-lib.so`, `AppProjection` (signed; do not patch on disk).
- `vbtd-51` stock (the SPP tap is a patch on top of it).

References from the validated car: pure v5 lib md5 `9236fb6e…`; relay
`beedf6e3…`; bridge `5c9e87c3…`; SPP tap `7be16555…`; connectable
tap `459d9147…` (buildable from the same stock file).

## 2. Build wifi1b

```sh
cd wifi1b
make -C src           # static wifi1b_daemon + wifi1b_qmlpatch
```

The source expects `../common/radio_owner.h` (provided at
`wifi1b/common/radio_owner.h` in this package),
`wifi1b/scripts/build_id.py` (provided) and
`src/carplay/cp_network.h` (provided).

Install (with backup, rootfs rw):

```sh
cp /rw_data/wifi1b/wifi1b_daemon /rw_data/wifi1b/wifi1b_daemon.bak
cp wifi1b/src/wifi1b_daemon /rw_data/wifi1b/wifi1b_daemon
chmod 755 /rw_data/wifi1b/wifi1b_daemon
# preserve /rw_data/wifi1b/config.conf, ssh/, status; install the unit if needed
cp wifi1b/config/wifi1b-daemon.service /etc/systemd/system/
systemctl daemon-reload
systemctl restart wifi1b-daemon.service
```

The daemon owns `wlan0`, serves HTTP on 8093, keeps status in
`/rw_data/wifi1b/status.json`, and provides SSH on 2224. Do not replace its
keys/config with package defaults.

## 3. Configure the AP

Import a full `wifi1b.txt` (sample in `wifi1b/config/wifi1b.txt.sample`):

```
ssid=<HOME_SSID>
psk=<HOME_PSK>
carplay_ssid=<AP_SSID>
carplay_psk=<AP_PSK>
carplay_band=5
carplay_channel=36
carplay_btaddr=<CAR_BT_MAC>
carplay_id=<CAR_BT_MAC>
```

`carplay_*` is wifi1b's AP naming; the same AP is used by Android Auto.
Place the file on the USB root (`/media/usb/wifi.txt`) and `POST /import`
(the UI “Import USB” does this), or write `/rw_data/wifi1b/config.conf`
before the daemon starts. The AP SSID/PSK are consumed by the daemon; the AP
script only re-imports the client SSID/PSK and the 5/36 band on each boot.

The daemon source `ap_start()` is the wpa_supplicant path; see `wifi1b/README.md`
for the 30 s first-5 fallback and the fast24 workaround.

## 4. Build the AA pure lib

```sh
cd gen5w-wireless-aa
AA_APP_AUTOSTART=1 python3 scripts/aa-lib/build_liblinux_aa_tcp.py \
    <STOCK_LIB> /tmp/liblinux_pure_v5.so
```

- The synthetic `DeviceInfo` in `liblinux_apphook.s` has the placeholder AA
  id `aabbccdd` (bytes in `dm_info_buf`) and `/tmp/aa_rf`. Replace it with the
  target phone's AA id (see the car log `mConnectedDeviceId`, or the phone's
  AA identity). The CID stub keeps the real BT/SPP id.
- The v5 build includes the cave hook, DM shutdown NOP, reinit/ignore and CID;
  the gate is **absent** in the final profile, so the apphook is disabled. The
  vendor startup creates the interface/TcpServer; the cave hook starts 5278.
- The build script checks the stock base SHA-256. The reference v5 md5 is
  `9236fb6e…`.

Install (rootfs rw, backup first):

```sh
cp /app/lib/liblinux-head-unit.so /rw_data/aa/liblinux_prev.so
cp /tmp/liblinux_pure_v5.so /app/lib/liblinux-head-unit.so.new
mv -f /app/lib/liblinux-head-unit.so.new /app/lib/liblinux-head-unit.so
sync
# after all installs: mount -o remount,ro /
systemctl restart ApplicationLauncher.service
```

Do not create `/rw_data/aa/aa_autostart_enable`; do not create
`/rw_data/aa/aa_sink_surface_id`.

## 5. Build/install helpers

```sh
gcc -O2 -static -o aa_relay  scripts/aa/aa_relay.c
gcc -O2 -static -o aaclient  scripts/aa/aaclient.c
gcc -O2 -static -o aaprobe   scripts/aa/aaprobe.c
cc -std=c11 -O2 -static -Wall -Wextra -Werror -o aa_spp_bridge \
   scripts/aa/aa_spp_bridge.c
```

`aa_spp_bridge.c` reads `carplay_ssid`/`carplay_psk` from
`/rw_data/wifi1b/config.conf` and the BSSID from
`/sys/class/net/wlan0/address` at startup. No AP PSK or BSSID is compiled in.

Install to `/rw_data/aa/` with backups:

```sh
cp -a scripts/aa/aa_ap_on_5g.sh scripts/aa/aa_boot_ap.sh \
      scripts/aa/aa_autostart.sh scripts/aa/aa_keepalive.sh \
      scripts/aa/aa_ap_off.sh scripts/aa/aa_car_state.sh /rw_data/aa/
chmod 755 /rw_data/aa/aa_*.sh
cp aa_relay aa_spp_bridge aaprobe aaclient /rw_data/aa/
chmod 755 /rw_data/aa/aa_relay /rw_data/aa/aa_spp_bridge \
          /rw_data/aa/aaprobe /rw_data/aa/aaclient
```

## 6. SPP bridge / vbtd tap / keepalive

The WPP handshake needs the patched `vbtd-51` SPP tap and the bridge:

- Build the tap from the stock `vbtd-51` (SHA-256
  `55e21d077082e97f56fb113a1d3b216c0f2e63aa02fc4cd754a6593bc6cec9e0`):

  ```sh
  mkdir -p /tmp/aa-deploy
  # SPP-only tap
  python3 scripts/vbtd/mkpatch.py <STOCK_VBTD_51> \
      /tmp/aa-deploy/vbtd-51-7be.patched /tmp/aa-deploy/vbtd-7be.blobs.sh
  # car-used connectable variant (7be + one 6-byte delta)
  python3 scripts/vbtd/build_connectable.py <STOCK_VBTD_51> \
      /tmp/aa-deploy/vbtd-51.patched /tmp/aa-deploy/vbtd.blobs.sh
  ```

  `7be16555…` restores `/run/iap2bt/{rx,tx}`. `459d9147…` is the
  connectable variant used on the validated car; it is exactly `7be16555`
  plus `41 0f b6 44 24 29` -> `b8 01 00 00 00 90` at `0x6ff5fd`.
  The tap exposes `/run/iap2bt/{rx,tx}`; without it stock vbtd drops SPP data.
- Put the artifacts on the car in `/tmp/aa-deploy/`:
  `vbtd-51.patched` (or `vbtd-51.spp-tap.patched` /
  `vbtd-51.spp-tap-connectable.patched`) and `aa_spp_bridge`.
- Run `scripts/aa/install_spp_tap.sh` on the car as root. It backs
  up the current `/tmp/vbtd`, installs the patched binary, restarts `vbtd`,
  reinstalls the `Android Auto` SPP listener, and starts the bridge +
  `aa_keepalive.sh`.
- `aa_keepalive.sh` re-registers the SPP listener and restarts the bridge
  after every vbtd restart; `aa_autostart.sh` starts bridge/keepalive. The
  `aa-bridge.service` unit runs `aa_autostart.sh` after `ApplicationLauncher`.
- Verify `/rw_data/aa/aa_spp.log` shows `WifiStartRequest`/
  `WifiInfoResponse` when the phone connects.

## 7. Install units and boot autostart

```sh
cp config/aa-bridge.service config/aa-pure-ap.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable aa-bridge.service aa-pure-ap.service
# rootfs back to ro
```

`aa-pure-ap.service` (After `aa-bridge`/wifi1b) runs `/rw_data/aa/aa_boot_ap.sh`;
the script waits for the API/core, starts `aa_ap_on_5g.sh`, and the watchdog
returns to client if no relay session appears in 5 min. The AP script starts
the relay only after 5180.

## 8. Phone and first test

- Pair the phone over Bluetooth; in Android Auto add the car for wireless
  connection (this persists; no USB warm-up).
- Make sure the phone's Wi-Fi is free to leave the home network and join the
  AP; use USB adb (or on-phone logcat) for logs.
- Reboot the HU. Expect:
  - AP at boot; AP start -> 5180 ~35 s; relay starts;
  - phone `10.42.0.10` accepted on `:5277`; core version/auth/video;
  - `ivi_errors=0` in `/tmp/aa_projection.err`;
  - no gate file; `aaprobe` shows `mGalReceiver=0` at idle.
- To stop/manage: switch the HU to `client` (UI/API) or run
  `/rw_data/aa/aa_ap_off.sh` when reachable; SSH returns on the home network.

## 9. Rollback/failsafe

- Restore the stock/vendor lib, bridge and vbtd from backups; `sync`;
  `mount -o remount,ro /`.
- Remove `/rw_data/aa/aa_autostart_enable` and
  `/rw_data/aa/aa_sink_surface_id` (keep gate/sink absent).
- `systemctl disable aa-pure-ap.service` or create
  `/rw_data/aa/aa_boot_ap_disable` to keep the AP off at boot.
- Switch wifi1b to `client`; verify `192.168.88.5` SSH.
- The USB recovery stick and the car UI client switch are the last resort.
- Do not patch the Broadcom driver/firmware; do not patch the signed
  `AppProjection` on disk.

## 10. Validation checklist

- [ ] stock base SHA-256 matches before the build.
- [ ] v5 lib installed; `ApplicationLauncher` restarted; listener `:5278`.
- [ ] gate absent at load (`apphook I P H` without `E`); sink file absent.
- [ ] wifi1b build/daemon; config AP 5/36; `wifi1b-daemon` running.
- [ ] SPP bridge/vbtd tap; `aa_keepalive`; `WifiStartRequest` in the bridge log.
- [ ] boot service enabled; AP script fast24+sleep2; relay after 5180.
- [ ] phone joins; `10.42.0.1:5277`; version/TLS/GAL; video; `ivi_errors=0`.
- [ ] 15-minute session; no relay/core close; `deinit` only at test end.
- [ ] rootfs `ro`; backups present; client/AP management tested.
