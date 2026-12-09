# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
#
# AppProjection runtime hook, linked into the liblinux-head-unit.so cave.
# shim_init() patches CAAPCtrlBase::setBTConnectInfo (app+0x91bb0) to jump
# here.  On a main-thread BT event we create the AA interface (if needed) and
# call CAAPCtrlBase::initProjection once.
        .intel_syntax noprefix
        .text

        .extern app_base
        .extern app_start_time
        .extern app_tried
        .extern warm_ui
        .extern app_enable
        .align  8

# Entry: rdi = CAAPCtrlBase*, rsi = int state, rdx/rcx = QString args.
        .globl  get_lib_base
get_lib_base:
        lea     rax, [rip]
        sub     rax, offset get_lib_base + 7
        ret

        .globl  get_app_hook
get_app_hook:
        lea     rax, [rip + app_hook]
        ret

        .globl  app_hook
app_hook:
        push    rdi
        push    rsi
        push    rdx
        push    rcx
        push    r8
        push    r9
        push    r10
        push    r11
        sub     rsp, 72

        # record[0] = 'H', [1] = state
        mov     byte ptr [rsp], 0x48
        mov     rax, [rsp + 120]
        mov     byte ptr [rsp + 1], al
        mov     byte ptr [rsp + 2], 0
        mov     byte ptr [rsp + 3], 0

        # tid / pid
        mov     eax, 186
        syscall
        mov     dword ptr [rsp + 4], eax
        mov     eax, 39
        syscall
        mov     dword ptr [rsp + 8], eax

        # ctrl / iface / type / active
        # Saved rdi is at rsp+128 (8 pushes + 72-byte frame).
        mov     rax, [rsp + 128]
        mov     qword ptr [rsp + 16], rax
        test    rax, rax
        jz      .Llog
        mov     rcx, qword ptr [rax + 0x70]
        mov     qword ptr [rsp + 24], rcx
        mov     rcx, qword ptr [rax + 0xe8]
        mov     qword ptr [rsp + 32], rcx
        movzx   ecx, byte ptr [rax + 0xfd3]
        mov     byte ptr [rsp + 40], cl

        # main thread only: tid == pid.  Do not compare against
        # [CEngineMain+0x40] here: in this build the callback object is not
        # that field, and the comparison blocked a valid call.
        mov     eax, dword ptr [rsp + 4]
        cmp     eax, dword ptr [rsp + 8]
        jne     .Llog
        or      byte ptr [rsp + 2], 1

        # require at least 5 s since library init
        mov     eax, 201
        xor     edi, edi
        syscall
        mov     rdx, qword ptr [rip + app_start_time]
        sub     rax, rdx
        mov     qword ptr [rsp + 48], rax
        cmp     rax, 5
        jb      .Llog
        or      byte ptr [rsp + 2], 2

        # one attempt per process
        cmp     byte ptr [rip + app_tried], 0
        jne     .Llog

        # The vendor "already projecting" flag is set by the TcpServer path
        # even when no WPP session exists; do not let it skip the one-shot
        # vendor start.
        mov     rdi, qword ptr [rsp + 16]
        or      byte ptr [rsp + 2], 4

        # diagnostic unless /rw_data/aa/aa_autostart_enable existed at load
        cmp     byte ptr [rip + app_enable], 0
        je      .Llog
        or      byte ptr [rsp + 2], 128

        # create CAndroidAutoInterface if the app has not created it yet
        mov     rax, qword ptr [rdi + 0x70]
        test    rax, rax
        jnz     .Lhave_iface
        mov     byte ptr [rip + app_tried], 1
        or      byte ptr [rsp + 2], 8
        mov     rax, qword ptr [rip + app_base]
        add     rax, 0x14b9c0          # CAAPCtrl::onStartAAPInterface()
        call    rax
        mov     rdi, qword ptr [rsp + 16]
        mov     rax, qword ptr [rdi + 0x70]
        test    rax, rax
        jz      .Llog
        or      byte ptr [rsp + 2], 16

