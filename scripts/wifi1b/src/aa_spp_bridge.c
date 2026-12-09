/* SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * aa_spp_bridge — capture/forward the SPP bytes tapped by the patched vbtd.
 *
 * The patched vbtd (Ioniq 6 CarPlay recipe, stock vbtd-51 55e21d07…) writes
 * records to /run/iap2bt/rx:
 *
 *   u16 event | u16 len | u16 arg | u16 channel | payload[len]
 *
 *   event 3  = UIPC_RX_DATA (inline or drained); arg is the BT_HDR offset,
 *              0 for drained records. The payload is the SPP byte stream.
 *   event 4  = UIPC_RX_DATA_READY marker.
 *   0xF0     = open_kick (arg = UIPC_Ioctl result)
 *   0xF1     = TX send result (arg = result)
 *   0xF2     = TX thread started
 *   other    = marker only.
 *
 * TX frames for the patched vbtd's TX thread are fixed 1028-byte writes to
 * /run/iap2bt/tx: u16 channel | u16 len | 1024 payload. The TX thread calls
 * BrcmSpp_send(connection, data, len) with vbtd's own flow control.
 *
 * AP credentials are read at runtime from /rw_data/wifi1b/config.conf and
 * the BSSID from /sys/class/net/wlan0/address; no credentials are compiled
 * into the binary.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

#define RUN_DIR   "/run/iap2bt"
#define RX_FIFO   RUN_DIR "/rx"
#define TX_FIFO   RUN_DIR "/tx"
#define TX_LOCK   RUN_DIR "/txlock"
#define LOG_DIR   "/rw_data/aa"
#define LOG_PATH  LOG_DIR "/aa_spp.log"

#define RX_BUF    (64u * 1024u)
#define TX_FRAME  1028u
#define TX_PAYLOAD 1024u

static int log_fd = -1;

static void log_open(void)
{
    mkdir(LOG_DIR, 0755);
    log_fd = open(LOG_PATH, O_CREAT | O_APPEND | O_WRONLY | O_CLOEXEC, 0644);
}

static void log_write(const char *p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(log_fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

static void log_line(const char *fmt, ...)
{
    if (log_fd < 0) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0) log_write(line, (size_t)n);
}

static void log_hex(const char *tag, uint16_t ch, const unsigned char *buf,
                    size_t n)
{
    if (log_fd < 0) return;
    char line[512];
    size_t used = (size_t)snprintf(line, sizeof(line), "%s ch=%u len=%zu:",
                                   tag, (unsigned)ch, n);
    size_t limit = n < 96u ? n : 96u;
    for (size_t i = 0; i < limit && used + 4 < sizeof(line); i++)
        used += (size_t)snprintf(line + used, sizeof(line) - used,
                                 " %02x", buf[i]);
    if (n > limit && used + 4 < sizeof(line))
        used += (size_t)snprintf(line + used, sizeof(line) - used, " ...");
    line[used++] = '\n';
    log_write(line, used);
}

static int open_rx(void)
{
    /* O_RDWR keeps a reader present even before vbtd connects, so the tap's
     * O_WRONLY|O_NONBLOCK open never fails with ENXIO. */
    return open(RX_FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC);
}

static int tx_send(uint16_t ch, const unsigned char *data, size_t len)
{
    if (len == 0 || len > TX_PAYLOAD) return -1;
    /* vbtd starts its TX thread on the SPP connection, a moment after the
     * open-kick reaches us.  Wait (bounded) for the reader instead of failing
     * immediately, but never block forever like a plain O_WRONLY open. */
    int fd = -1;
    for (int i = 0; i < 300; i++) {
        fd = open(TX_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) break;
        if (errno != ENXIO && errno != EAGAIN) return -1;
        usleep(5000);
    }
    if (fd < 0) return -1;
    unsigned char frame[TX_FRAME];
    memset(frame, 0, sizeof(frame));
    frame[0] = (unsigned char)(ch & 0xff);
    frame[1] = (unsigned char)(ch >> 8);
    frame[2] = (unsigned char)(len & 0xff);
    frame[3] = (unsigned char)(len >> 8);
    memcpy(frame + 4, data, len);
    ssize_t w = -1;
    for (int i = 0; i < 300; i++) {
        w = write(fd, frame, sizeof(frame));
        if (w == (ssize_t)sizeof(frame)) break;
        if (w >= 0 || (errno != EAGAIN && errno != ENXIO)) break;
        usleep(5000);
    }
    close(fd);
    return w == (ssize_t)sizeof(frame) ? 0 : -1;
}


