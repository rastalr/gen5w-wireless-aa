/* SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors */
/* SPDX-License-Identifier: AGPL-3.0-only */
/*
 * AppProjection runtime shim for liblinux-head-unit.so.
 *
 * Runs from the library's DT_INIT (cave).  It parses /proc/self/maps to find
 * the (ASLR) base of /app/bin/AppProjection and patches the entry of
 * CAAPCtrlBase::setBTConnectInfo (app+0x91bb0) with a jump to app_hook.
 *
 * The app binary is RSA-signed and cannot be patched on disk.  No libc
 * dependency: raw syscalls only.
 */
typedef unsigned long u64;

static inline long sc1(long n, long a)
{
    register long rax asm("rax") = n;
    register long rdi asm("rdi") = a;
    asm volatile("syscall" : "+r"(rax) : "r"(rdi) : "rcx", "r11", "memory");
    return rax;
}

static inline long sc3(long n, long a, long b, long c)
{
    register long rax asm("rax") = n;
    register long rdi asm("rdi") = a;
    register long rsi asm("rsi") = b;
    register long rdx asm("rdx") = c;
    asm volatile("syscall" : "+r"(rax) : "r"(rdi), "r"(rsi), "r"(rdx)
                 : "rcx", "r11", "memory");
    return rax;
}

static long sys_open(const char *p, long flags, long mode)
{
    return sc3(2, (long)p, flags, mode);
}
static long sys_read(long fd, void *p, long n) { return sc3(0, fd, (long)p, n); }
static long sys_write(long fd, const void *p, long n) { return sc3(1, fd, (long)p, n); }
static long sys_close(long fd) { return sc1(3, fd); }
static long sys_mprotect(void *p, long n, long prot) { return sc3(10, (long)p, n, prot); }
static long sys_dup2(long oldfd, long newfd) { return sc3(33, oldfd, newfd, 0); }
static long sys_time(void) { return sc1(201, 0); }

/* Defined in liblinux_apphook.s (same cave, writable segment). */
extern void app_hook(void);
extern unsigned long get_lib_base(void);
extern unsigned long get_app_hook(void);

/* Writable cave data, kept in .text so objcopy -j .text carries it. */
unsigned long app_base __attribute__((section(".text"))) = 0;
unsigned long app_start_time __attribute__((section(".text"))) = 0;
unsigned char app_tried __attribute__((section(".text"))) = 0;
unsigned char app_enable __attribute__((section(".text"))) = 0;

static int starts_with(const char *s, const char *p)
{
    while (*p) {
        if (*s++ != *p++) return 0;
    }
    return 1;
}

static void log_marker(const char *s, int len)
{
    long fd = sys_open("/tmp/aa_apphook.log", 0x441, 0644);
    if (fd < 0) return;
    sys_write(fd, s, len);
    sys_close(fd);
}

/* Called from app_hook (asynchronous signal-style context, but on the app
 * thread).  Writes one binary record to /tmp/aa_apphook.log. */
void app_log(const void *p, long n)
{
    long fd = sys_open("/tmp/aa_apphook.log", 0x441, 0644);
    if (fd < 0) return;
    sys_write(fd, p, n);
    sys_close(fd);
}

static int read_sink_id(void);
static void patch_sink_surface_id(unsigned id);

