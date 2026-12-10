# Reproducibility — what builds, what is required, what differs

This repository is a text-only reconstruction of the validated pure no-USB
wireless-AA setup. It is not a complete firmware image: the stock vendor
components must come from the car/rootfs, and some artifacts are not
bit-reproducible.

## Tested from a fresh clone

Tested on x86-64 Linux with GCC, GNU binutils and Python 3:

```sh
git clone git@github.com:rastalr/gen5w-wireless-aa.git
cd gen5w-wireless-aa

# wifi1b daemon + QML patcher
make -C wifi1b/src

# AA helpers
gcc -O2 -static -o aa_relay  scripts/aa/aa_relay.c
gcc -O2 -static -o aaclient  scripts/aa/aaclient.c
gcc -O2 -static -o aaprobe   scripts/aa/aaprobe.c
cc -std=c11 -O2 -static -Wall -Wextra -Werror -o aa_spp_bridge \
   scripts/aa/aa_spp_bridge.c

# shell syntax
for f in scripts/aa/*.sh; do sh -n "$f"; done
```

All of the above succeed.

## Requires stock/vendor files

| File | Requirement |
|---|---|
| `liblinux-head-unit.so` | stock base SHA-256 `11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267` |
| `vbtd-51` | stock SHA-256 `55e21d077082e97f56fb113a1d3b216c0f2e63aa02fc4cd754a6593bc6cec9e0` |
| `AppProjection`, `libreceiver-lib.so` | signed vendor files; extract, do not patch on disk |

Without these, only the user-space helpers and wifi1b can be built.

The stock `AppProjection` used in the validated run is MD5
`d84b3bcacd95a8069a3d1a9fa5c3ba75` / SHA-256
`8f0096bcc0734d4c9766c15bac54c42f302ed7057182c2573b5ac543913960e3`.
The hook preimage at `+0x91bb0` is
`41 57 41 56 49 89 ce 41 55 49 89 d5`; the apphook writes
`48 B8 <hook> FF E0` over those 12 bytes. If your `AppProjection` hash
differs, do not apply the hook. See `INTEGRATION.md`.

## AA library

```sh
AA_APP_AUTOSTART=1 python3 scripts/aa-lib/build_liblinux_aa_tcp.py \
    <STOCK_LIB> /tmp/liblinux_pure_v5.so
```

The build succeeds against the stock base above. Hashes from the tested
tree:

- with the package placeholder AA id: md5 `a538842c…`;
- with the original phone AA id: md5 `fff56d4c…`;
- reference artifact from the validated car: md5 `9236fb6e…`.

The validated v5 artifact was built from an earlier source revision that is
not in this repository. The included `liblinux_appshim.c` also contains an
optional sink-id relocation; it is inert when
`/rw_data/aa/aa_sink_surface_id` is absent, which is the required final state.
The current tree is **not** the validated `9236fb6e` artifact. It may be
functionally close for the gate-absent profile, but it has not been validated
on the car; re-validate a current-tree build before using it. See
`INTEGRATION.md` for the exact hashes and the reproducible `459d9147` vbtd
build.

## SPP bridge

`scripts/aa/aa_spp_bridge.c` is the `/run/iap2bt/{rx,tx}` SPP-tap
bridge. At startup it reads:

- `carplay_ssid` and `carplay_psk` from `/rw_data/wifi1b/config.conf`;
- the BSSID from `/sys/class/net/wlan0/address`;
- the AP channel from the wifi1b config/status (fallback 5180).

No AP PSK or BSSID is compiled into the binary. A sandboxed run with a test
config printed:

```
ap ssid=IONIQ5-AP bssid=aa:bb:cc:dd:ee:ff channel=5180
```

and created `/run/iap2bt/{rx,tx}`. It builds statically, but its hash differs
from the deployed reference `5c9e87c3…` because the deployed binary had those
values compiled in and was built from a slightly different revision.

## vbtd SPP tap

```sh
python3 scripts/vbtd/mkpatch.py \
    <STOCK_VBTD_51> \
    /tmp/aa-deploy/vbtd-51.patched \
    /tmp/aa-deploy/vbtd.blobs.sh
```

The patch is GPL-3.0-or-later; see `scripts/vbtd/README.md` and
`scripts/vbtd/COPYING`. With the pinned stock `vbtd-51` it produces
`7be16555…`. The car-used `459d9147…` is reproducible as `7be16555` plus one
6-byte change at `0x6ff5fd`:

```
41 0f b6 44 24 29  ->  b8 01 00 00 00 90
```

Build it with `scripts/vbtd/build_connectable.py`. The tap restores
`/run/iap2bt/{rx,tx}`, and `aa_keepalive.sh` also calls
`ListenSPP`/`setConnectable=true`.

## What is intentionally absent

- Vendor binaries (`AppProjection`, stock libraries, stock `vbtd-51`).
- The final `459d9147…` vbtd binary itself (build it with
  `scripts/vbtd/build_connectable.py`).
- The bit-exact v5 `9236fb6e…` artifact.
- SSH keys, AP PSK, phone logs.

## Reproducibility summary

| Component | Builds from repo | Bit-identical |
|---|---|---|
| wifi1b daemon/qmlpatch | yes | build-dependent |
| `aa_relay`, `aaclient`, `aaprobe` | yes | not guaranteed |
| `aa_spp_bridge` | yes | no (runtime config; different revision) |
| pure AA lib | yes, with stock base | no (source revision/placeholder) |
| vbtd SPP tap | yes, with stock `vbtd-51` | yes for `7be16555…` |
| final `459d9147…` vbtd | yes, with stock `vbtd-51` | yes (`build_connectable.py`) |
| full AA stack | no | requires vendor files + car/rootfs |
