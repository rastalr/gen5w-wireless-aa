# Manifest — what is in the package, what is not

Validated target: Hyundai Ioniq 5 Gen5W S5W_L, EU firmware
`NE_E.EUR.S5W_L.001.001.260128` (LG Standard GEN5 Wide, x86-64, Linux
4.1.27-abl). Hashes/offsets are pinned to this firmware.

This package is **text only**. It contains no `.so`, ELF, `.zip`, `.gz`,
patched binaries, signing material, SSH private keys, AP PSK, or phone logs.
The archive itself is a transport container; its contents are docs, scripts
and source.

## Included

```
README.md
AA-PURE-NOUSB.md
wifi1b/README.md
DEPLOY.md
TROUBLESHOOTING.md
MANIFEST.md
REPRODUCIBILITY.md
INTEGRATION.md

wifi1b/
  src/wifi1b_daemon.c           daemon, HTTP API, apply worker
  src/wifi1b_backend.inc        ap_start / AP fallback / wpa/DHCP
  src/wifi1b_qmlpatch.c         additive QML UI patcher
  src/Makefile                  builds wifi1b_daemon + wifi1b_qmlpatch
  src/carplay/cp_network.h      header required by wifi1b_daemon.c
  common/radio_owner.h          required by wifi1b_daemon.c
  scripts/build_id.py           required by src/Makefile
  qml/AppHomeScreen/qml_eco3.0/HomeScreen/Wifi1bPage.qml
  qml/AppHomeScreen/qml_eco3.0/component/Wifi1bButton.qml
  qml/AppHomeScreen/qml_eco3.0/component/Wifi1bSwitch.qml
  qml/AppHomeScreen/qml_eco3.0/component/Wifi1bTile.qml
  config/wifi1b-daemon.service
  config/60-wifi1b-foreground.conf, config/60-connman-nodevice.conf
  config/wifi1b.txt.sample
  assets/README.md              icons are not shipped (text-only)

scripts/aa/
  aa_ap_on_5g.sh                final fast24+sleep2 AP script
  aa_boot_ap.sh                 boot AP + 5-min watchdog
  aa_autostart.sh               SPP bridge + keepalive startup
  aa_keepalive.sh               ListenSPP re-register / bridge restart
  aa_ap_off.sh                  switch wifi1b back to client
  aa_car_state.sh               status / install-lib / restore-stock
  aa_relay.c                    :5277 -> :5278 connect-on-accept relay
  aaclient.c                    loopback AA test client
  aaprobe.c                     read-only AA core inspector
  aa_spp_bridge.c               SPP-tap bridge (runtime AP config/BSSID)
  install_spp_tap.sh            install patched vbtd + bridge + keepalive
  rollback_spp_tap.sh           restore stock vbtd and stop the bridge

scripts/aa-lib/
  liblinux_aa_tcp.s             cave hooks, reinit/teardown, CID
  liblinux_apphook.s            apphook/shim + synthetic DeviceInfo
  liblinux_appshim.c            DT_INIT, env/sink-id patch (inert final)
  liblinux_cave.ld              cave linker script
  build_liblinux_aa_tcp.py      stock-base patcher/builder

scripts/vbtd/
  mkpatch.py                    vbtd-51 SPP-tap patch builder
  build_connectable.py          builds 459d9147 (7be + connectable delta)
  cave.s                        SPP-tap cave (linked at 0x490ec1)
  README.md, COPYING            attribution and GPL-3.0-or-later

config/
  aa-pure-ap.service
  aa-bridge.service

```

## Intentionally not included (build/extract yourself)

| Artifact | Reference | How to get it |
|---|---|---|
| Stock `liblinux-head-unit.so` | SHA-256 `11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267` | car/rootfs original or backup |
| Pure v5 lib | md5 `9236fb6e…` | build from source + stock base |
| `aa_relay` | md5 `beedf6e3…` | `gcc -O2 -static` |
| `aa_spp_bridge` | md5 `5c9e87c3…` (reference) | build from source; reads AP config at runtime |
| patched `vbtd-51` (SPP tap) | sha256 `7be16555…` | `python3 scripts/vbtd/mkpatch.py` from stock `vbtd-51` |
| final connectable tap | sha256 `459d9147…` | `python3 scripts/vbtd/build_connectable.py` from stock `vbtd-51` |
| `wifi1b_daemon` | local build | `make -C wifi1b/src` |
| `aaprobe`, `aaclient` | local build | gcc static |
| `AppProjection` | md5 `d84b3bcacd95a8069a3d1a9fa5c3ba75` / sha256 `8f0096bcc0734d4c9766c15bac54c42f302ed7057182c2573b5ac543913960e3` | signed vendor; extract; hook `+0x91bb0` only if hash matches |
| `libreceiver-lib` | signed vendor | extract; do not patch on disk |

The hashes are references from the validated car. Builds and vendor versions
can differ. Always back up the current files first.

## Customize before build/deploy

- **AP**: `<AP_SSID>`/`<AP_PSK>` in the wifi1b config/import; the AP script
  re-imports the client SSID/PSK + 5/36.
- **Phone AA id**: in `scripts/aa-lib/liblinux_apphook.s`, the synthetic
  `dm_info_buf` contains the placeholder `aabbccdd`. Replace it
  with the target phone's AA device id; the CID stub keeps the real BT/SPP id.
- **AP credentials**: `aa_spp_bridge` reads `carplay_ssid`/`carplay_psk`
  from `/rw_data/wifi1b/config.conf`; no PSK is compiled in.
- **Car BT MAC/id**: `carplay_btaddr`/`carplay_id` in the wifi1b config.
  `carplay_*` is wifi1b's AP naming; the same AP carries Android Auto.
- **SSH key/paths**: the docs use placeholders; no private key is in the
  package.

## Build commands

```sh
# wifi1b daemon/qmlpatch
cd wifi1b && make -C src

# AA pure lib (stock base required)
AA_APP_AUTOSTART=1 python3 scripts/aa-lib/build_liblinux_aa_tcp.py \
    <STOCK_LIB> /tmp/liblinux_pure_v5.so

# helpers
gcc -O2 -static -o aa_relay scripts/aa/aa_relay.c
gcc -O2 -static -o aaclient scripts/aa/aaclient.c
gcc -O2 -static -o aaprobe  scripts/aa/aaprobe.c
cc -std=c11 -O2 -static -Wall -Wextra -Werror -o aa_spp_bridge \
   scripts/aa/aa_spp_bridge.c

# vbtd SPP tap (stock vbtd-51 required)
python3 scripts/vbtd/mkpatch.py <STOCK_VBTD_51> \
    /tmp/aa-deploy/vbtd-51-7be.patched /tmp/aa-deploy/vbtd-7be.blobs.sh
# car-used connectable variant 459d9147
python3 scripts/vbtd/build_connectable.py <STOCK_VBTD_51> \
    /tmp/aa-deploy/vbtd-51.patched /tmp/aa-deploy/vbtd.blobs.sh
```

## Secrets

The AP PSK was removed from the docs and is not compiled into the bridge;
`<AP_PSK>` is a placeholder. The SSH private key, phone logs, and the signed
vendor binaries are not in the package. The apphook still contains a
placeholder AA device id; it is an identifier, not a credential, and must be
customized for another phone.