static void shim_init(void)
{
    char buf[16384];
    const char *needle = "/app/bin/AppProjection";
    long fd = sys_open("/proc/self/maps", 0, 0);
    long n;
    long i;

    if (fd < 0) return;
    n = sys_read(fd, buf, sizeof(buf) - 1);
    sys_close(fd);
    if (n <= 0) return;
    buf[n] = 0;

    for (i = 0; i + 32 < n; i++) {
        if (buf[i] == '/' && starts_with(buf + i, needle)) {
            long ls = i;
            u64 base = 0;
            long p;
            int ok = 1;
            while (ls > 0 && buf[ls - 1] != '\n') ls--;
            p = ls;
            while (p < i && buf[p] != '-') {
                int c = (unsigned char)buf[p++];
                int v;
                if (c >= '0' && c <= '9') v = c - '0';
                else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
                else { ok = 0; break; }
                base = (base << 4) | (u64)v;
            }
            if (!ok || !base) break;
            app_base = base;
            break;
        }
    }

    if (!app_base) return;
    app_start_time = (unsigned long)sys_time();
    log_marker("I", 1);

    {
        int sid = read_sink_id();
        if (sid) patch_sink_surface_id((unsigned)sid);
    }

    /* Diagnostic by default.  The hook only calls into the app when this
     * file exists at library-init time; create it and restart the app to
     * enable the automatic projection start. */
    {
        long e = sys_open("/rw_data/aa/aa_autostart_enable", 0, 0);
        if (e >= 0) {
            app_enable = 1;
            sys_close(e);
            log_marker("E", 1);
        }
    }

    if (sys_mprotect((void *)((app_base + 0x91bb0UL) & ~0xfffUL), 0x1000, 7) < 0) {
        log_marker("M", 1);
        return;
    }
    {
        unsigned char *p = (unsigned char *)(app_base + 0x91bb0UL);
        u64 hook = (u64)get_app_hook();
        p[0] = 0x48; p[1] = 0xB8;              /* movabs rax, imm64 */
        *(u64 *)(p + 2) = hook;
        p[10] = 0xFF; p[11] = 0xE0;            /* jmp rax */
    }
    log_marker("P", 1);
}


/* Optional runtime override of the hardcoded mfxsink ivi-surface-id (4010)
 * in AppProjection's .rodata pipeline strings.  Value is read from
 * /rw_data/aa/aa_sink_surface_id (4 decimal digits).  The app binary is
 * signed, so this is done in memory from the library DT_INIT. */
static int read_sink_id(void)
{
    long fd = sys_open("/rw_data/aa/aa_sink_surface_id", 0, 0);
    char b[16];
    long n;
    int v = 0, i = 0;
    if (fd < 0) return 0;
    n = sys_read(fd, b, sizeof(b) - 1);
    sys_close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    while (i < n && b[i] >= '0' && b[i] <= '9') {
        v = v * 10 + (b[i] - '0');
        i++;
    }
    if (i == 0 || v < 1000 || v > 9999) return 0;
    return v;
}

static void patch_sink_surface_id(unsigned id)
{
    unsigned long page = (app_base + 0x1b9000UL) & ~0xfffUL;
    char d[4];
    char *p1 = (char *)(app_base + 0x1b946eUL);
    char *p2 = (char *)(app_base + 0x1b955eUL);
    if (sys_mprotect((void *)page, 0x3000, 7) < 0) return;
    if (!(p1[0] == '4' && p1[1] == '0' && p1[2] == '1' && p1[3] == '0' &&
          p2[0] == '4' && p2[1] == '0' && p2[2] == '1' && p2[3] == '0')) {
        log_marker("X", 1);
        return;
    }
    d[0] = (char)('0' + (id / 1000) % 10);
    d[1] = (char)('0' + (id / 100) % 10);
    d[2] = (char)('0' + (id / 10) % 10);
    d[3] = (char)('0' + id % 10);
    p1[0] = d[0]; p1[1] = d[1]; p1[2] = d[2]; p1[3] = d[3];
    p2[0] = d[0]; p2[1] = d[1]; p2[2] = d[2]; p2[3] = d[3];
    log_marker("S", 1);
}

/* DT_INIT replacement: run the stock library init first, then patch the app. */
void app_shim_init(void)
{
    /* AppProjection's stdout/stderr are /dev/null in the stock launcher;
     * keep a diagnostic copy of the library/app init logs for AA work. */
    long dfd = sys_open("/tmp/aa_projection.err", 0x441, 0644);
    if (dfd >= 0) {
        sys_dup2(dfd, 2);
        sys_close(dfd);
    }

    unsigned long lib_base = get_lib_base();
    void (*orig_init)(void) = (void (*)(void))(lib_base + 0x1eb98UL);
    orig_init();
    shim_init();
}