/* ---- Android Auto wireless SPP bootstrap (from WirelessAndroidAutoDongle) ----
 * Framing: BE u16 payload_len | BE u16 message_id | protobuf payload.
 * On SPP open the head unit sends WifiStartRequest (1) with the AA TCP IP/port.
 * The phone answers WifiInfoRequest (2); we answer WifiInfoResponse (3) with
 * the Wi-Fi AP credentials.
 */
#define CFG_PATH     "/rw_data/wifi1b/config.conf"
#define BSSID_PATH   "/sys/class/net/wlan0/address"
#define AA_AP_IP     "10.42.0.1"
#define AA_TCP_PORT  5277
#define AA_SEC_WPA2  8
#define AA_AP_STATIC 0

static char g_ssid[80] = "IONIQ5-AP";
static char g_psk[160];
static char g_bssid[32];

static void chomp(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                 s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = 0;
}

static int load_ap_config(void)
{
    FILE *f = fopen(CFG_PATH, "r");
    char line[256];
    if (!f) {
        log_line("config open failed: %s\n", strerror(errno));
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        chomp(line);
        if (!strncmp(line, "carplay_ssid=", 13)) {
            size_t n = strlen(line + 13);
            if (n >= sizeof(g_ssid)) n = sizeof(g_ssid) - 1;
            memcpy(g_ssid, line + 13, n);
            g_ssid[n] = 0;
        } else if (!strncmp(line, "carplay_psk=", 12)) {
            size_t n = strlen(line + 12);
            if (n >= sizeof(g_psk)) n = sizeof(g_psk) - 1;
            memcpy(g_psk, line + 12, n);
            g_psk[n] = 0;
        }
    }
    fclose(f);
    if (!g_ssid[0])
        snprintf(g_ssid, sizeof(g_ssid), "IONIQ5-AP");
    if (!g_psk[0]) {
        log_line("carplay_psk missing in %s\n", CFG_PATH);
        return -1;
    }
    return 0;
}

static int load_bssid(void)
{
    FILE *f = fopen(BSSID_PATH, "r");
    if (!f) {
        log_line("bssid open failed: %s\n", strerror(errno));
        return -1;
    }
    if (!fgets(g_bssid, sizeof(g_bssid), f)) {
        fclose(f);
        log_line("bssid read failed\n");
        return -1;
    }
    fclose(f);
    chomp(g_bssid);
    if (strlen(g_bssid) != 17) {
        log_line("bssid invalid: %s\n", g_bssid);
        return -1;
    }
    return 0;
}

static int ap_channel_mhz(void)
{
    FILE *f;
    char b[4096];
    char line[128];
    size_t n;
    int band = 0, ch = 0;

    f = fopen(CFG_PATH, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            sscanf(line, "carplay_band=%d", &band);
            sscanf(line, "carplay_channel=%d", &ch);
        }
        fclose(f);
        if (ch > 0 && ch <= 14 && band == 2) return 2407 + ch * 5;
        if (ch >= 32 && ch <= 177)           return 5000 + ch * 5;
    }

    f = popen("iw dev wlan0 info 2>/dev/null", "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *c = strstr(line, "channel ");
            char *br;
            if (!c) continue;
            br = strchr(c, '(');
            if (br) {
                int v = atoi(br + 1);
                if (v >= 2400 && v <= 5900) { pclose(f); return v; }
            }
        }
        pclose(f);
    }

    f = fopen("/rw_data/wifi1b/status.json", "r");
    if (!f) return 5180;
    n = fread(b, 1, sizeof(b) - 1, f);
    fclose(f);
    b[n] = 0;
    char *p = strstr(b, "\"ap_frequency\":");
    if (p) {
        int v = atoi(p + 15);
        if (v >= 2400 && v <= 5900) return v;
    }
    return 5180;
}

static size_t pb_varint(unsigned char *out, uint64_t v)
{
    size_t n = 0;
    do {
        unsigned char b = (unsigned char)(v & 0x7f);
        v >>= 7;
        if (v) b |= 0x80;
        out[n++] = b;
    } while (v);
    return n;
}

static size_t pb_str(unsigned char *out, size_t cap, unsigned field,
                     const char *s)
{
    size_t len = strlen(s);
    size_t n = 0;
    if (n + 10 + len > cap) return 0;
    n += pb_varint(out + n, ((uint64_t)field << 3) | 2);
    n += pb_varint(out + n, len);
    memcpy(out + n, s, len);
    return n + len;
}

