# Integration notes — AA path + an external Wi-Fi/AP daemon

This file answers the questions that come up when the native wireless-AA path
is integrated with a different Wi-Fi/AP daemon. It is deliberately explicit
about what is reproducible and what is not.

## Pinned inputs

| Input | Value |
|---|---|
| tested firmware | `NE_E.EUR.S5W_L.001.001.260128` (LG Standard GEN5 Wide, S5W_L, EU) |
| stock `liblinux-head-unit.so` | SHA-256 `11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267` |
| stock `vbtd-51` | SHA-256 `55e21d077082e97f56fb113a1d3b216c0f2e63aa02fc4cd754a6593bc6cec9e0` |
| stock `AppProjection` | MD5 `d84b3bcacd95a8069a3d1a9fa5c3ba75`, SHA-256 `8f0096bcc0734d4c9766c15bac54c42f302ed7057182c2573b5ac543913960e3` |

If your `AppProjection` hash differs, do not apply the `+0x91bb0` hook; the
offset/preimage is only valid for the pinned file.

## vbtd-51 SPP tap

The reproducible tap is `7be16555…`:

```sh
python3 scripts/vbtd/mkpatch.py \
    <STOCK_VBTD_51> \
    /tmp/aa-deploy/vbtd-51.patched \
    /tmp/aa-deploy/vbtd.blobs.sh
```

Verified SHA-256: `7be165556713dcd7529638a597fc735c0e28d00e1d689c388d4b8a397c8a91dc`.

It restores `/run/iap2bt/{rx,tx}` and is the tap consumed by
`scripts/aa/aa_spp_bridge.c`. `scripts/aa/aa_keepalive.sh` also calls
`ListenSPP` and `setConnectable=true`.

**`459d9147…`**: this is exactly `7be16555…` plus one 6-byte connectable
change at file offset `0x6ff5fd`:

```
41 0f b6 44 24 29   ->  b8 01 00 00 00 90
movzbl 0x29(%r12),%eax    mov $1,%eax; nop
```

It is in `VBTGapHandler::VBTGapWriteScanEnableReq`, after
`BSA_DmSetConfigInit`; the byte goes to the config struct at `0xc6(%rsp)`.
Forcing 1 keeps the controller connectable. Build it reproducibly with:

```sh
python3 scripts/vbtd/build_connectable.py \
    <STOCK_VBTD_51> \
    /tmp/aa-deploy/vbtd-51.patched \
    /tmp/aa-deploy/vbtd.blobs.sh
```

Verified SHA-256: `459d9147735a268fb05d225f8e6b4d268985057e553404d9f80cd5bb566e2282`.
`7be16555` alone also works with `aa_keepalive.sh` (`ListenSPP` +
`setConnectable=true`).

## Field integration pitfalls (three stacked causes)

An integrator bringing the same AA path onto their own Wi-Fi/AP daemon hit a
failure that looked like one AA bug but was three independent layers. Check
them in this order.

1. **SDP/AA record must be registered after vbtd is up.** Registering
   `ListenSPP` from an `LD_PRELOAD` constructor runs during vbtd's own startup
   and is lost when vbtd finishes initialising; the phone then discovers
   A2DP/AVRCP/HFP/MAP but never the AA UUID and never opens RFCOMM. Re-issue
   `ListenSPP` against the running vbtd from an external keepalive (this
   package: `aa_keepalive.sh`, which registers on every vbtd PID change) and
   keep `setConnectableAttribute true`.
2. **The firewall must accept TCP 5277 from the AP subnet.** With the stock
   `INPUT DROP`, the phone can join the AP and show "Connected via Android
   Auto" while no TCP session reaches the relay. `wifi1b` opens `5277` in its
   own `WIFI1B_APP_CP` chain; if you use another AP daemon, add the rule
   yourself. The core is on `127.0.0.1:5278` (loopback), so no inbound 5278
   rule is required.
3. **A black screen is usually the UI, not AA.** `AppHomeScreen` can crash on
   a null QML engine in its show path, and the app manager then never launches
   it; `weston` can abort on a pixman assert with the DRM backend (headless
   stays stable but frameless). Transport can be fully up while the screen
   stays black. Check `pidof AppHomeScreen`, the Weston log and the 4010
   surface before touching the AA path; restart the UI or reboot.
4. **A full launcher restart can black the 360 camera.** On the same platform
   a stock `ApplicationLauncher` restart alone took the camera down with no AA
   code loaded; a targeted AppProjection-only restart (app ID 110) did not.
   Use targeted restarts for install/restore, recover with a full reboot with
   AA disabled, and verify the camera before the next trial. Factory surface
   `4010` is the playerengine/GStreamer identity; do not invent a replacement
   surface ID.

Once 1 and 2 are fixed and the surface is up, the session connects and stays
up.

## Why this profile does not need `:5288`

The native-receiver projects (MurzzZ, NDG) enable the vendor's factory
`TcpServer :5288` from inside `AppProjection`. NDG's
`evidence/vbtd-aa-spp-gate.md` shows why it is closed on stock `260128`:
`PersistenceInterface::GetSupportWirelessAA()` is a stub returning 0, and
`DeviceManager::startTcpConnection()` is only reached after
`setWifiConnectionInfo()`.

This profile does not open `:5288` and does not ptrace the app. The patched
`liblinux-head-unit.so` brings the core's transport listener up on `:5278`;
the relay listens on `:5277` for the phone and connects to the core on `:5278`.
The phone therefore reaches the same core through a user-space relay. The
`GetSupportWirelessAA` stub and the factory `:5288` gate are irrelevant here.

