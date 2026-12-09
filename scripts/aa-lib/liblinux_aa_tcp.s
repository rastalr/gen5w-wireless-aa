# SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
# SPDX-License-Identifier: AGPL-3.0-only
# liblinux-head-unit.so — AA wireless starter + self-healing TcpServer.
#
# Patches (all inside the library, AppProjection is NOT touched):
#  1. Startup hook in CAndroidAutoMain ctor `call DeviceManager::start()`
#     (0x4d9d3): create the TcpServer and start it on 0.0.0.0:5278.
#  2. Hook at DeviceManager::timerHandler entry (0x5c520): on each timer tick
#     call ensure_tcp(dm); if the TcpServer was deleted when a USB session
#     ended, it is re-created and 5278 starts listening again.
#  3. DeviceManager::setAcquirementDeviceType (0x5e056): always take the
#     setDeviceType(type) path, so WIRELESS is accepted even when the current
#     type is USB (after a wired session).
#  4. The builder also patches DeviceInfo DeviceType NONE -> WIRELESS at
#     handleDeviceStatusChange (0x62b7c), so the TCP accept initialises the
#     wireless session.
#
# Marker log: /tmp/aa_hook.log  A G D E T R (startup path), plus the timer
# hook is silent to avoid log spam.
        .intel_syntax noprefix
        .set    DM_START,      0x63050   # DeviceManager::start()
        .set    OPERATOR_NEW,  0x20030   # operator new
        .set    TCP_CTOR,      0x41f80   # TcpServer::TcpServer(IDeviceManagerCallback*)
        .set    TCP_START,     0x41c50   # TcpServer::start(char const*, int)
        .set    TCP_SIZE,      0x118
        .set    TCP_RUNNING,   0x110     # TcpServer::mThreadRun
        .set    DM_TCP,        0x30      # DeviceManager::mTcpServer
        .set    DM_WIRELESS,   0x79      # DeviceManager wireless/tcp enabled
        .set    AAM_DM,        0x80160   # CAndroidAutoMain::mDeviceManager
        .set    RETURN_PC,     0x4d9d8   # instruction after the original call

        .text
        .globl  hook
hook:
        push    r12
        push    r15
        mov     r8b, 0x41                # 'A' entered
        call    log_char
        mov     r12, [rbx + AAM_DM]
        test    r12, r12
        jz      fail
        mov     rdi, r12
        call    DM_START
        mov     r8b, 0x47                # 'G' DeviceManager::start done
        call    log_char
        mov     r15, [r12 + DM_TCP]
        test    r15, r15
        jnz     have_tcp
        mov     r8b, 0x44                # 'D' create TcpServer
        call    log_char
        mov     edi, TCP_SIZE
        call    OPERATOR_NEW
        test    rax, rax
        jz      fail
        mov     r15, rax
        mov     rdi, rax
        mov     rsi, [r12 + 0]
        call    TCP_CTOR
        mov     [r12 + DM_TCP], r15
have_tcp:
        mov     r8b, 0x45                # 'E' have TcpServer
        call    log_char
        mov     byte ptr [r12 + DM_WIRELESS], 1
        mov     rdi, r15
        cmp     byte ptr [rdi + TCP_RUNNING], 0
        jne     running
        mov     r8b, 0x54                # 'T' starting
        call    log_char
        lea     rsi, [rip + ip]
        mov     edx, 5278
        call    TCP_START
        cmp     byte ptr [r15 + TCP_RUNNING], 0
        mov     r8b, 0x46                # 'F' start left thread off
        jz      fail
running:
        mov     r8b, 0x52                # 'R' running
        call    log_char
        jmp     done
fail:
        mov     r8b, 0x21                # '!' failed
        call    log_char
done:
        pop     r15
        pop     r12
        jmp     RETURN_PC
ip:
        .asciz  "0.0.0.0"
logpath:
        .asciz  "/tmp/aa_hook.log"
log_char:
        push    rdi
        push    rsi
        push    rdx
        push    r8
        push    r9
        push    r10
        mov     r9b, r8b
        mov     eax, 257                 # openat
        mov     edi, -100
        lea     rsi, [rip + logpath]
        mov     edx, 0x441
        mov     r10d, 0x1a4
        syscall
        test    eax, eax
        js      1f
        mov     edi, eax
        sub     rsp, 16
        mov     [rsp], r9b
        mov     eax, 1
        mov     rsi, rsp
        mov     edx, 1
        syscall
        add     rsp, 16
        mov     eax, 3
        syscall
