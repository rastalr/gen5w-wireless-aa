#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
"""Patch liblinux-head-unit.so to start the AA wireless TcpServer.

Hook DeviceManagerCallback::handleDeviceStatusChange's
`call DeviceListManager::setConnectedDeviceId` (0x62b9f).  The cave runs the
original call, then TcpServer::setDeviceInfo + TcpServer::start(0.0.0.0:5277)
with the phone DeviceInfo, and sets DeviceManager+0x79.

The code is added as a new PT_LOAD by reusing PT_NOTE, exactly like the vbtd
patch.  The appended segment is placed at file offset 0xa0000 / VA 0x300000.

Usage:
  build_liblinux_aa_tcp.py <base lib> <out lib> [<out delta.json>]
"""
import base64
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ASM = os.path.join(HERE, "liblinux_aa_tcp.s")
APP_ASM = os.path.join(HERE, "liblinux_apphook.s")
APP_C = os.path.join(HERE, "liblinux_appshim.c")
CAVE_LD = os.path.join(HERE, "liblinux_cave.ld")

BASE_SHA = "11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267"
HOOK = 0x4D9D3
HOOK_ORIG = bytes.fromhex("e88835fdff")       # call DeviceManager::start@plt (0x20f60)
# DeviceManagerCallback::handleDeviceStatusChange: `mov esi,[rbx]; test esi,esi;
# je 0x62ce0`.  The TcpServer accept passes a DeviceInfo whose DeviceType is
# NONE (2); map it to WIRELESS (1) so CAAPCtrlBase::initProjection() proceeds.
# USB (0) and WIRELESS (1) are left untouched.
DEVHOOK = 0x62B7C
DEVHOOK_ORIG = bytes.fromhex("8b3385f60f845a010000")
DEVHOOK_CONT = 0x62B86
DEVHOOK_ZERO = 0x62CE0
# DeviceManager::timerHandler entry: call ensure_tcp(dm) every tick so the
# TcpServer/5277 is re-created after a USB session deleted it.
TIMER_HOOK = 0x5C520
TIMER_ORIG = bytes.fromhex("4157415641")     # push r15; push r14; push r13...
TIMER_CONT = 0x5C531                          # after the original prologue
# setAcquirementDeviceType: always take the setDeviceType(type) path.
ACQ = 0x5E056
ACQ_ORIG = bytes.fromhex("83f8020f8431020000")  # cmp eax,2; je 0x5e290
ACQ_TARGET = 0x5E290
# CAndroidAutoMain::deinit(): keep the stock teardown (stop the transport,
# shut the GalReceiver down, release the shared_ptrs) so a following init()
# cannot destroy a live transport, but skip the DeviceManager::shutdown()
# call at 0x4aff4 so the TcpServer listener survives for the next accept.
DEINIT = 0x4A7E0
DEINIT_ORIG = bytes.fromhex("4157488db770010800415641")
DM_SHUTDOWN = 0x4AFF4
DM_SHUTDOWN_ORIG = bytes.fromhex("e8a754fdff")  # call DeviceManager::shutdown@plt
# CAndroidAutoMain::init(type): the "already started" path logs and returns
# false, which makes a second initProjection() from the HMI/TcpServer reset
# [ctrl+0xfd3] and drop the phone.  Return true instead; the core is already
# up.  Patch the log path to set r12d=1 and jump to the epilogue.
IGNORE_START = 0x4ECCF
IGNORE_ORIG = bytes.fromhex("498b7d00be0100000031c0")
IGNORE_PATCH = bytes.fromhex("41bc01000000e9b9000000")
# init(): `je 0x4ee20` (create path) when GalReceiver == 0.  Redirect it to a
# stub that tears down an existing session and then enters the same create
# path, so a TCP accept re-initialises even after an initProjection warm-up.
REINIT_JCC = 0x4ECC9
REINIT_ORIG = bytes.fromhex("0f8451010000")
# DeviceManagerCallback::handleDeviceStatusChange calls
# DeviceListManager::setConnectedDeviceId(&deviceInfo.deviceId) at 0x62b9f.
# A wireless TCP accept passes an empty deviceId, which erases the device ID
# warmed by the USB session.  Skip the call when the string length is zero.
CID = 0x62B9F
CID_ORIG = bytes.fromhex("e8fce7fbff")
CID_CONT = 0x62BA4
# CAndroidAutoInterface::init() -> CAndroidAutoMain::init(unsigned,bool).
# Skip it when called on the app main thread (the initProjection warm-up) so
# the warm path only creates the projection window, not a GalReceiver.
IFACE_CALL = 0x67D41
IFACE_ORIG = bytes.fromhex("e82a8cfbff")
# Diagnostic dump of the real DeviceInfo in DeviceListManager::addDeviceInfo.
DUMP_HOOK = 0x26072
DUMP_ORIG = bytes.fromhex("4c8d7e0841")  # lea r15,[rsi+8]; push r14 (1st byte)
DUMP_CONT = 0x26078
# Optional app-side autostart: DT_INIT patches AppProjection's
# CAAPCtrlBase::setBTConnectInfo to create the AA interface and call
# initProjection once on the app's main thread.  Off by default; set
# AA_APP_AUTOSTART=1 for the experimental build.
APP_AUTOSTART = os.environ.get("AA_APP_AUTOSTART") == "1"
# Daily/USB-first fallback: stock lib + the CID keep-alive stub only.
# No apphook, no TcpServer 5278 hook, no reinit/teardown patches.
CID_ONLY = os.environ.get("AA_CID_ONLY") == "1"
PATCH_DT_INIT = False
FILE_OFF = 0xA0000
VA = 0x300000
ALIGN = 0x1000


