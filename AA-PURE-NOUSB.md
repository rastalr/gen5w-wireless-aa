# AA pure no-USB — architecture and reproduction

Goal: wireless Android Auto on the Gen5W head unit **without a USB warm-up**
and without a dongle. The phone uses its wireless-AA/WPP flow; the car's AA
core is driven by the first TCP accept.

## 1. Data path

```
Phone (AA, TCP client)
  -> 10.42.0.1:5277        aa_relay (plaintext)
  -> 127.0.0.1:5278        AppProjection / stock AA core (TcpServer)
       plaintext AA version exchange
       then TLS: core is TLS client, phone is TLS server
       GAL services/channels, video/audio/input
```

- The relay listens on `:5277` **immediately** and connects to the core only
  when the phone connects (`connect-on-accept`). This is important: the stock
  transport treats an early non-blocking read with no data (`EAGAIN`) as a
  fatal connection error, so a pre-connected core dies before the phone can
  answer `VERSION_REQUEST`.
- The relay suppresses consecutive duplicate AA frames (the core can emit
  `VERSION_REQUEST` twice).
- The AP is the phone's Wi-Fi network; WPP/SPP over Bluetooth delivers the
  AP SSID/PSK and the `10.42.0.1:5277` endpoint to the phone.

## 2. Head-unit components

- Stock `AppProjection` / `libreceiver-lib` / signed app binary. Do not patch
  the signed app on disk.
- Patched `liblinux-head-unit.so` (the "v5 pure" build):
  - `0x4D9D3` (`call DeviceManager::start`) redirected into the cave: create
    and start `TcpServer` on `0.0.0.0:5278`; a timer hook re-creates it;
  - `DeviceManager::shutdown` call at `0x4AFF4` replaced by NOPs, so the
    listener survives `CAndroidAutoMain::deinit()`;
  - `CAndroidAutoMain::init(type)` "already started" branch redirected to a
    reinit stub; a fresh accept can replace a warm session; a repeated HMI
    init returns success without disturbing a live session;
  - CID keep-alive stub (`connected_id_stub`) so a wireless accept does not
    erase the connected device id;
  - apphook/shim (`setBTConnectInfo`) and synthetic `DeviceInfo` from
    `liblinux_apphook.s`/`liblinux_appshim.c`. **The final pure profile loads
    with the gate file absent**, so `app_enable=0` and the apphook stays out
    of the way. The vendor startup creates the interface/TcpServer; the cave
    hook starts the port.
- User-space helpers in `/rw_data/aa`:
  - `aa_relay` (source `scripts/aa/aa_relay.c`): `:5277` -> `:5278`,
    connect-on-accept, dedupe;
  - `aa_spp_bridge` (source `scripts/wifi1b/src/aa_spp_bridge.c`): SPP-tap
    bridge for the WPP handshake; it reads the AP SSID/PSK from the wifi1b
    config and the BSSID from `wlan0` at startup;
  - patched `vbtd-51` with the SPP tap (`/run/iap2bt/{rx,tx}`), built with
    `scripts/vbtd/mkpatch.py` from stock `vbtd-51`, and
    `aa_keepalive.sh`/`aa_autostart.sh` to re-register the SPP listener and
    restart the bridge after `vbtd` restarts;
  - `aa_ap_on_5g.sh` (fast24+sleep2): AP bring-up + relay start;
  - `aa_boot_ap.sh` + `aa-pure-ap.service`: boot autostart/watchdog.

## 3. Build the pure lib

The build needs the **stock** `liblinux-head-unit.so`; it is not in this
package. Extract it from the car/rootfs or a known backup before changes.
The build script checks the base SHA-256
`11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267`.

```sh
# from the package root; STOCK = path to the stock vendor lib
AA_APP_AUTOSTART=1 python3 scripts/aa-lib/build_liblinux_aa_tcp.py \
    "$STOCK" /tmp/liblinux_pure_v5.so
```

- `AA_APP_AUTOSTART=1` includes the apphook/shim. The final profile still
  loads with the gate file absent, so the apphook is inert.
- The reference v5 artifact md5 is `9236fb6e…`; the build is source-based and
  may not be bit-identical.
- The synthetic `DeviceInfo` in `liblinux_apphook.s` contains the placeholder
  AA device id (`aabbccdd` bytes in `dm_info_buf`) and the RFCOMM path
  `/tmp/aa_rf`. For another phone, replace the AA device id; the CID stub
  otherwise keeps the actual BT/SPP id. The apphook is disabled in the final
  gate-absent profile, but the shim is still linked.

