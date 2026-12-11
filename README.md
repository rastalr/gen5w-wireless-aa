# AA pure no-USB + wifi1b — information package (no binaries)

Text-only package for wireless Android Auto on a 2024 EU Ioniq 5
Gen5W (S5W_L) head unit (rooted, x86-64 Linux). It contains the final,
validated configuration of two components:

1. **AA pure no-USB** — wireless Android Auto without a USB warm-up and
   without a dongle: stock `AppProjection`, a patched
   `liblinux-head-unit.so`, a plaintext relay on `:5277` to the AA core on
   `:5278`, a 5 GHz AP, and boot-time autostart.
2. **wifi1b** — the WiFi/AP daemon (source, config, HTTP API, AP automation,
   fast 5 GHz bring-up, watchdog).

No compiled artifacts, private keys, AP PSK, phone logs or signed vendor
binaries are included. Build the helpers and extract the stock vendor
components from the car/rootfs yourself (see `MANIFEST.md` and `DEPLOY.md`).

## Tested firmware

This mod was validated on:

- Hyundai Ioniq 5 Gen5W **S5W_L**, EU
- head unit: LG `Standard GEN5 Wide`
- firmware: **`NE_E.EUR.S5W_L.001.001.260128`** (reported by the phone as
  `S5W_L.001.001.260128`, build `260128`)
- CPU/kernel: x86-64, Linux `4.1.27-abl`

The hashes and patch offsets in this repository are pinned to this firmware.
Other firmware versions may have different `AppProjection`,
`liblinux-head-unit.so` or `vbtd-51` layouts. Verify the pinned hashes and the
`+0x91bb0` preimage before applying any hook.

## Validated final profile

- Car boots with **`/rw_data/aa/aa_autostart_enable` absent** (gate off);
  `AppProjection` loads the pure v5 lib and the vendor path creates the AA
  interface + `TcpServer :5278`.
- `aa-pure-ap.service` waits for wifi1b/core, starts the 5 GHz AP, then the
  relay starts. The phone joins `IONIQ5-AP` and AA starts automatically.
- AP start to 5180 MHz: **35 s** with the fast24+sleep2 script (2.4 GHz
  bring-up, then immediate `import5` + `/carplay/restart` on 5 GHz).
- Relay accepts the phone on `10.42.0.1:5277`; the core does the plaintext
  version exchange, then TLS (core is TLS client, phone is TLS server).
- A 15-minute session was validated (video 1920x1080, audio/input,
  `ivi_errors=0`). A fresh reboot resets a stale IVI surface; a normal phone
  reconnect can recover after a drop.

## Relationship to other Gen5W projects

This package is independent and includes no code from the projects below. They
are listed because they pin the same `260128` binaries and because their
findings explain why this profile takes a different route.

- **cohaolain/ndg** — RAM-only Gen5W toolkit (Inster, `260128`). Its
  wireless-AA module is a different architecture: `ptrace`/`dlopen` into
  `AppProjection`, the factory `:5288` TcpServer enabled from inside the
  process, its own AP, and a vbtd SPP/WPP bridge. Its
  `evidence/vbtd-aa-spp-gate.md` confirms on the same binaries that
  `PersistenceInterface::GetSupportWirelessAA()` is an empty stub, so the
  factory `:5288` server does not start unless it is forced. This profile does
  not use `:5288`: the patched lib brings the core's transport listener up on
  `:5278`, and a plain relay accepts the phone on `:5277`.
- **Fidel10/ioniq5-gen5w-car-tweaks** — AP/BT transport research; its
  documented chain stops at the `:5288` gate.
- **MurzzZ/gen5w_l-s5w_l** — native-receiver design (inject `projection.so`,
  cold-start AA, factory `:5288`).
- **LocalPaperAI/ioniq6-carplay** — sibling Gen5W CarPlay/iAP2 work. Its
  `templates/iap2_bridge.sh.in` documents the real-file `/tmp/vbtd` workaround
  used by `scripts/aa/install_spp_tap.sh`: a bind mount over
  `/app/bin/vbtd-51` is invisible to `vbtd.service` inside its private mount
  namespace, so the patched binary is staged as `/tmp/vbtd.new`, labelled
  `App::bluetooth` / `_`, then atomically renamed. The earlier upstream
  `ioniq5-mods` tree used the bind mount.
- **nickles-lee/hkg_SCOURGE** — launcher and platform tooling.

Do not run two AA paths on one car. Two APs on `wlan0`, and a patched `vbtd`
or `liblinux-head-unit.so`, make the byte-guarded native injectors refuse.
Pick one path.

## Package contents

| File | Purpose |
|---|---|
| `AA-PURE-NOUSB.md` | AA transport, lib patches, relay, gate, IVI surface |
| `wifi1b/` | standalone wifi1b package: daemon, QML UI, config, sample |
| `DEPLOY.md` | build/install/configure/test/rollback |
| `TROUBLESHOOTING.md` | field failures and final fixes |
| `MANIFEST.md` | file inventory, expected references, what is absent |
| `REPRODUCIBILITY.md` | tested build steps, required stock files, hash caveats |
| `INTEGRATION.md` | integrator answers: vbtd/lib hashes, AppProjection hook, validation evidence |
| `scripts/` | AA runtime scripts, lib sources and SPP/vbtd helpers |
| `config/` | AA systemd units |

## What you must provide / customize

- **Car access**: root SSH in client mode (the car uses dropbear on `2224`),
  a USB recovery/failsafe stick, and a way to switch wifi1b back to `client`
  (UI or API) when the AP is up.
- **Stock vendor binaries** from the car/rootfs: `liblinux-head-unit.so`
  (base SHA-256 `110481…`), `libreceiver-lib.so`, `AppProjection`, and stock
  `vbtd-51` (the SPP tap is built from it with `scripts/vbtd/mkpatch.py`).
  These vendor files are **not** in the package.
- **Secrets**: your AP SSID/PSK, SSH key, and (for the apphook shim) your
  phone's AA device id. The package's AP PSK is a placeholder.
- **Phone**: Android Auto wireless pairing already present; Wi-Fi free to
  join the car AP; Bluetooth paired. USB adb is the most reliable log setup
  during an AP test.

## Safety

- Back up every file before replacing it; keep the USB recovery stick.
- Do not patch the signed `AppProjection` binary on disk. The AA changes are
  in `liblinux-head-unit.so` (cave/patches) and user-space helpers.
- Do not touch the Broadcom driver/firmware. AP bring-up is slow (~15–20 s
  per band); that is the floor.
- Keep `rootfs` read-only after installs. Keep the vendor library backup and
  the working bridge/vbtd backups.
- Do not create the gate file for the final pure profile. Do not add a
  sink-id relocation.

## Disclaimer

Independent research tooling for a personally owned vehicle. This project is
not affiliated with, endorsed by, or supported by Hyundai, Kia, Google, or any
vendor. No vendor binaries, signing material, or credentials are distributed.
Modifying a head unit can brick it or void warranties; everything is provided
as-is, without warranty. Use at your own risk and keep a recovery path.

Android Auto is a trademark of Google LLC. All other marks belong to their
respective owners.

## License

AGPL-3.0-only for this repository, except `scripts/vbtd/`, which is
GPL-3.0-or-later (see `scripts/vbtd/COPYING`). See `LICENSE`.