1:      pop     r10
        pop     r9
        pop     r8
        pop     rdx
        pop     rsi
        pop     rdi
        ret

# rdi = DeviceManager*.  Create + start the TcpServer if it is missing/stopped.
ensure_tcp:
        push    rbx
        push    r12
        push    r13
        mov     rbx, rdi
        test    rbx, rbx
        jz      9f
        mov     r12, [rbx + DM_TCP]
        test    r12, r12
        jnz     1f
        mov     edi, TCP_SIZE
        call    OPERATOR_NEW
        test    rax, rax
        jz      9f
        mov     r12, rax
        mov     rdi, rax
        mov     rsi, [rbx + 0]
        call    TCP_CTOR
        mov     [rbx + DM_TCP], r12
1:
        mov     byte ptr [rbx + DM_WIRELESS], 1
        cmp     byte ptr [r12 + TCP_RUNNING], 0
        jne     9f
        lea     rsi, [rip + ip]
        mov     edx, 5278
        mov     rdi, r12
        call    TCP_START
9:
        pop     r13
        pop     r12
        pop     rbx
        ret

# Entry from patched DeviceManager::timerHandler: edi=id, rsi=DeviceManager*.
        .globl  timer_hook
timer_hook:
        push    rdi
        push    rsi
        test    rsi, rsi
        jz      1f
        mov     rdi, rsi
        sub     rsp, 8
        call    ensure_tcp
        add     rsp, 8
1:
        pop     rsi
        pop     rdi
        push    r15
        push    r14
        push    r13
        push    r12
        push    rbp
        push    rbx
        sub     rsp, 0x9d8
        .byte   0xe9
        .long   0x11223344              # builder patches -> DeviceManager+0x11
timer_cont:
        .byte   0x90

        .align 8

# --- safe session teardown for re-init -------------------------------------
# init() refuses to run twice ("already started").  A wireless TCP accept must
# replace a warm initProjection() session.  Stop the old transport and release
# both shared_ptr members the same way deinit() does, but without taking the
# AAM Autolock (init() already holds it) and without shutting DeviceManager
# down (the TcpServer listener must survive).
        .set    AAM_TRANS,      0x80158   # Transport* (shared_ptr object)
        .set    AAM_TRANS_CTRL, 0x80150   # Transport shared_ptr control
        .set    AAM_GAL,        0x800b8   # GalReceiver*
        .set    AAM_GAL_CTRL,   0x800b0   # GalReceiver shared_ptr control
        .set    TRANSPORT_STOP, 0x1ec30   # Transport::requestStop()
        .set    TRANSPORT_WAIT, 0x1fc20   # Transport::waitForExit()
        .set    GAL_SHUTDOWN,   0x20760   # GalReceiver::shutdown()
        .set    SHARED_RELEASE, 0x56240   # shared_ptr release helper
        .set    INIT_CREATE,    0x4ee20   # init()+0x280: create-new path

        .align  8
# rdi = CAndroidAutoMain*
aam_teardown:
        push    rbx
        mov     rbx, rdi
        mov     rdi, [rbx + AAM_TRANS]
        test    rdi, rdi
        jz      1f
        call    TRANSPORT_STOP
        mov     rdi, [rbx + AAM_TRANS]
        call    TRANSPORT_WAIT
1:      mov     rdi, [rbx + AAM_GAL]
        test    rdi, rdi
        jz      2f
        call    GAL_SHUTDOWN
2:      cmp     qword ptr [rbx + AAM_GAL_CTRL], 0
        je      3f
        lea     rdi, [rbx + AAM_GAL_CTRL]
        call    SHARED_RELEASE
3:      mov     qword ptr [rbx + AAM_GAL_CTRL], 0
        mov     qword ptr [rbx + AAM_GAL], 0
        cmp     qword ptr [rbx + AAM_TRANS_CTRL], 0
        je      4f
        lea     rdi, [rbx + AAM_TRANS_CTRL]
        call    SHARED_RELEASE
4:      mov     qword ptr [rbx + AAM_TRANS_CTRL], 0
        mov     qword ptr [rbx + AAM_TRANS], 0
        pop     rbx
        ret