.Lhave_iface:
        # Pure-wireless warm-up: without a USB session the DM has no
        # DeviceInfo, and the wireless TCP accept carries an empty deviceId.
        # Build a synthetic WIRELESS DeviceInfo for the target phone and
        # register it before initProjection so getDeviceInfo() succeeds.
        push    rbx
        push    r12
        mov     rax, qword ptr [rdi + 0x70]   # CAndroidAutoInterface*
        test    rax, rax
        jz      .Ldm_pop
        mov     rdi, rax
        call    0x204d0                       # getAndroidAutoMainInstance(iface)
        test    rax, rax
        jz      .Ldm_pop
        mov     rbx, qword ptr [rax + 0x80160]  # DeviceManager*
        test    rbx, rbx
        jz      .Ldm_pop
        mov     r12, qword ptr [rbx + 0x40]     # DeviceListManager*
        test    r12, r12
        jz      .Ldm_pop

        lea     rsi, [rip + dm_info_buf]
        mov     rdi, rsi
        xor     eax, eax
        mov     ecx, 0x0b
        rep stosq
        mov     dword ptr [rsi], 0              # DEVICE_TYPE_USB (match warmed state)
        lea     rax, [rsi + 0x18]
        mov     qword ptr [rsi + 0x08], rax
        mov     qword ptr [rsi + 0x10], 8
        mov     dword ptr [rsi + 0x18], 0x62626161  # "aabb"
        mov     dword ptr [rsi + 0x1c], 0x64646363  # "ccdd"
        mov     byte ptr [rsi + 0x20], 0
        # second DeviceInfo string = RFCOMM socket path (pty adapter)
        lea     rax, [rsi + 0x38]
        mov     qword ptr [rsi + 0x28], rax
        mov     qword ptr [rsi + 0x30], 10
        lea     rdx, [rip + rf_path]
        mov     rcx, qword ptr [rdx]
        mov     qword ptr [rsi + 0x38], rcx
        mov     cx, word ptr [rdx + 8]
        mov     word ptr [rsi + 0x40], cx
        mov     byte ptr [rsi + 0x42], 0

        mov     rdi, r12
        lea     rsi, [rip + dm_info_buf]
        call    0x1f4f0                         # addDeviceInfo(dlm, info)
        mov     rdi, r12
        lea     rsi, [rip + dm_info_buf + 8]
        call    0x213a0                         # setConnectedDeviceId(dlm, id)
        mov     rdi, rbx
        xor     esi, esi
        call    0x20b00                         # setAcquirementDeviceType(dm, USB)

        # Let the vendor stack own the WPP-over-BT state machine: start
        # RfcommManager on the pty adapter path (DeviceInfo above carries it).
        mov     rax, qword ptr [rbx + 0x28]     # DeviceManager::mRfcommManager
        test    rax, rax
        jz      .Ldm_pop
        sub     rsp, 0x30
        lea     rcx, [rsp + 0x10]
        mov     qword ptr [rsp], rcx
        mov     qword ptr [rsp + 8], 10
        lea     rdx, [rip + rf_path]
        mov     rcx, qword ptr [rdx]
        mov     qword ptr [rsp + 0x10], rcx
        mov     cx, word ptr [rdx + 8]
        mov     word ptr [rsp + 0x18], cx
        mov     byte ptr [rsp + 0x1a], 0
        mov     rdi, rax
        mov     rsi, rsp
        call    0x2c440                         # RfcommManager::start(path)
        add     rsp, 0x30
.Ldm_pop:
        pop     r12
        pop     rbx
        mov     byte ptr [rip + app_tried], 1
        mov     rdi, qword ptr [rsp + 16]
        # The HMI reports ProfileGAPHandler::getProjectionType() = 1 (AA).
        # The object's default [ctrl+0xe8] is 0xfaa; initProjection() passes
        # it to CAndroidAutoInterface::init() and returns false for it.
        mov     qword ptr [rdi + 0xe8], 1
        # v5 behaviour: create the AA interface / DM / TcpServer only, do not
        # warm the core with initProjection().  The first TCP accept must run
        # the stock init(); the warm variants (v6-v8) either left a dangling
        # Controller or crashed inside the second init.
        mov     byte ptr [rsp + 3], 0x80
        or      byte ptr [rsp + 2], 32

.Llog:
        lea     rdi, [rsp]
        mov     esi, 64
        call    app_log

        add     rsp, 72
        pop     r11
        pop     r10
        pop     r9
        pop     r8
        pop     rcx
        pop     rdx
        pop     rsi
        pop     rdi

        # Emulate the overwritten prologue and resume at 0x91bbc:
        #   push r15; push r14; mov r14,rcx; push r13; mov r13,rdx
        push    r15
        push    r14
        mov     r14, rcx
        push    r13
        mov     r13, rdx
        mov     rax, qword ptr [rip + app_base]
        add     rax, 0x91bbc
        jmp     rax

# Synthetic DeviceInfo storage (0x58 bytes) for the pure-wireless warm-up.
# The cave segment is mapped RWX, so this .text buffer is writable.
        .align 8
rf_path:
        .asciz  "/tmp/aa_rf"

        .align 8
dm_info_buf:
        .zero 0x58
