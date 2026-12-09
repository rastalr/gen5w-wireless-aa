/*
 * aaprobe.c - read-only runtime inspector for the Gen5W AA core.
 *
 * Finds the CAndroidAutoMain singleton in another process by scanning its
 * writable mappings for the object's vptr (Itanium C++ ABI: _ZTV<Class>+16),
 * then reads the GalReceiver / Controller state that gates the version
 * request:
 *
 *   CAndroidAutoMain + 0x800b8  -> GalReceiver *
 *   GalReceiver     + 0x1968    -> Controller (ProtocolEndpointBase)
 *   Controller      + 0x8       -> channel-open flag (1 = opened)
 *   Controller      + 0x9       -> channel id (0 = control channel)
 *   Controller      + 0x10      -> MessageRouter *
 *
 * The tool never writes, never sends signals and never uses ptrace stop;
 * it only pread()s /proc/<pid>/mem.  Run it as root (the HU login is root).
 *
 * Build: gcc -O2 -static -s -o artifacts/aaprobe src/aaprobe.c
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_REGIONS 16384
#define SCAN_CHUNK  (1u << 20)

/* Known offsets in the Gen5W/Gen5W_L liblinux-head-unit.so build.
 * The stock and pure builds share the same vtable offset. */
#define AAM_VT_OFF   0x29cb70ULL   /* _ZTV16CAndroidAutoMain */
#define AAM_VPTR     (AAM_VT_OFF + 16) /* vptr stored in the object */
#define AAM_GAL      0x800b8ULL    /* CAndroidAutoMain::mGalReceiver */
#define AAM_TRANS    0x80158ULL    /* CAndroidAutoMain::mTransport */
#define AAM_DM       0x80160ULL    /* CAndroidAutoMain::mDeviceManager */
#define AAM_PING     0x80168ULL    /* CAndroidAutoMain::mPingChecker */

#define GAL_CTRL     0x1968ULL     /* GalReceiver::mController */
#define CTRL_OPEN    0x8ULL        /* ProtocolEndpointBase::mChannelOpened */
#define CTRL_CHAN    0x9ULL        /* ProtocolEndpointBase::mChannelId */
#define CTRL_ROUTER  0x10ULL       /* Controller::mMessageRouter */

#define RECV_CTRL_VT 0x40ae98ULL   /* _ZTV10Controller in libreceiver-lib */

typedef struct {
    uint64_t start, end, off;
    char perms[8];
    char path[512];
} Region;

static Region g_regs[MAX_REGIONS];
static int    g_nregs;
static int    g_memfd = -1;

static int load_maps(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/maps", (int)pid);

    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "aaprobe: %s: %s\n", path, strerror(errno));
        return -1;
    }

    g_nregs = 0;
    char line[1200];
    while (fgets(line, sizeof(line), f) && g_nregs < MAX_REGIONS) {
        unsigned long long start, end, off;
        char perms[8];
        char rest[512];
        rest[0] = 0;

        /* start-end perms offset dev inode path */
        int n = sscanf(line, "%llx-%llx %7s %llx %*s %*s %511[^\n]",
                       &start, &end, perms, &off, rest);
        if (n < 4)
            continue;

        Region *r = &g_regs[g_nregs++];
        r->start = start;
        r->end = end;
        r->off = off;
        strncpy(r->perms, perms, sizeof(r->perms) - 1);
        r->perms[sizeof(r->perms) - 1] = 0;

        char *p = rest;
        while (*p == ' ')
            p++;
        strncpy(r->path, p, sizeof(r->path) - 1);
        r->path[sizeof(r->path) - 1] = 0;
    }
    fclose(f);
    return 0;
}

static uint64_t lib_base(const char *needle)
{
    uint64_t best = 0;
    int have = 0;

    for (int i = 0; i < g_nregs; i++) {
        if (!strstr(g_regs[i].path, needle))
            continue;
        uint64_t b = g_regs[i].start - g_regs[i].off;
        if (!have || b < best) {
            best = b;
            have = 1;
        }
    }
    return have ? best : 0;
}

static ssize_t read_mem(uint64_t addr, void *buf, size_t len)
{
    return pread(g_memfd, buf, len, (off_t)addr);
}

static int add_hit(uint64_t *hits, int nh, int max, uint64_t obj)
{
    for (int i = 0; i < nh; i++)
        if (hits[i] == obj)
            return nh;
    if (nh < max)
        hits[nh++] = obj;
    return nh;
}

