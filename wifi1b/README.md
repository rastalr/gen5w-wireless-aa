# wifi1b — source, AP automation, fast boot

`wifi1b` is the WiFi/AP daemon for the Gen5W head unit. It owns `wlan0`,
replaces the vendor ConnMan WiFi backend with a static `wpa_supplicant`
AP/client recipe, its own DHCP server/client, a key-only dropbear on **2224**,
and an HTTP control API on **8093**. The pure-AA profile uses its AP mode to
bring up `IONIQ5-AP` on 5 GHz and the connect-on-accept relay.

`carplay_*` config keys and `/carplay/*` API paths are wifi1b's AP naming;
the same AP carries Android Auto.

## 1. Source layout in this package

```
wifi1b/
  src/
    wifi1b_daemon.c        daemon, HTTP API, apply worker
    wifi1b_backend.inc     AP/client backend (ap_start, wpa, DHCP, probes)
    wifi1b_qmlpatch.c      additive QML UI patcher
    Makefile               builds wifi1b_daemon + wifi1b_qmlpatch (static)
    carplay/cp_network.h   read-only AP network parsers (daemon include)
  common/radio_owner.h     required by wifi1b_daemon.c
  scripts/build_id.py      required by src/Makefile
  qml/AppHomeScreen/qml_eco3.0/HomeScreen/Wifi1bPage.qml
  qml/AppHomeScreen/qml_eco3.0/component/Wifi1bButton.qml
  qml/AppHomeScreen/qml_eco3.0/component/Wifi1bSwitch.qml
  qml/AppHomeScreen/qml_eco3.0/component/Wifi1bTile.qml
  config/wifi1b-daemon.service
  config/60-wifi1b-foreground.conf, config/60-connman-nodevice.conf
  config/wifi1b.txt.sample
  assets/README.md         icons are not shipped (text-only)

```

The daemon source uses `../common/radio_owner.h`; from
`wifi1b/src` this resolves to `wifi1b/common/radio_owner.h` in this
package. `src/Makefile` also calls `../scripts/build_id.py`
(`wifi1b/scripts/build_id.py`) and includes `carplay/cp_network.h`.

Build the daemon/qmlpatch:

```sh
cd wifi1b
make -C src
# outputs src/wifi1b_daemon and src/wifi1b_qmlpatch (static)
```

## 2. AP modes and HTTP API

- HTTP control port **8093**; status file `/rw_data/wifi1b/status.json`.
- `POST /mode?value=client` — client/station mode (home WiFi, SSH).
- `POST /mode?value=carplay` — AP mode.
- `POST /import` — import `/media/usb/wifi.txt` (or `/media/usb/wifi`);
  updates the running config without activating a mode.
- `POST /carplay/restart` — restart only the AP (used for the 2.4 -> 5 GHz
  retry).
- `carplay_band`: `2.4`, `5` or `auto` (parsed to `cp_band` 1/2/0;
  default `cp_band=2`, `cp_channel=36`).
- Config file: `/rw_data/wifi1b/config.conf`; sample:
  `wifi1b/config/wifi1b.txt.sample`.
- The AP SSID/PSK/band/channel/btaddr/id are in the config. Use your own
  values; the package contains no PSK.

## 3. Why the first AP start is slow (source finding)

In `wifi1b_backend.inc`, `ap_start()`:

1. stops DHCP/wpa_supplicant, flushes the interface, sets the Broadcom CLM
   country (`wl -i wlan0 country AZ`), prepares the AP identity;
2. `for attempt in 0..1`:
   - attempt 0 uses the configured band (5 GHz/ch36 by default);
   - writes the AP config, brings the interface up, starts wpa_supplicant,
     assigns `10.42.0.1`, then `ap_wait_ready()` polls for up to **30 s**
     (`deadline = now + 30000`) for three consecutive `AP_READY` probes;
   - if not ready: logs `AP stage=start-attempt` and retries;
   - attempt 1 forces `cp_band=1`, `cp_channel=6`, saves config and logs
     `CarPlay AP: retrying on 2.4 GHz channel 6`.

At boot the first 5 GHz attempt typically does not become ready (`freq=0`,
`channel=0` in the `AP stage=start-attempt` line); the daemon falls back to
2.4, then the AP is warm and a `/carplay/restart` with 5/36 succeeds. That
30 s failed-5 wait is the boot delay. The `wifi1b_daemon.c` also has
a connmanctl tether path with a 2.4 fallback, but the pure profile uses the
backend `ap_start` path.

## 4. Fast24+sleep2 AP script (validated 35 s)

`scripts/aa/aa_ap_on_5g.sh` avoids the 30 s failed-5 wait without patching the
daemon:

1. `import24` (2.4 GHz/ch6) before `POST /mode?value=carplay`; the AP comes up
   quickly on 2.4;