def align_up(x, a):
    return (x + a - 1) // a * a


def elf_phdrs(data):
    e_phoff = struct.unpack_from("<Q", data, 0x20)[0]
    e_phentsize = struct.unpack_from("<H", data, 0x36)[0]
    e_phnum = struct.unpack_from("<H", data, 0x38)[0]
    out = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", data, off)
        p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<QQQQQQ", data, off + 8
        )
        out.append(dict(index=i, off=off, p_type=p_type, p_flags=p_flags,
                        p_offset=p_offset, p_vaddr=p_vaddr, p_paddr=p_paddr,
                        p_filesz=p_filesz, p_memsz=p_memsz, p_align=p_align))
    return out


def build_code():
    d = tempfile.mkdtemp(prefix="liblinux-aa-")
    elf = os.path.join(d, "c.elf")
    binp = os.path.join(d, "c.bin")
    sources = [ASM]
    if APP_AUTOSTART:
        sources += [APP_ASM, APP_C]
    objs = []
    for i, src in enumerate(sources):
        obj = os.path.join(d, "c%d.o" % i)
        if src.endswith(".c"):
            subprocess.run([
                "gcc", "-c", "-O2", "-fPIE", "-fno-plt",
                "-fno-semantic-interposition", "-fno-stack-protector",
                "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
                "-mno-red-zone", "-ffreestanding", "-fno-builtin",
                "-o", obj, src,
            ], check=True)
        else:
            subprocess.run(["gcc", "-c", "-O2", "-fno-pic", "-o", obj, src], check=True)
        objs.append(obj)
    if APP_AUTOSTART:
        subprocess.run(
            ["ld", "-T", CAVE_LD, "-e", "hook", "-o", elf] + objs, check=True
        )
    else:
        subprocess.run(
            ["ld", "-Ttext=0x%x" % VA, "-e", "hook", "-o", elf] + objs, check=True
        )
    rel = subprocess.run(["readelf", "-rW", elf], check=True,
                         capture_output=True, text=True).stdout
    if "R_X86_64" in rel:
        sys.exit("unresolved relocations:\n" + rel)
    subprocess.run(["objcopy", "-O", "binary", "-j", ".text", elf, binp], check=True)
    code = open(binp, "rb").read()
    nm = subprocess.run(["nm", elf], check=True, capture_output=True, text=True).stdout
    syms = {}
    for line in nm.splitlines():
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    return code, syms