static int scan_pattern(uint64_t pattern, uint64_t *hits, int maxhits)
{
    uint8_t *buf = malloc(SCAN_CHUNK);
    if (!buf)
        return 0;

    int nh = 0;
    for (int i = 0; i < g_nregs && nh < maxhits; i++) {
        Region *r = &g_regs[i];

        /* heap/anon only: vptr instances live in writable mappings */
        if (r->perms[0] != 'r' || r->perms[3] != 'p')
            continue;

        uint64_t a = r->start;
        while (a + 8 <= r->end && nh < maxhits) {
            size_t want = (r->end - a > SCAN_CHUNK)
                          ? SCAN_CHUNK : (size_t)(r->end - a);
            ssize_t got = read_mem(a, buf, want);
            if (got <= 0) {
                a += want;
                continue;
            }

            size_t lim = (size_t)got & ~(size_t)7;
            for (size_t k = 0; k + 8 <= lim; k += 8) {
                uint64_t v;
                memcpy(&v, buf + k, 8);
                if (v == pattern)
                    nh = add_hit(hits, nh, maxhits, a + k);
            }

            if ((size_t)got < want)
                a += (uint64_t)got;
            else
                a += want;
        }
    }

    free(buf);
    return nh;
}

static void hexdump(uint64_t addr, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i += 16) {
        printf("%016llx  ", (unsigned long long)(addr + i));
        for (size_t j = 0; j < 16; j++) {
            if (i + j < n)
                printf("%02x ", b[i + j]);
            else
                printf("   ");
        }
        printf(" |");
        for (size_t j = 0; j < 16 && i + j < n; j++) {
            uint8_t c = b[i + j];
            putchar(c >= 32 && c < 127 ? c : '.');
        }
        printf("|\n");
    }
}