Do not combine this with a native-receiver injector: two APs on `wlan0` and the
patched `vbtd`/`liblinux-head-unit.so` make byte-guarded hooks refuse by
design.

## liblinux-head-unit.so

The validated artifact is:

- MD5 `9236fb6e2c45598543e66ea10dcf3892`
- size `659456` bytes

The exact source snapshot that produced it was not preserved. The current tree
does **not** reproduce it bit-for-bit. On the owner's host (GCC 15.2.0,
GNU ld 2.46, Python 3.14.4, x86-64 Linux) the current tree produces:

| Build | MD5 |
|---|---|
| current source, original phone AA id | `fff56d4c…` |
| current source, placeholder AA id | `a538842c…` |
| current source with sink-id block removed | `ec4a5922…` |
| older `hkg_SCOURGE` apphook tree | `eaedf6f7…` |

Consequences:

- Do not claim the current source builds `9236fb6e`; it does not.
- The validated car used the `9236fb6e` artifact, not a current-tree build.
- If you build from the current source, treat it as a new build and re-validate
  it on the car. The optional sink-id relocation is inert only when
  `/rw_data/aa/aa_sink_surface_id` is absent.

## AppProjection hook

The first `LOAD` segment has `Offset == VirtAddr == 0`, so file offset
`0x91bb0` equals the hook VA. The 12-byte preimage at `+0x91bb0` is:

```
41 57 41 56 49 89 ce 41 55 49 89 d5
```

(`push r15; push r14; mov r14,r9; push r13; mov r13,r10`).

The apphook writes:

```
48 B8 <8-byte hook address> FF E0
```

(`movabs rax, imm64; jmp rax`) over those 12 bytes. The immediate is the cave
`app_hook`/`get_app_hook` target, not a fixed file offset.

## Sanitized 15-minute validation

Bundle: `test3_20261209T163755Z/aa_logbundle6` (owner's validation data, not
shipped in this repository).

Key values:

- `lib=9236fb6e2c45598543e66ea10dcf3892`
- `app_md5=d84b3bcacd95a8069a3d1a9fa5c3ba75`
- `sink_id_file=none`
- `listener5278=1`
- AP settled at `5180` (58 s in this run; the later fast24+sleep2 script
  reached 35 s)
- phone accepted at `t=2s`
- at `t=900s`: `relay_lines=101320 ivi_errors=0`
- final: `restoring client mode`, `final mode="mode":"client" after 2s`
- full relay log: 101,581 lines

Relay head:

```
aa_relay start (connect-on-accept)
listening on 5277 -> 5278
accept from 10.42.0.10:56040
connecting core
core connected
core n=10: 00 03 00 06 00 01 00 01 00 05
phone n=12: 00 03 00 08 00 02 00 01 00 07 00 00
core n=313: ... 16 03 01 ...
phone n=2383: ... 16 03 03 ...
```

Core:

```
[AA-Interface] init() windowID: 4010
[AA-Main] init()
[AA-VideoSinkBase] init() Primary Screen Resolution : width = 1920, height = 720
[AA-VideoSinkBase] addSupportedConfigurations() codec w: 1920, h: 1080
[AA-InputSource] init()
[AA-AudioSinkBase] init() mStreamType : 3 (MEDIA)
[AA-AudioSinkBase] init() mStreamType : 1 (GUIDANCE)
[AA-AudioSourceBase] init()
[AA-TransportBase] init() ... set TCP transport
CALLBACK_VERSION_RESPONSE, major : 1, major : 7
CALLBACK_SERVICE_DISCOVERY_REQUEST
CALLBACK_AUDIO_FOCUS_REQUEST
CALLBACK_VIDEO_SETUP
[AA-VideoSinkBase] stopRendering()
[AA-Main] deinit() Start
```

SPP/WPP excerpt (same bridge/firmware, earlier capture; the 15-minute bundle
did not include the SPP log):

```
aa_spp_bridge start
marker ev=0xf0 arg=1 ch=11
aa: WifiStartRequest ch=11 ip=10.42.0.1 port=5277
rx ch=11 len=4: 00 00 00 02
aa: message id=2 total=0
aa: WifiInfoResponse ch=11 ssid=IONIQ5-AP
rx ch=11 len=6: 00 02 00 07 18 00
aa: message id=7 total=2
rx ch=11 len=6: 00 02 00 06 08 00
aa: message id=6 total=2
```

This is `WifiVersionRequest → VersionResponse → WifiInfoRequest/Response →
StartRequest → ConnectStatus`, after which the phone connects to
`10.42.0.1:5277` (relay) and the core is on `127.0.0.1:5278`.

## Rollback

The test ended with `restoring client mode` / `final mode="mode":"client"`.
Full car-side rollback:

```sh
/rw_data/aa/aa_car_state.sh restore-stock
# or manual:
rm -f /rw_data/aa/aa_autostart_enable /rw_data/aa/aa_sink_surface_id
kill $(pidof aa_relay) 2>/dev/null
/rw_data/aa/aa_ap_off.sh
cp /rw_data/aa/liblinux_prev.so /app/lib/liblinux-head-unit.so
sh /rw_data/aa/rollback_spp_tap.sh
sync
mount -o remount,ro /
systemctl restart ApplicationLauncher.service
```

Check stock hashes, `mode=client`, SSH on `192.168.88.5`, rootfs `ro`, and
that `aa_autostart_enable`/`aa_sink_surface_id` are absent.

No PSK, SSH key, or phone log is included in this file.