static size_t pb_int(unsigned char *out, size_t cap, unsigned field,
                     uint64_t v)
{
    size_t n = 0;
    if (n + 20 > cap) return 0;
    n += pb_varint(out + n, ((uint64_t)field << 3) | 0);
    n += pb_varint(out + n, v);
    return n;
}

/* length-delimited embedded message */
static size_t pb_msg(unsigned char *out, size_t cap, unsigned field,
                     const unsigned char *data, size_t len)
{
    size_t n = 0;
    if (n + 10 + len > cap) return 0;
    n += pb_varint(out + n, ((uint64_t)field << 3) | 2);
    n += pb_varint(out + n, len);
    memcpy(out + n, data, len);
    return n + len;
}

static void aa_send_message(uint16_t ch, uint16_t id,
                            const unsigned char *payload, size_t len)
{
    if (len > 512) return;
    unsigned char msg[4 + 512];
    msg[0] = (unsigned char)(len >> 8);
    msg[1] = (unsigned char)(len & 0xff);
    msg[2] = (unsigned char)(id >> 8);
    msg[3] = (unsigned char)(id & 0xff);
    memcpy(msg + 4, payload, len);
    if (tx_send(ch, msg, len + 4) != 0)
        log_line("tx: aa message %u failed\n", id);
}

static size_t build_wpp_endpoint(unsigned char *out, size_t cap)
{
    /* WifiProjectionProtocolInfo {1: ip_address string, 2: port int32} */
    size_t n = 0;
    n += pb_str(out + n, cap - n, 1, AA_AP_IP);
    n += pb_int(out + n, cap - n, 2, AA_TCP_PORT);
    return n;
}

static void aa_on_open(uint16_t ch)
{
    /* Reference (openautolink / gearhead): WPP 4.1; the endpoint rides in
     * WifiVersionRequest field 6 as WifiProjectionProtocolInfo{ip,port}. */
    unsigned char ep[32];
    size_t en = build_wpp_endpoint(ep, sizeof(ep));

    unsigned char v[64];
    size_t m = 0;
    m += pb_int(v + m, sizeof(v) - m, 1, 4);   /* major_version */
    m += pb_int(v + m, sizeof(v) - m, 2, 1);   /* minor_version */
    m += pb_msg(v + m, sizeof(v) - m, 6, ep, en); /* wpp_info */
    aa_send_message(ch, 4, v, m);          /* WifiVersionRequest */
    log_line("aa: WifiVersionRequest ch=%u major=4 minor=1 endpoint=%s:%u\n",
             ch, AA_AP_IP, AA_TCP_PORT);
}

static void aa_on_rx(uint16_t ch, const unsigned char *d, size_t n)
{
    if (n < 4) return;
    unsigned total = ((unsigned)d[0] << 8) | d[1];
    unsigned id = ((unsigned)d[2] << 8) | d[3];
    log_line("aa: message id=%u total=%u\n", id, total);
    if (id == 5) {                         /* WifiVersionResponse */
        unsigned char ep[32];
        size_t en = build_wpp_endpoint(ep, sizeof(ep));

        unsigned char ap[256];
        size_t an = 0;
        an += pb_str(ap + an, sizeof(ap) - an, 1, g_ssid);
        an += pb_str(ap + an, sizeof(ap) - an, 2, g_psk);
        an += pb_str(ap + an, sizeof(ap) - an, 3, g_bssid);
        an += pb_int(ap + an, sizeof(ap) - an, 4, AA_SEC_WPA2);
        an += pb_int(ap + an, sizeof(ap) - an, 6,
                     (uint64_t)ap_channel_mhz());

        unsigned char s[512];
        size_t sn = 0;
        sn += pb_str(s + sn, sizeof(s) - sn, 1, AA_AP_IP);
        sn += pb_int(s + sn, sizeof(s) - sn, 2, AA_TCP_PORT);
        sn += pb_int(s + sn, sizeof(s) - sn, 3, 0);      /* status */
        sn += pb_msg(s + sn, sizeof(s) - sn, 4, ep, en); /* wpp_info */
        sn += pb_msg(s + sn, sizeof(s) - sn, 5, ap, an); /* access_point_info */
        aa_send_message(ch, 1, s, sn);      /* WifiStartRequest */
        log_line("aa: WifiStartRequest ch=%u ip=%s port=%u channel=%d\n",
                 ch, AA_AP_IP, AA_TCP_PORT, ap_channel_mhz());
        return;
    }
    if (id != 2) return;                   /* WifiInfoRequest */
    unsigned char p[256];
    size_t k = 0;
    k += pb_str(p + k, sizeof(p) - k, 1, g_ssid);
    k += pb_str(p + k, sizeof(p) - k, 2, g_psk);
    k += pb_str(p + k, sizeof(p) - k, 3, g_bssid);
    k += pb_int(p + k, sizeof(p) - k, 4, AA_SEC_WPA2);
    k += pb_int(p + k, sizeof(p) - k, 5, AA_AP_STATIC);
    aa_send_message(ch, 3, p, k);          /* WifiInfoResponse */
    log_line("aa: WifiInfoResponse ch=%u ssid=%s\n", ch, g_ssid);
}

