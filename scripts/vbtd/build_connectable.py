#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
"""Build the car-used vbtd-51 459d9147 tap from the pinned stock file.

459d9147 = 7be16555 (SPP tap) + one 6-byte connectable delta:

  0x6ff5fd  41 0f b6 44 24 29   ->  b8 01 00 00 00 90
             movzbl 0x29(%r12),%eax   mov $1,%eax; nop

The site is in VBTGapHandler::VBTGapWriteScanEnableReq after
BSA_DmSetConfigInit; the byte is copied to the config struct at 0xc6(%rsp).
Forcing 1 makes the controller stay connectable.

Usage:
  python3 build_connectable.py <stock vbtd-51> <out patched> <out blobs.sh>

Requires the same as/tools as mkpatch.py (as, ld, objcopy, nm) in PATH.
"""
from __future__ import annotations

import hashlib
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SEVEN_SHA = "7be165556713dcd7529638a597fc735c0e28d00e1d689c388d4b8a397c8a91dc"
FINAL_SHA = "459d9147735a268fb05d225f8e6b4d268985057e553404d9f80cd5bb566e2282"
OFF = 0x6FF5FD
OLD = bytes.fromhex("410fb6442429")
NEW = bytes.fromhex("b80100000090")


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def octal(data: bytes) -> str:
    return "".join(f"\\{b:03o}" for b in data)


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    stock, out, blobs = sys.argv[1:4]

    subprocess.run(
        [sys.executable, str(HERE / "mkpatch.py"), stock, out, blobs],
        check=True,
    )

    data = bytearray(Path(out).read_bytes())
    if sha(data) != SEVEN_SHA:
        print(f"unexpected 7be SHA: {sha(data)}", file=sys.stderr)
        return 1
    if data[OFF:OFF + 6] != OLD:
        print(f"connectable preimage mismatch at {OFF:#x}: "
              f"{data[OFF:OFF + 6].hex()}", file=sys.stderr)
        return 1

    data[OFF:OFF + 6] = NEW
    if sha(data) != FINAL_SHA:
        print(f"unexpected final SHA: {sha(data)}", file=sys.stderr)
        return 1
    Path(out).write_bytes(data)

    # Keep the octal blobs in sync with the final binary.
    lines = Path(blobs).read_text().splitlines()
    patched = []
    for line in lines:
        if line.startswith("VBTD_PATCHED_SHA="):
            line = f"VBTD_PATCHED_SHA={FINAL_SHA}"
        elif line.startswith("VBTD_NPATCH="):
            line = "VBTD_NPATCH=4"
        patched.append(line)
    patched += [
        f"VBTD_P3_OFF={OFF}",
        f"VBTD_P3_LEN={len(NEW)}",
        f"VBTD_P3_HEX='{octal(NEW)}'",
    ]
    Path(blobs).write_text("\n".join(patched) + "\n")

    print(f"connectable tap: {out}")
    print(f"sha256: {FINAL_SHA}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
