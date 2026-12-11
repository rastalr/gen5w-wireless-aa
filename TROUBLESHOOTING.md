# Troubleshooting — field failures and fixes

## A. AA video dies with `ivi_application@8: error 1: surface_id is already assigned`

Symptom in `/tmp/aa_projection.err`:

```
ivi_application@8: error 1: surface_id is already assigned by another app
request could not be marshaled: can't send file descriptor ... Broken pipe
[AA-Main] deinit() Start
```

The phone sees `ProjectionErrorCode=3, detail=52, io error` and retries.

Cause: `mfxsink` hardcodes `ivi-surface-id=4010` and the Qt QML window /
surface-id pool already owns it, usually left over from an aborted/crashed
session. The AA transport/TLS is fine.

Fixes:

1. **Full reboot of the HU.** This is the reliable reset. Restarting only
   `AppProjection` does not release the surface.
2. **Gate absent at load.** Create no `/rw_data/aa/aa_autostart_enable`;
   load `AppProjection` with `app_enable=0` (apphook log `I P H`, no `E`).
   A gate-present load creates an extra interface/surface and re-triggers the
   conflict.
3. Repeated sessions in one boot can leave a stale surface/TcpServer list;
   reboot/ignition between pure sessions.

Field note from the same `260128` platform: `4010` is the factory
`playerengine`/GStreamer identity, separate from AppCamera (`2080`),
AppEarlyCamera (`5000`) and the AppProjection Qt surface (`2110`). A collision
is therefore more likely a duplicate video-sink start or an unreleased
playerengine surface than a direct camera-ID clash. Do not pick a replacement
ID. Also do not use a full `ApplicationLauncher` restart as a workaround: a
full launcher restart alone has blacked the 360 camera on stock, while a
targeted AppProjection-only restart (app ID 110) kept AppCamera,
AppEarlyCamera, AppHomeScreen, AppLauncher and Weston alive. Recover a black
camera with a full reboot, AA disabled, and verify it before the next trial.

## B. `AppProjection` restart leaves `listener5278=0` / AA never starts

With the gate absent, a restart in client mode may not start the vendor AA
core/TcpServer until a phone/BT projection request. `aaprobe` shows no object
or `mGalReceiver=0`, the relay cannot connect to `:5278`.

Fix: reboot/ignition (vendor boot path starts the core). Alternatively,
restart while the phone is connected/requesting projection and verify
`listener5278=1` before the AP test. Do not rely on a gate-present apphook for
this; it reintroduces the surface conflict.

## C. AP stays on 2437 / no 5 GHz after the retry

The daemon `ap_start()` first tries the configured band, waits up to 30 s,
then falls back to 2.4. The external retry to 5 GHz **requires `import5`
(5/36) before `/carplay/restart`**. If the retry runs without the import, the
AP remains `final=2437` and the relay never starts (the relay starts only at
>=5000).

- Use the final `aa_ap_on_5g.sh` (fast24+sleep2): initial `import24`, then
  `import5` + `/carplay/restart`.
- Check `/rw_data/aa/ap_5g_retry.log`: expect `first=2437 ... final=5180`.
  `final=2437` means the import/restart path is wrong.
- The driver AP bring-up remains ~15–20 s.

## D. Boot is slow (~70 s to 5180)

The first AP attempt is 5 GHz, `ap_wait_ready` waits 30 s, then falls back to
2.4 and retries. The fast24+sleep2 script starts 2.4 first (quick), then
`import5`/restart to 5; measured 35 s. The remaining time is the Broadcom AP
bring-up; do not patch driver/firmware.

## E. Phone does not connect to `10.42.0.1:5277`

Check in order:

1. AP is 5180 (`ap_frequency` in `status.json`; `ap_5g_retry.log` final).
2. Firewall accepts TCP 5277 from the AP subnet. The stock `INPUT` policy is
   DROP: check `iptables -S INPUT` and `iptables -S WIFI1B_APP_CP`. wifi1b
   opens 5277 when the AP starts; with another AP daemon add the rule. The
   core `:5278` is loopback-only and needs no inbound rule.
3. Relay is running and listening: `pidof aa_relay`,
   `grep :149D /proc/net/tcp`; `/tmp/aa_relay.log` shows `listening on
   5277 -> 5278`.
4. Phone actually joined `IONIQ5-AP` and got `10.42.0.10`; no wireless adb
   pinned to the home Wi-Fi. Use USB adb or on-phone logcat.
5. On phone accept, the relay log should show `accept from 10.42.…`,
   `core connected`; then the core log `init()`, `VERSION_REQUEST`.
6. If the relay logs `core connect failed`, the core listener is down
   (`listener5278=0`); reboot/ignition (see B).
7. If `accept`/`core connected` but no `VERSION_REQUEST`, check the core log
   and `aaprobe` (`mGalReceiver`, `mTransport`); the core may be warm/stale.

## F. SSH `192.168.88.5` is gone

The car is in AP mode (or the AP did not return to client). Options:

- switch the HU to `client` from the car UI/API (or run
  `/rw_data/aa/aa_ap_off.sh` when reachable);
- AP-side SSH `10.42.0.1:2224` if the firewall allows it;
- USB `usb0` SSH / the recovery stick;
- wait for the boot watchdog: if no relay session (`core connected`) in
  `/tmp/aa_relay.log` within 5 min, `aa_boot_ap.sh` calls `aa_ap_off.sh`.
- Disable the boot AP for maintenance: create
  `/rw_data/aa/aa_boot_ap_disable` or
  `systemctl disable aa-pure-ap.service`.