def build_devhook(dev_va):
    """Map DeviceInfo.DeviceType NONE -> WIRELESS at the connected branch.

    Replicates the original `mov esi,[rbx]; test esi,esi; je 0x62ce0` while
    rewriting a NONE (2) type to WIRELESS (1).  USB (0) still takes the
    original zero branch; WIRELESS (1) falls through unchanged.
    """
    b = bytearray()
    b += bytes.fromhex("8b33")        # mov esi, [rbx]
    b += bytes.fromhex("83fe02")      # cmp esi, 2
    b += bytes.fromhex("7505")        # jne +5 (skip mov esi,1)
    b += bytes.fromhex("be01000000")  # mov esi, 1
    b += bytes.fromhex("8933")        # mov [rbx], esi
    b += bytes.fromhex("85f6")        # test esi, esi
    b += bytes.fromhex("0f84")        # je DEVHOOK_ZERO
    b += struct.pack("<I", (DEVHOOK_ZERO - (dev_va + len(b) + 4)) & 0xFFFFFFFF)
    b += bytes.fromhex("e9")          # jmp DEVHOOK_CONT
    b += struct.pack("<I", (DEVHOOK_CONT - (dev_va + len(b) + 4)) & 0xFFFFFFFF)
    return bytes(b)


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    base_path, out_path = sys.argv[1], sys.argv[2]
    delta_path = sys.argv[3] if len(sys.argv) == 4 else None
    data = bytearray(open(base_path, "rb").read())
    sha = hashlib.sha256(data).hexdigest()
    if sha != BASE_SHA:
        sys.exit("base sha mismatch: " + sha)
    if bytes(data[HOOK:HOOK + len(HOOK_ORIG)]) != HOOK_ORIG:
        sys.exit("hook bytes mismatch: " + data[HOOK:HOOK + len(HOOK_ORIG)].hex())
    if bytes(data[DEVHOOK:DEVHOOK + len(DEVHOOK_ORIG)]) != DEVHOOK_ORIG:
        sys.exit("devhook bytes mismatch: " + data[DEVHOOK:DEVHOOK + len(DEVHOOK_ORIG)].hex())
    if bytes(data[TIMER_HOOK:TIMER_HOOK + len(TIMER_ORIG)]) != TIMER_ORIG:
        sys.exit("timer hook bytes mismatch: " + data[TIMER_HOOK:TIMER_HOOK + len(TIMER_ORIG)].hex())
    if bytes(data[ACQ:ACQ + len(ACQ_ORIG)]) != ACQ_ORIG:
        sys.exit("acq bytes mismatch: " + data[ACQ:ACQ + len(ACQ_ORIG)].hex())
    if bytes(data[DEINIT:DEINIT + len(DEINIT_ORIG)]) != DEINIT_ORIG:
        sys.exit("deinit bytes mismatch: " + data[DEINIT:DEINIT + len(DEINIT_ORIG)].hex())
    if bytes(data[DM_SHUTDOWN:DM_SHUTDOWN + len(DM_SHUTDOWN_ORIG)]) != DM_SHUTDOWN_ORIG:
        sys.exit("DM shutdown call bytes mismatch: " + data[DM_SHUTDOWN:DM_SHUTDOWN + len(DM_SHUTDOWN_ORIG)].hex())
    if bytes(data[IGNORE_START:IGNORE_START + len(IGNORE_ORIG)]) != IGNORE_ORIG:
        sys.exit("ignore-init bytes mismatch: " + data[IGNORE_START:IGNORE_START + len(IGNORE_ORIG)].hex())
    if bytes(data[CID:CID + len(CID_ORIG)]) != CID_ORIG:
        sys.exit("connected-id call bytes mismatch: " + data[CID:CID + len(CID_ORIG)].hex())
    if bytes(data[REINIT_JCC:REINIT_JCC + len(REINIT_ORIG)]) != REINIT_ORIG:
        sys.exit("reinit branch bytes mismatch: " + data[REINIT_JCC:REINIT_JCC + len(REINIT_ORIG)].hex())
    if bytes(data[IFACE_CALL:IFACE_CALL + len(IFACE_ORIG)]) != IFACE_ORIG:
        sys.exit("iface init call bytes mismatch: " + data[IFACE_CALL:IFACE_CALL + len(IFACE_ORIG)].hex())
    if bytes(data[DUMP_HOOK:DUMP_HOOK + len(DUMP_ORIG)]) != DUMP_ORIG:
        sys.exit("dump-hook bytes mismatch: " + data[DUMP_HOOK:DUMP_HOOK + len(DUMP_ORIG)].hex())

    code, syms = build_code()
    code = bytearray(code)
    if syms.get("hook") != VA:
        sys.exit("hook linked at %s, expected %#x" % (syms.get("hook"), VA))
    timer_va = syms.get("timer_hook")
    cont_va = syms.get("timer_cont")
    if timer_va is None or cont_va is None:
        sys.exit("timer_hook/timer_cont symbols missing")
    idx = cont_va - VA - 4          # .long placeholder inside the compiled cave
    if code[idx - 1] != 0xE9:
        sys.exit("timer_cont placeholder mismatch")
    struct.pack_into("<I", code, idx, (TIMER_CONT - cont_va) & 0xFFFFFFFF)
    cid_va = syms.get("connected_id_stub")
    if cid_va is None:
        sys.exit("connected_id_stub symbol missing")
    dump_va = syms.get("dump_stub")
    if dump_va is None:
        sys.exit("dump_stub symbol missing")
    dev_va = VA + len(code)
    code += build_devhook(dev_va)
    off = align_up(len(data), ALIGN)
    if off % ALIGN != VA % ALIGN:
        sys.exit("p_offset/p_vaddr alignment mismatch")
    if len(data) < off:
        data.extend(b"\0" * (off - len(data)))
    data.extend(code)
    data.extend(b"\0" * (align_up(len(data), ALIGN) - len(data)))

    phdrs = elf_phdrs(data)
    note = next((p for p in phdrs if p["p_type"] == 4), None)
    if note is None:
        sys.exit("no PT_NOTE to reuse")
    for p in phdrs:
        if p["p_type"] != 1:
            continue
        lo, hi = p["p_vaddr"], p["p_vaddr"] + p["p_memsz"]
        if not (VA + len(code) <= lo or VA >= hi):
            sys.exit("new segment overlaps LOAD %d" % p["index"])

    # PT_NOTE -> PT_LOAD (R|X)
    phdr_bytes = struct.pack(
        "<IIQQQQQQ",
        1, 7, off, VA, VA, len(code), len(code), ALIGN
    )
    data[note["off"]:note["off"] + 56] = phdr_bytes

    if not CID_ONLY:
        rel = (VA - (HOOK + 5)) & 0xFFFFFFFF
        hook_bytes = b"\xe9" + struct.pack("<I", rel)
        data[HOOK:HOOK + len(hook_bytes)] = hook_bytes

    # Diagnostic DeviceInfo dump -> /rw_data/aa/devinfo.bin.
    if not CID_ONLY:
        dump_rel = (dump_va - (DUMP_HOOK + 5)) & 0xFFFFFFFF
        data[DUMP_HOOK:DUMP_HOOK + 5] = b"\xe9" + struct.pack("<I", dump_rel)

    # Keep the warmed connected device id when a wireless accept has none.
    cid_rel = (cid_va - (CID + 5)) & 0xFFFFFFFF
    data[CID:CID + 5] = b"\xe9" + struct.pack("<I", cid_rel)

    # DeviceInfo DeviceType NONE -> WIRELESS at handleDeviceStatusChange.
    if not CID_ONLY:
        dev_rel = (dev_va - (DEVHOOK + 5)) & 0xFFFFFFFF
        data[DEVHOOK:DEVHOOK + len(DEVHOOK_ORIG)] = (
            b"\xe9" + struct.pack("<I", dev_rel) + b"\x90" * 5
        )

    # DeviceManager::timerHandler -> ensure_tcp(dm) every tick.
    if not CID_ONLY:
        timer_rel = (timer_va - (TIMER_HOOK + 5)) & 0xFFFFFFFF
        data[TIMER_HOOK:TIMER_HOOK + 5] = b"\xe9" + struct.pack("<I", timer_rel)

    # setAcquirementDeviceType: always setDeviceType(new type), return 1.
    if not CID_ONLY:
        acq_rel = (ACQ_TARGET - (ACQ + 5)) & 0xFFFFFFFF
        data[ACQ:ACQ + len(ACQ_ORIG)] = b"\xe9" + struct.pack("<I", acq_rel) + b"\x90" * 4

    if not CID_ONLY:
        # Keep the TcpServer listener alive across CAndroidAutoMain::deinit().
        data[DM_SHUTDOWN:DM_SHUTDOWN + len(DM_SHUTDOWN_ORIG)] = b"\x90" * len(DM_SHUTDOWN_ORIG)
    if not CID_ONLY:
        # init() "already started" branch -> controlled teardown/create stub.
        reinit_va = syms.get("reinit_stub")
        if reinit_va is None:
            sys.exit("reinit_stub symbol missing")
        reinit_rel = (reinit_va - (REINIT_JCC + 5)) & 0xFFFFFFFF
        data[REINIT_JCC:REINIT_JCC + len(REINIT_ORIG)] = (
            b"\xe9" + struct.pack("<I", reinit_rel) + b"\x90")
        # Treat a repeated initProjection() as success when the core is already up.
        data[IGNORE_START:IGNORE_START + len(IGNORE_PATCH)] = IGNORE_PATCH
    # Optional experimental warm-UI bypass (v7/v8).  Off by default: the
    # known-good pure build lets the stock interface init run on accept.
    if os.environ.get("AA_WARM_UI") == "1":
        iface_va = syms.get("iface_init_stub")
        if iface_va is None:
            sys.exit("iface_init_stub symbol missing")
        iface_rel = (iface_va - (IFACE_CALL + 5)) & 0xFFFFFFFF
        data[IFACE_CALL:IFACE_CALL + 5] = b"\xe9" + struct.pack("<I", iface_rel)

    if APP_AUTOSTART:
        INIT_OFF = 0x9d6c0
        INIT_OLD = 0x1eb98
        INIT_NEW = syms.get("app_shim_init")
        if INIT_NEW is None:
            sys.exit("app_shim_init symbol missing")
        if struct.unpack_from("<Q", data, INIT_OFF)[0] != INIT_OLD:
            sys.exit("DT_INIT value mismatch: %#x" % struct.unpack_from("<Q", data, INIT_OFF)[0])
        struct.pack_into("<Q", data, INIT_OFF, INIT_NEW)
    elif PATCH_DT_INIT:
        INIT_OFF = 0x9d6c0
        INIT_OLD = 0x1eb98
        INIT_NEW = 0x300400
        if struct.unpack_from("<Q", data, INIT_OFF)[0] != INIT_OLD:
            sys.exit("DT_INIT value mismatch: %#x" % struct.unpack_from("<Q", data, INIT_OFF)[0])
        struct.pack_into("<Q", data, INIT_OFF, INIT_NEW)
    open(out_path, "wb").write(data)
    psha = hashlib.sha256(data).hexdigest()
    print("cave %d bytes at file 0x%x / VA 0x%x" % (len(code), off, VA))
    print("hook 0x%x -> 0x%x" % (HOOK, VA))
    print("devhook 0x%x -> 0x%x" % (DEVHOOK, dev_va))
    print("patched sha %s" % psha)
    print("output %s" % out_path)

    if delta_path:
        # The car already has the base file.  Send only:
        #   - the 56-byte program header (PT_NOTE slot -> PT_LOAD)
        #   - the 5-byte hook
        #   - the appended cave at file offset 0xa0000
        delta = {
            "base_sha": BASE_SHA,
            "patched_sha": psha,
            "phdr_off": note["off"],
            "phdr_b64": base64.b64encode(phdr_bytes).decode(),
            "hook_off": HOOK,
            "hook_b64": base64.b64encode(hook_bytes).decode(),
            "devhook_off": DEVHOOK,
            "devhook_b64": base64.b64encode(
                data[DEVHOOK:DEVHOOK + len(DEVHOOK_ORIG)]).decode(),
            "cave_off": off,
            "cave_b64": base64.b64encode(bytes(code)).decode(),
            "final_size": len(data),
            "cave_len": len(code),
        }
        with open(delta_path, "w") as f:
            json.dump(delta, f, indent=2)
        print("delta %s" % delta_path)


if __name__ == "__main__":
    main()