2. `idle`, `sleep 2`, `f1` (expects 2437);
3. `import5` (5/36) + `POST /carplay/restart`; the AP is warm, the 5 GHz
   restart succeeds;
4. `idle`, `sleep 2`, `f2`; if `f2 >= 5000`, start `aa_relay`;
5. final `import5` keeps 5/36 persisted.

Measured: AP start -> 2.4 ~20 s, 5 GHz restart ~15 s, total **35 s** to
5180. The remaining time is the Broadcom AP bring-up, not script waits.

## 5. Boot autostart (AP + relay + AA)

- `config/aa-pure-ap.service`:
  - `After=aa-bridge.service wifi1b-daemon.service`;
  - `ExecStart=/rw_data/aa/aa_boot_ap.sh` (oneshot, background).
- `scripts/aa/aa_boot_ap.sh`:
  - waits up to 120 s for `/rw_data/wifi1b/status.json` and the HTTP API;
  - waits up to 90 s for the AA TcpServer listener (`:5278` = `:149E`);
  - starts `aa_ap_on_5g.sh` in the background;
  - starts a detached watchdog: if no `core connected` in
    `/tmp/aa_relay.log` after 5 minutes (and no AP client/AA session), calls
    `aa_ap_off.sh` to return to client.
- `config/aa-bridge.service` runs `aa_autostart.sh` (SPP bridge + keepalive)
  after `ApplicationLauncher`.
- Disable/enable:
  - `/rw_data/aa/aa_boot_ap_disable` — the boot script exits immediately;
  - `systemctl disable aa-pure-ap.service` — no AP at boot;
  - `systemctl enable aa-pure-ap.service` — restore.

When the AP is up, `192.168.88.5` is not available. Manage via:
- switch the HU to `client` (car UI/API) and use the home-network SSH;
- AP-side SSH `10.42.0.1:2224` if the firewall allows it;
- the USB recovery stick / `usb0` SSH;
- `aa_ap_off.sh` (POST `/mode?value=client`) when reachable.

## 6. AA/WPP bridge (separate)

The Android Auto SPP/WPP bridge is **not part of the wifi1b package**. It
lives with the AA stack:

- `scripts/aa/aa_spp_bridge.c`
- patched `vbtd-51` and `scripts/vbtd/mkpatch.py`
- `scripts/aa/aa_autostart.sh` / `aa_keepalive.sh`

See `../AA-PURE-NOUSB.md` for the bridge, WPP and AP-credential flow.

## 7. Deploy/verify (daemon)

1. Back up `/rw_data/wifi1b/wifi1b_daemon`, `config.conf`, `status.json`,
   service and UI.
2. Build `src/wifi1b_daemon`; install to `/rw_data/wifi1b/wifi1b_daemon`
   (mode 755); sync. Keep the previous binary for rollback.
3. Ensure `/rw_data/wifi1b/` config/SSH/keys are preserved; install
   `wifi1b/config/wifi1b-daemon.service` if needed; `systemctl daemon-reload`;
   restart `wifi1b-daemon`.
4. Import the AP/client config (`/media/usb/wifi.txt` or `/import`); verify
   `/rw_data/wifi1b/status.json` (`mode`, `carplay_band/channel`, `http`).
5. Run `aa_ap_on_5g.sh` manually once and verify AP 5180 + relay; then enable
   the boot service.
6. Keep the sample placeholders; never commit a real PSK.

## 8. Logging and AP client count

- `daemon.log` and `wpa_supplicant.log` are capped at 1 MiB. At the cap the
  daemon copies the segment to `<path>.1`, then truncates in place; the drive
  logger collects both. Older builds truncated in place and could lose the
  whole drive window.
- The dhd driver answers `iw dev wlan0 station dump` with an empty body, so
  `ap_clients` falls back to complete ARP entries on `wlan0`. A DHCP lease
  alone is not proof of a connected client, but `ap_clients=0` with a live
  lease is not authoritative either.
- The AP firewall opens TCP 5277 (AA relay) in its owned `WIFI1B_APP_CP`
  chain. The AA core stays on `127.0.0.1:5278`, so it needs no inbound rule.

## 9. Validation/limits

- Boot autostart: AP up at boot, relay after 5180, phone AA automatically;
  AP start->5180 = 35 s; 15-minute AA session stable.
- The AP is 2.4 briefly (bring-up) then 5 GHz; the phone may see the 2.4 AP
  and retry; the relay starts only after 5 GHz, so no AA on 2.4.
- A normal phone/AA reconnect in one boot can recover; the relay stays
  connect-on-accept and the AP can stay up. If the TcpServer has stale
  entries or the IVI surface is stale, reboot/ignition.
- The Broadcom driver AP bring-up (~15–20 s per band) is the floor; do not
  patch the driver/firmware.