static int describe(uint64_t obj, int show_layout, uint64_t recv_base,
                    uint64_t field)
{
    printf("HIT  obj=%#llx\n", (unsigned long long)obj);

    if (!show_layout) {
        uint64_t v = 0;
        if (read_mem(obj + field, &v, 8) == 8)
            printf("  [+%#llx] = %#llx\n",
                   (unsigned long long)field, (unsigned long long)v);
        else
            printf("  [+%#llx] = <unreadable>\n",
                   (unsigned long long)field);
        return 0;
    }

    uint64_t gal = 0, trans = 0, dm = 0, ping = 0;
    if (read_mem(obj + AAM_GAL, &gal, 8) != 8)
        printf("  mGalReceiver: <unreadable>\n");
    if (read_mem(obj + AAM_TRANS, &trans, 8) != 8)
        trans = 0;
    if (read_mem(obj + AAM_DM, &dm, 8) != 8)
        dm = 0;
    if (read_mem(obj + AAM_PING, &ping, 8) != 8)
        ping = 0;

    printf("  mGalReceiver = %#llx   mTransport = %#llx\n",
           (unsigned long long)gal, (unsigned long long)trans);
    printf("  mDeviceMgr   = %#llx   mPing      = %#llx\n",
           (unsigned long long)dm, (unsigned long long)ping);

    if (!gal)
        return 0;

    uint64_t ctrl = gal + GAL_CTRL;
    uint64_t vptr = 0, router = 0;
    uint8_t open = 0, chan = 0;

    read_mem(ctrl, &vptr, 8);
    read_mem(ctrl + CTRL_ROUTER, &router, 8);
    read_mem(ctrl + CTRL_OPEN, &open, 1);
    read_mem(ctrl + CTRL_CHAN, &chan, 1);

    printf("  Controller   = %#llx\n", (unsigned long long)ctrl);
    printf("    vptr       = %#llx", (unsigned long long)vptr);
    if (recv_base) {
        uint64_t want = recv_base + RECV_CTRL_VT + 16;
        printf("  (expected %#llx %s)",
               (unsigned long long)want, vptr == want ? "OK" : "MISMATCH");
    }
    printf("\n");
    printf("    +8 opened  = %u\n", open);
    printf("    +9 channel = %u\n", chan);
    printf("    +0x10 router = %#llx\n", (unsigned long long)router);

    return 0;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
        "usage: %s PID [options]\n"
        "\n"
        "  --lib NAME      library path substring (default liblinux-head-unit)\n"
        "  --vt HEX        vtable symbol offset (default %#llx)\n"
        "  --pattern HEX   scan for a raw 8-byte value instead of a vtable\n"
        "  --field OFF     field offset to report for raw patterns\n"
        "  --limit N       stop after N hits (default 8)\n"
        "  --watch MS      keep polling the found object every MS milliseconds\n"
        "  --dump ADDR LEN hexdump LEN bytes at ADDR and exit\n"
        "\n"
        "Examples:\n"
        "  %s 10275\n"
        "  %s 10275 --watch 500\n"
        "  %s 10275 --dump 0x7f0000000000 256\n",
        argv0, (unsigned long long)AAM_VT_OFF, argv0, argv0, argv0);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    pid_t pid = (pid_t)strtol(argv[1], NULL, 0);
    if (pid <= 0) {
        fprintf(stderr, "aaprobe: bad pid '%s'\n", argv[1]);
        return 2;
    }

    const char *libname = "liblinux-head-unit";
    uint64_t vt_off = AAM_VT_OFF;
    uint64_t pattern = 0;
    int have_pattern = 0;
    uint64_t field = AAM_GAL;
    int limit = 8;
    int watch_ms = 0;
    uint64_t dump_addr = 0, dump_len = 0;
    int have_dump = 0;

    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--lib") && i + 1 < argc) {
            libname = argv[++i];
        } else if (!strcmp(argv[i], "--vt") && i + 1 < argc) {
            vt_off = strtoull(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--pattern") && i + 1 < argc) {
            pattern = strtoull(argv[++i], NULL, 0);
            have_pattern = 1;
        } else if (!strcmp(argv[i], "--field") && i + 1 < argc) {
            field = strtoull(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--limit") && i + 1 < argc) {
            limit = (int)strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--watch") && i + 1 < argc) {
            watch_ms = (int)strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--dump") && i + 2 < argc) {
            dump_addr = strtoull(argv[++i], NULL, 0);
            dump_len = strtoull(argv[++i], NULL, 0);
            have_dump = 1;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    char mempath[64];
    snprintf(mempath, sizeof(mempath), "/proc/%d/mem", (int)pid);
    g_memfd = open(mempath, O_RDONLY);
    if (g_memfd < 0) {
        fprintf(stderr, "aaprobe: %s: %s (run as root)\n",
                mempath, strerror(errno));
        return 1;
    }

    if (have_dump) {
        uint8_t *b = malloc(dump_len ? dump_len : 1);
        if (!b) return 1;
        ssize_t got = read_mem(dump_addr, b, dump_len);
        if (got <= 0) {
            fprintf(stderr, "aaprobe: read %#llx/%llu failed: %s\n",
                    (unsigned long long)dump_addr,
                    (unsigned long long)dump_len, strerror(errno));
            return 1;
        }
        hexdump(dump_addr, b, (size_t)got);
        free(b);
        return 0;
    }

    if (load_maps(pid) != 0)
        return 1;

    uint64_t base = lib_base(libname);
    uint64_t recv_base = lib_base("libreceiver-lib");

    if (!have_pattern) {
        if (!base) {
            fprintf(stderr, "aaprobe: '%s' not mapped in pid %d\n",
                    libname, (int)pid);
            return 1;
        }
        pattern = base + vt_off + 16; /* vptr = vtable + 16 (Itanium ABI) */
    }

    printf("pid=%d  base(%s)=%#llx  pattern=%#llx  field=%#llx\n",
           (int)pid, libname, (unsigned long long)base,
           (unsigned long long)pattern, (unsigned long long)field);

    uint64_t hits[64];
    int nh = scan_pattern(pattern, hits, limit < 64 ? limit : 64);
    if (nh == 0) {
        printf("no object found\n");
        return 1;
    }

    for (int i = 0; i < nh; i++)
        describe(hits[i], !have_pattern || field == AAM_GAL, recv_base, field);

    if (watch_ms > 0) {
        unsigned iter = 0;
        for (;;) {
            usleep((useconds_t)watch_ms * 1000);
            printf("--- t=%u ---\n", ++iter);
            for (int i = 0; i < nh; i++)
                describe(hits[i], !have_pattern || field == AAM_GAL, recv_base, field);
            fflush(stdout);
        }
    }

    close(g_memfd);
    return 0;
}