# Entered from init() at 0x4ecc9 (the "already started" branch) via a jmp.
# r14 = this, rbx = cert/key buffer, rbp = frame.  `reinit_requested` is set
# by the TcpServer accept callback, so only a real wireless accept replaces a
# warm session; a repeated HMI initProjection() keeps returning success.
        .globl  reinit_stub
reinit_stub:
        mov     al, byte ptr [rip + reinit_requested]
        mov     byte ptr [rip + reinit_requested], 0
        cmp     qword ptr [r14 + AAM_TRANS], 0
        jne     1f
        cmp     qword ptr [r14 + AAM_GAL], 0
        je      .Lcreate
1:      test    al, al
        jz      .Lignore
        mov     rdi, r14
        call    aam_teardown
.Lcreate:
        jmp     INIT_CREATE
.Lignore:
        jmp     0x4eccf                # patched "already started" -> return 1

        .align 8

# Entered from CAndroidAutoInterface::init() at 0x67d41 (the call to
# CAndroidAutoMain::init(unsigned, bool)).
#
# The warm UI bring-up (initProjection at app start, main thread) must create
# the projection window but must NOT create a GalReceiver/Controller: doing so
# and then tearing it down on the first TCP accept leaves the app with a
# dangling Controller (crash right after VERSION_RESPONSE).  The real TCP
# accept drives the interface init on the TcpServer/event thread; there we
# call the stock init normally, so the session is created once, against the
# already prepared window.
#
# Main thread  -> return false (core init skipped; window already created).
# Other thread -> tail-jump to CAndroidAutoMain::init@plt.
        .globl  iface_init_stub
iface_init_stub:
        cmp     byte ptr [rip + warm_ui], 0
        je      1f
        mov     byte ptr [rip + warm_ui], 0
        xor     eax, eax
        jmp     0x67d46                 # interface init continues, logs fail
1:
        jmp     0x20970                 # CAndroidAutoMain::init@plt

        .align 8

# Entry from patched DeviceManagerCallback::handleDeviceStatusChange
# (call site 0x62b9f): rbx = DeviceInfo*.  A wireless TCP accept carries an
# empty deviceId; calling setConnectedDeviceId("") there erases the device ID
# warmed by the USB session (e.g. the phone's AA id), so the later getDeviceInfo /
# sendBTMACAddress fails and the phone drops the session.  Keep the warmed ID
# when the incoming deviceId string is empty.
        .globl  connected_id_stub
connected_id_stub:
        mov     byte ptr [rip + reinit_requested], 1
        cmp     qword ptr [rbx + 0x10], 0
        jne     1f
        jmp     0x62ba4
1:
        call    0x213a0
        jmp     0x62ba4

        .align 8

# Diagnostic: dump the real DeviceInfo from DeviceListManager::addDeviceInfo.
# Entered by a jmp at 0x26072 (after `push r15`); rsi = DeviceInfo*.
# Emulates the overwritten `lea r15,[rsi+8]; push r14` and resumes at 0x26078.
        .globl  dump_stub
dump_stub:
        push    rbx
        push    rsi
        push    rdi
        push    rdx
        push    rcx
        push    r8
        push    r9
        push    r10
        push    r11
        mov     eax, 2                  # sys_open
        lea     rdi, [rip + devinfo_path]
        mov     esi, 0x241              # O_WRONLY|O_CREAT|O_TRUNC
        mov     edx, 0x1a4              # 0600
        syscall
        test    rax, rax
        js      1f
        mov     rbx, rax
        mov     eax, 1                  # sys_write
        mov     edi, ebx
        mov     rsi, [rsp + 56]         # saved rsi = DeviceInfo*
        mov     edx, 0x58
        syscall
        mov     eax, 3                  # sys_close
        mov     edi, ebx
        syscall
1:
        pop     r11
        pop     r10
        pop     r9
        pop     r8
        pop     rcx
        pop     rdx
        pop     rdi
        pop     rsi
        pop     rbx
        lea     r15, [rsi + 8]
        push    r14
        jmp     0x26078

        .align 8
devinfo_path:
        .asciz  "/rw_data/aa/devinfo.bin"

        .align 8
        .globl  warm_ui
warm_ui:
        .byte   0

        .align 8
reinit_requested:
        .byte   0
