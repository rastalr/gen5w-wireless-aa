# vbtd-51 SPP tap patch

This directory contains the `vbtd-51` SPP receive-tap patch used by the
wireless-AA bridge.

**Source / attribution**

- Upstream: `LocalPaperAI/ioniq6-carplay`,
  `third_party/ioniq5-mods/iap2-bridge/patch/`
- The patch is derived from the ioniq5-mods iap2-bridge work and LIVI
  (https://github.com/f-io/LIVI).
- License: **GPL-3.0-or-later**. See `COPYING`. These files remain under
  GPL-3.0-or-later; the rest of this repository is AGPL-3.0-only.

**What it does**

The stock `vbtd-51` never requests the BSA UIPC RX channel (`UIPC_Ioctl(ch,
8)`), so SPP bytes stay parked in the Bluetooth stack. The patch:

- redirects `BrcmSppRxOpenEvt` to open the channel and request RX-ready;
- hooks `BrcmSpp_uipc_cback` and mirrors RX records to `/run/iap2bt/rx`;
- starts a TX thread that reads `/run/iap2bt/tx` and calls `BrcmSpp_send`.

The bridge (`scripts/wifi1b/src/aa_spp_bridge.c`) consumes those FIFOs.

**Build**

Run on a Linux build host with `as`, `ld`, `objcopy`, `nm`:

```sh
python3 scripts/vbtd/mkpatch.py \
    <STOCK_VBTD_51> \
    /tmp/aa-deploy/vbtd-51.patched \
    /tmp/aa-deploy/vbtd.blobs.sh
```

The stock input must be the Gen5W `vbtd-51` with SHA-256
`55e21d077082e97f56fb113a1d3b216c0f2e63aa02fc4cd754a6593bc6cec9e0`.
The script verifies the input and prints the patched SHA-256. With that stock
file it produces the known tap `7be16555…`.

**Version note**

The validated car later used `459d9147…`
(`vbtd-51.spp-tap-connectable.patched`), a connectable variant built on the
car. That later delta is not part of this directory. The buildable tap above
restores `/run/iap2bt/{rx,tx}`; `aa_keepalive.sh` also calls `ListenSPP` and
`setConnectable=true`. If you have the `459d9147…` backup, you can install it
instead of rebuilding.
