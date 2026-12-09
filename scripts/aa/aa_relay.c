/* SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * aa_relay — plaintext AA relay, connect-on-accept variant.
 *
 * Why this differs from aa_raw_pre3:
 *   The stock AA transport starts its readahead thread right after init()
 *   and treats a non-blocking read with no data (EAGAIN) as a fatal
 *   connection error.  If the relay connects to the core *before* the phone
 *   is there, the core sends VERSION_REQUEST, the readahead sees no reply
 *   yet and tears the session down (the socket itself stays open, which
 *   then makes the relay talk into a dead session).
 *
 *   Therefore: listen on :5277, wait for the phone, and only then connect
 *   to the core on 127.0.0.1:5278.  The core's first accept therefore
 *   happens at the same moment the phone is already waiting for bytes, so
 *   the VERSION_REQUEST is delivered and the phone's answer arrives
 *   promptly.
 *
 * - suppresses consecutive duplicate AA frames (core -> phone)
 * - closes the core socket when the phone goes away, so the next phone
 *   connection starts a fresh core init (v5 lib supports re-init)
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define LISTEN_PORT 5277
#define CORE_PORT   5278
#define LOG_PATH    "/tmp/aa_relay.log"

static FILE *logf;
static unsigned char g_last[4096];
static int g_lastlen;

static void logmsg(const char *fmt, ...)
{
    va_list ap;
    if (!logf) return;
    va_start(ap, fmt);
    vfprintf(logf, fmt, ap);
    va_end(ap);
    fputc('\n', logf);
    fflush(logf);
}

static void log_hex(const char *tag, const unsigned char *b, int n)
{
    char h[3 * 33];
    int i, m = n < 32 ? n : 32;
    for (i = 0; i < m; i++) snprintf(h + i * 3, 4, "%02x ", b[i]);
    h[m * 3] = 0;
    logmsg("%s n=%d: %s", tag, n, h);
}

static int set_nonblock(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int set_block(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Connect to the core.  The listener is local, so this should be instant;
 * retry briefly in case the app is still bringing the TcpServer up. */
static int connect_core(void)
{
    int attempt;
    for (attempt = 0; attempt < 40; attempt++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sa;
        if (fd < 0) return -1;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(CORE_PORT);
        inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
        if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
            set_nonblock(fd);
            return fd;
        }
        close(fd);
        usleep(250000);
    }
    return -1;
}

/* Wait for writability and write everything.  The target socket is
 * non-blocking; EAGAIN must not drop bytes (the old pre3 write_all
 * returned a short count and silently lost data). */
static int write_all(int fd, const unsigned char *b, int n)
{
    int off = 0;
    while (off < n) {
        ssize_t w = write(fd, b + off, (size_t)(n - off));
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd p = { fd, POLLOUT, 0 };
                if (poll(&p, 1, 2000) <= 0) return -1;
                continue;
            }
            return -1;
        }
        off += (int)w;
    }
    return off;
}

/* Send AA frames, suppressing consecutive duplicates (core -> phone).
 * A non-frame tail is forwarded as-is. */
static int send_unique(int fd, const unsigned char *b, int n)
{
    int off = 0;
    while (off + 4 <= n) {
        int flen = (((int)b[off + 2] << 8) | b[off + 3]) + 4;
        if (flen < 4 || flen > (int)sizeof(g_last) || off + flen > n) break;
        if (g_lastlen == flen && memcmp(b + off, g_last, (size_t)flen) == 0) {
            logmsg("skipped duplicate frame len=%d", flen);
        } else {
            if (write_all(fd, b + off, flen) < 0) return -1;
            memcpy(g_last, b + off, (size_t)flen);
            g_lastlen = flen;
        }
        off += flen;
    }
    if (off < n && write_all(fd, b + off, n - off) < 0) return -1;
    return 0;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    logf = fopen(LOG_PATH, "w");
    logmsg("aa_relay start (connect-on-accept)");

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    if (lfd < 0) return 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(LISTEN_PORT);
    if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
        listen(lfd, 8) < 0) {
        logmsg("listen failed %s", strerror(errno));
        return 1;
    }
    set_nonblock(lfd);
    logmsg("listening on %d -> %d", LISTEN_PORT, CORE_PORT);

    int core = -1, phone = -1;

    for (;;) {
        struct pollfd p[3];
        int n = 0, ci = -1, pi = -1;
        p[n].fd = lfd; p[n].events = POLLIN; p[n].revents = 0; n++;
        if (core >= 0) {
            ci = n; p[n].fd = core; p[n].events = POLLIN; p[n].revents = 0; n++;
        }
        if (phone >= 0) {
            pi = n; p[n].fd = phone; p[n].events = POLLIN; p[n].revents = 0; n++;
        }
        if (poll(p, (nfds_t)n, 250) < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (p[0].revents & POLLIN) {
            struct sockaddr_in ca;
            socklen_t cl = sizeof(ca);
            int fd = accept(lfd, (struct sockaddr *)&ca, &cl);
            if (fd >= 0) {
                set_nonblock(fd);
                logmsg("accept from %s:%d", inet_ntoa(ca.sin_addr),
                       ntohs(ca.sin_port));
                if (phone >= 0) close(phone);
                phone = fd;
                g_lastlen = 0;

                if (core >= 0) { close(core); core = -1; }
                logmsg("connecting core");
                core = connect_core();
                if (core < 0) {
                    logmsg("core connect failed; dropping phone");
                    close(phone); phone = -1;
                } else {
                    logmsg("core connected");
                }
            }
        }

        if (ci >= 0 && (p[ci].revents & (POLLIN | POLLHUP | POLLERR))) {
            unsigned char b[16384];
            ssize_t r = read(core, b, sizeof(b));
            if (r > 0) {
                log_hex("core", b, (int)r);
                if (phone >= 0) {
                    if (send_unique(phone, b, (int)r) < 0) {
                        close(phone); phone = -1;
                    }
                }
            } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                logmsg("core closed");
                close(core); core = -1;
                g_lastlen = 0;
                if (phone >= 0) { close(phone); phone = -1; }
            }
        }

        if (pi >= 0 && (p[pi].revents & (POLLIN | POLLHUP | POLLERR))) {
            unsigned char b[16384];
            ssize_t r = read(phone, b, sizeof(b));
            if (r > 0) {
                log_hex("phone", b, (int)r);
                if (core >= 0 && write_all(core, b, (int)r) < 0) {
                    close(core); core = -1;
                }
            } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                logmsg("phone closed -> close core for a fresh init");
                close(phone); phone = -1;
                if (core >= 0) { close(core); core = -1; }
                g_lastlen = 0;
            }
        }
    }
    return 0;
}