## 4. Build the relay/tools

```sh
gcc -O2 -static -o aa_relay  scripts/aa/aa_relay.c
gcc -O2 -static -o aaclient  scripts/aa/aaclient.c
gcc -O2 -static -o aaprobe   scripts/aa/aaprobe.c
```

`aaclient` is a loopback test client (`HOST PORT SECONDS [-r HEX]`).
`aaprobe` is a read-only `/proc/<pid>/mem` inspector for
`CAndroidAutoMain`/`GalReceiver`/transport.

## 5. AP + relay + boot

- `scripts/aa/aa_ap_on_5g.sh` is the final fast24+sleep2 script:
  1. `import24` (2.4 GHz/ch6), `POST /mode?value=carplay`; the AP comes up
     quickly on 2.4;
  2. `import5` (5 GHz/ch36), `POST /carplay/restart`; the second start is
     warm and reaches 5180;
  3. after `f2 >= 5000`, start `aa_relay`;
  4. final `import5` keeps 5/36 persisted.
- `scripts/aa/aa_boot_ap.sh` waits for the wifi1b API (and the AA core),
  starts the AP script, and a detached watchdog returns to `client` if no
  pure relay session (`core connected` in `/tmp/aa_relay.log`) appears in
  5 minutes.
- `config/aa-pure-ap.service` (`After=aa-bridge.service wifi1b-daemon.service`)
  runs the boot script. `config/aa-bridge.service` starts
  `aa_autostart.sh` (SPP bridge + keepalive).
- Final state: gate file absent, sink-id file absent, rootfs `ro`.

## 6. Phone side

- phone / Android Auto: the car is present under wireless AA; no USB
  warm-up is used for the pure path.
- Bluetooth paired; the phone must be free to leave the home Wi-Fi and join
  `IONIQ5-AP`. Wireless adb pinned to the home network can prevent the AP
  join; use USB adb or on-phone logcat (`logcat -f /sdcard/… -r … -n …`) if
  you need phone logs.
- The phone connects to `10.42.0.1:5277`; the core sends `VERSION_REQUEST`
  (`00 03 00 06 00 01 00 01 00 05`); the phone answers `VERSION_RESPONSE`
  (`00 03 00 08 00 02 00 01 00 07 00 00`), then TLS.

## 7. Validation and known failure modes

- 4-minute and 15-minute pure sessions were validated after a clean boot:
  video 1920x1080, audio/input, no `ivi_application` errors, one relay accept,
  no reconnects.
- **IVI surface 4010**: the mfxsink pipeline hardcodes `ivi-surface-id=4010`;
  the Qt QML window / surface-id pool can already own 4010. The failure is
  `ivi_application@8: error 1: surface_id is already assigned by another app`
  -> `Broken pipe` -> `deinit`.
  - A **full reboot** clears the stale surface. Restarting only
    `AppProjection` is not enough.
  - With the gate absent at load, the 15-minute session worked (no extra
    apphook interface/surface).
- **Gate present at load** (`app_enable=1`) creates an extra interface/surface
  and reintroduces the conflict. Keep the gate absent.
- **App restart with gate absent**: the vendor core/TcpServer does not start
  until the phone/BT request; a restart in client mode can leave
  `listener5278=0` and AA never starts. A reboot/ignition is reliable.
- **Repeated sessions in one boot**: a normal phone/AA reconnect can recover
  after a drop; the AP/relay stayed up. The TcpServer can keep stale entries
  (`listener5278=3`); if AA does not return, reboot/ignition. A stale IVI
  surface still requires a reboot.
- **First 5 GHz AP start**: the wifi1b daemon tries 5 GHz and waits up to
  30 s before the 2.4 fallback. The fast24 script avoids that wait; see
  `WIFI1B.md`.

## 8. Rollback/management

- Restore the stock/vendor lib, bridge and vbtd from backups; remount `ro`.
- `aa_car_state.sh restore-stock` removes the gate/sink/relay, switches to
  client and remounts `ro`; `install-lib` handles a lib swap with backup.
- `aa_boot_ap_disable` skips the boot AP; `systemctl disable aa-pure-ap`
  disables the service.
- The USB recovery stick and the car UI's client mode are the failsafe.