## G. The watchdog returns to client although AA is working

The watchdog checks `core connected` in `/tmp/aa_relay.log`. If the AP is
being torn down while a session works, verify the installed
`aa_boot_ap.sh` contains that check and that the relay actually logs
`core connected` on accept.

## H. `cat: -: Connection reset by peer` in the AP log

The AP script's `post()` writes HTTP over `/dev/tcp/127.0.0.1/8093` and
`cat <&3`; the daemon closes the connection, so `cat` prints this after a
successful POST. It is benign if `ap_5g_retry.log`/`status.json` show the
expected mode/frequency.

## I. Phone log / adb setup

- Wireless adb on the home Wi-Fi can keep the phone on the home network and
  prevent the AP join. Prefer USB adb (the phone can still use wireless AA)
  or an on-phone logcat file:
  `logcat -f /sdcard/aa.log -r 8192 -n 10`.
- For a 15-min test, start the capture before the phone switches Wi-Fi and
  pull it after; do not stop it early if you need the full timeline.
- Useful tags: `GH.WIRELESS*`, `GH.WPP*`, `CAR.SETUP.WIFI`,
  `CAR.GAL.SECURITY.LITE`, `CAR.GAL.GAL.LITE`, `ProjectionError`.

## J. `mount: / is busy`

A process holds a file on `/`; after installs, `sync`, stop/restart the
relevant service, and retry `mount -o remount,ro /`. A reboot also restores
the fstab read-only state. Do not leave the rootfs `rw` long-term.

## K. Diagnostics useful on the car

- `aaprobe <AppProjection pid>` — vptr scan, `mGalReceiver`, `mTransport`,
  DeviceManager, Controller vptr.
- `aaclient HOST PORT SECONDS [-r HEX]` — loopback AA client.
- `/tmp/aa_relay.log` — relay accepts/core/close/dedupe.
- `/tmp/aa_projection.err` — AA core log.
- `/tmp/aa_boot_ap.log`, `/rw_data/aa/ap_5g_retry.log` — boot AP timing.
- `/rw_data/aa/aa_spp.log`, `keepalive.log`, `wifi1b/daemon.log`.
- `status.json`, `/proc/net/tcp`, `pidof`, `systemctl status`.

## L. Normal phone reconnect after one drop (same boot)

In the same HU boot, AA can drop once and work again after reconnecting the
phone; the AP/relay stayed up. This is not the hard failure case:

- keep the AP up (watchdog sees `core connected`); let the phone reconnect;
- the relay is connect-on-accept and the v5 lib handles the new accept;
- if AA does not return, check `listener5278`/the core; restart the AP/core;
- reboot only for a stale 4010 surface or a core that did not start after an
  `AppProjection` restart (gate absent).

## M. Screen stays black although transport is up

This is normally the home screen, not AA:

- `AppHomeScreen` can crash on a null QML engine in its show path; the app
  manager then never launches it. Check `pidof AppHomeScreen`, `ps` and its
  log for a crash/restart loop.
- `weston` can abort on a pixman assert with the DRM backend; headless output
  stays stable but frameless. Check the Weston log and
  `dmesg | grep -i pixman`.
- AA can be fully connected meanwhile: the relay shows `core connected`, the
  core log reaches `VIDEO_SETUP`, and `listener5278=1`.

Check the UI first, then restart the UI/`AppProjection` or reboot. Do not
reinstall the AA path because of a black screen.

## N. 360 camera stays black after a launcher restart or an AA trial

Field report from the same `260128` platform: with stock hashes verified, no AA
runtime and no gate, one full `ApplicationLauncher` restart reproduced a black
360 camera view; the owner could still exit to Home. AppCamera, AppHomeScreen
and AppProjection had new PIDs; Weston and the boot ID were unchanged. A
targeted AppProjection-only restart (app ID 110) replaced only AppProjection
and the camera worked normally. This makes the launcher-restart path, not AA
transport, the prime suspect.

Procedure:

1. Stop AA work and reboot the HU with AA disabled.
2. Verify the 360 camera on the stock boot before any AA trial.
3. For install/restore use a targeted AppProjection restart (app ID 110), not
   a full `ApplicationLauncher` restart.
4. Record PIDs and the boot ID across the operation: AppCamera,
   AppEarlyCamera, AppHomeScreen, AppLauncher, Weston, AppProjection.
5. If the camera is still black on a clean stock boot, investigate it as a
   separate stock/UI issue before resuming AA.

## O. Activating a new `wifi1b_daemon`

Do not `systemctl restart wifi1b-daemon` over the client-mode Wi-Fi link. On
2026-12-11 the restart dropped `wlan0` and the daemon took about five minutes
to reassociate (17:51 → 17:56); SSH was gone for the whole window and looked
like a hard failure.

Safe procedure:

1. Copy the new binary to `/rw_data/wifi1b/wifi1b_daemon.new` and verify its
   SHA-256.
2. Reboot the head unit (or swap while the AP is up, never while SSH depends on
   client mode).
3. After boot verify `sha256sum /rw_data/wifi1b/wifi1b_daemon`, that the
   service is active, `mode=client`, and the DHCP address.
4. Keep `/rw_data/wifi1b/wifi1b_daemon.pre-<UTC>` until the new build is
   validated.

The guarded swap helper (`/rw_data/aa/wifi1b_swap_daemon.sh`) refuses
`mode=client` unless `/rw_data/aa/wifi1b_swap_allow_client` exists.