static void handle_record(const unsigned char *rec, size_t avail)
{
    if (avail < 8) return;
    uint16_t ev = (uint16_t)(rec[0] | (rec[1] << 8));
    uint16_t len = (uint16_t)(rec[2] | (rec[3] << 8));
    uint16_t arg = (uint16_t)(rec[4] | (rec[5] << 8));
    uint16_t ch = (uint16_t)(rec[6] | (rec[7] << 8));

    if (ev == 3) {
        if (avail < 8u + len) return;
        log_hex("rx", ch, rec + 8, len);
        aa_on_rx(ch, rec + 8, len);
    } else {
        log_line("marker ev=0x%02x arg=%u ch=%u\n", ev, arg, ch);
        if (ev == 0xF0)
            aa_on_open(ch);
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    mkdir(RUN_DIR, 0755);
    /* Singleton: the keepalive and a manual start must not both tap the RX
     * FIFO (two readers would split the SPP records). */
    int lock_fd = open(RUN_DIR "/bridge.lock",
                       O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0)
        return 0;
    if (mkfifo(RX_FIFO, 0666) != 0 && errno != EEXIST)
        return 1;
    if (mkfifo(TX_FIFO, 0666) != 0 && errno != EEXIST)
        return 1;
    chmod(RX_FIFO, 0666);
    chmod(TX_FIFO, 0666);
    log_open();
    log_line("aa_spp_bridge start\n");
    if (load_ap_config() != 0 || load_bssid() != 0) {
        log_line("aa_spp_bridge: AP config/BSSID unavailable; exiting\n");
        return 1;
    }
    log_line("ap ssid=%s bssid=%s channel=%d\n",
             g_ssid, g_bssid, ap_channel_mhz());

    int rx = open_rx();
    if (rx < 0) {
        log_line("open rx failed: %s\n", strerror(errno));
        return 1;
    }
    struct stat rx_st;
    ino_t rx_ino = (stat(RX_FIFO, &rx_st) == 0) ? rx_st.st_ino : 0;

    unsigned char buf[RX_BUF];
    size_t used = 0;

    for (;;) {
        /* vbtd may recreate the RX FIFO across restarts; follow the inode. */
        struct stat st;
        if (stat(RX_FIFO, &st) == 0 && st.st_ino != rx_ino) {
            int nrx = open_rx();
            if (nrx >= 0) {
                close(rx);
                rx = nrx;
                rx_ino = st.st_ino;
                used = 0;
                log_line("rx fifo reopened (inode changed)\n");
            }
        }
        struct pollfd p = {.fd = rx, .events = POLLIN};
        int pr = poll(&p, 1, 500);
        if (pr < 0) {
            if (errno == EINTR) continue;
            log_line("poll failed: %s\n", strerror(errno));
            break;
        }
        if (pr == 0) continue;

        if (p.revents & (POLLHUP | POLLERR)) {
            /* No writer at the moment; keep the read end open and wait. */
            usleep(200000);
            continue;
        }
        if (!(p.revents & POLLIN)) continue;

        ssize_t n = read(rx, buf + used, sizeof(buf) - used);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            log_line("read failed: %s\n", strerror(errno));
            break;
        }
        if (n == 0) continue;
        used += (size_t)n;

        size_t pos = 0;
        while (used - pos >= 8) {
            uint16_t ev = (uint16_t)(buf[pos] | (buf[pos + 1] << 8));
            uint16_t len = (uint16_t)(buf[pos + 2] | (buf[pos + 3] << 8));
            size_t need = 8u + (ev == 3 ? len : 0u);
            if (ev == 3 && len > TX_PAYLOAD) {
                log_line("drop oversize record len=%u\n", len);
                used = 0;
                break;
            }
            if (used - pos < need) break;
            handle_record(buf + pos, used - pos);
            pos += need;
        }
        if (pos > 0 && pos < used)
            memmove(buf, buf + pos, used - pos);
        used -= pos;
        if (used == sizeof(buf)) {
            log_line("rx buffer overflow; reset\n");
            used = 0;
        }
    }

    log_line("aa_spp_bridge stop\n");
    close(rx);
    return 0;
}
