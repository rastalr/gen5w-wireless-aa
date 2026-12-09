/* SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * aa_spp_bridge — PTY + SPP datagram bridge for the wireless AA path.
 *
 *   /dev/aa_rfcomm (PTY slave) <-> app/HMI
 *   PTY master RX  -> vbtd SerialPort.SendData (D-Bus) -> phone
 *   phone SPP RX   -> /run/wifi1b/aa/rx.sock datagram -> PTY master
 *
 * The datagram protocol is the C3 hook protocol:
 *   "W1BSPP01" (8) | payload_len LE32 (4) | peer (17) | uuid_kind (1) |
 *   reserved (2) | payload.
 *
 * The bridge deliberately does not link libdbus.  It execs dbus-send for the
 * low-rate AA handshake TX path, so it stays a static, dependency-free helper.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define PTY_LINK "/dev/aa_rfcomm"
#define RUN_DIR "/rw_data/aa-can/aa"
#define LOG_PATH RUN_DIR "/pty.log"
#define PATH_PATH RUN_DIR "/pty.path"
#define SPP_SOCK "/run/wifi1b/aa/rx.sock"
#define SPP_SOCK_DIR "/run/wifi1b/aa"
#define SPP_HEADER 32u
#define SPP_MAX 16384u

#define SERIAL_SVC "org.bluez.SerialPort.SerialPort.v2_0_dev_AA_BB_CC_DD_EE_FF.serial_4de17a00_52cb_11e6_bdf4_0800200c9a66"
#define SERIAL_PATH "/dev_AA_BB_CC_DD_EE_FF/serial_4de17a00_52cb_11e6_bdf4_0800200c9a66"
#define SERIAL_SEND "org.bluez.SerialPort.SerialPort.v2_0.SendData"

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void log_line(const char *msg)
{
    int fd = open(LOG_PATH, O_CREAT | O_APPEND | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return;
    dprintf(fd, "%s\n", msg);
    close(fd);
}

static void log_hex(const char *tag, const unsigned char *buf, size_t n)
{
    char line[3 * 128 + 64];
    size_t used = (size_t)snprintf(line, sizeof(line), "%s %zu:", tag, n);
    size_t limit = n < 128u ? n : 128u;
    for (size_t i = 0; i < limit && used + 4 < sizeof(line); i++)
        used += (size_t)snprintf(line + used, sizeof(line) - used, " %02x", buf[i]);
    log_line(line);
}

/* Read DBUS_SESSION_BUS_ADDRESS from the app manager env. */
static int bus_address(char *out, size_t out_sz)
{
    int fd = open("/tmp/session_appmgr.env", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    char *p = strstr(buf, "DBUS_SESSION_BUS_ADDRESS=");
    if (p == NULL) return -1;
    p += strlen("DBUS_SESSION_BUS_ADDRESS=");
    char *end = p;
    while (*end && *end != '\n' && *end != '\r') end++;
    size_t len = (size_t)(end - p);
    if (len == 0 || len >= out_sz) return -1;
    memcpy(out, p, len);
    out[len] = '\0';
    return 0;
}

static void send_to_phone(const unsigned char *buf, size_t n)
{
    if (n == 0 || n > SPP_MAX) return;

    char bus[1024];
    if (bus_address(bus, sizeof(bus)) != 0) {
        log_line("tx: no session bus");
        return;
    }

    size_t arg_cap = 16u + n * 5u;
    char *arg = malloc(arg_cap);
    if (arg == NULL) return;
    size_t used = (size_t)snprintf(arg, arg_cap, "array:byte:");
    for (size_t i = 0; i < n && used + 6 < arg_cap; i++)
        used += (size_t)snprintf(arg + used, arg_cap - used, "%s0x%02x",
                                 i ? "," : "", buf[i]);

    char *const argv[] = {
        "/usr/bin/dbus-send",
        "--session",
        "--print-reply",
        "--dest=" SERIAL_SVC,
        SERIAL_PATH,
        SERIAL_SEND,
        arg,
        NULL,
    };

    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        setenv("DBUS_SESSION_BUS_ADDRESS", bus, 1);
        execv("/usr/bin/dbus-send", argv);
        _exit(127);
    }
    if (pid > 0) {
        int st = 0;
        (void)waitpid(pid, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            char line[128];
            snprintf(line, sizeof(line), "tx: dbus-send failed status=%d len=%zu", st, n);
            log_line(line);
        } else {
            char line[96];
            snprintf(line, sizeof(line), "tx: sent %zu", n);
            log_line(line);
        }
    } else {
        log_line("tx: fork failed");
    }
    free(arg);
}

static int make_spp_socket(void)
{
    mkdir(SPP_SOCK_DIR, 0755);
    unlink(SPP_SOCK);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SPP_SOCK, sizeof(addr.sun_path) - 1);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    chmod(SPP_SOCK, 0666);
    return fd;
}

int main(void)
{
    mkdir(RUN_DIR, 0755);
    log_line("spp bridge start");

    int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master < 0) {
        log_line("posix_openpt failed");
        return 1;
    }
    if (grantpt(master) != 0 || unlockpt(master) != 0) {
        log_line("grantpt/unlockpt failed");
        close(master);
        return 1;
    }
    char slave[256];
    if (ptsname_r(master, slave, sizeof(slave)) != 0) {
        log_line("ptsname_r failed");
        close(master);
        return 1;
    }
    struct termios tio;
    if (tcgetattr(master, &tio) == 0) {
        cfmakeraw(&tio);
        tcsetattr(master, TCSANOW, &tio);
    }

    int slave_fd = open(slave, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (slave_fd < 0) {
        log_line("open pty slave failed");
        close(master);
        return 1;
    }
    unlink(PTY_LINK);
    if (symlink(slave, PTY_LINK) != 0) {
        log_line("symlink /dev/aa_rfcomm failed");
        close(slave_fd);
        close(master);
        return 1;
    }
    chmod(slave, 0666);

    int pfd = open(PATH_PATH, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
    if (pfd >= 0) {
        dprintf(pfd, "%s\n", slave);
        close(pfd);
    }

    int spp_fd = make_spp_socket();
    if (spp_fd < 0) {
        log_line("spp socket bind failed");
    } else {
        log_line("spp socket ready");
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    log_line("pty + spp ready");
    unsigned char buf[SPP_MAX + SPP_HEADER + 64];
    while (!g_stop) {
        struct pollfd p[2];
        nfds_t nfds = 1;
        p[0].fd = master;
        p[0].events = POLLIN;
        p[0].revents = 0;
        if (spp_fd >= 0) {
            p[1].fd = spp_fd;
            p[1].events = POLLIN;
            p[1].revents = 0;
            nfds = 2;
        }
        int pr = poll(p, nfds, 1000);
        if (pr < 0) {
            if (errno == EINTR) continue;
            log_line("poll failed");
            break;
        }
        if (pr == 0) continue;

        if (spp_fd >= 0 && (p[1].revents & POLLIN)) {
            ssize_t n = recv(spp_fd, buf, sizeof(buf), 0);
            if (n > (ssize_t)SPP_HEADER &&
                memcmp(buf, "W1BSPP01", 8) == 0) {
                uint32_t len = (uint32_t)buf[8] |
                               ((uint32_t)buf[9] << 8) |
                               ((uint32_t)buf[10] << 16) |
                               ((uint32_t)buf[11] << 24);
                if (len > 0 && len <= SPP_MAX && (size_t)n >= SPP_HEADER + len) {
                    size_t off = 0;
                    while (off < len) {
                        ssize_t w = write(master, buf + SPP_HEADER + off, len - off);
                        if (w <= 0) {
                            if (errno == EINTR) continue;
                            break;
                        }
                        off += (size_t)w;
                    }
                    log_hex("spp_rx", buf + SPP_HEADER, len);
                }
            }
        }

        if (p[0].revents & POLLIN) {
            ssize_t n = read(master, buf, SPP_MAX);
            if (n > 0) {
                log_hex("app_tx", buf, (size_t)n);
                send_to_phone(buf, (size_t)n);
            }
        }
    }

    unlink(PTY_LINK);
    if (spp_fd >= 0) {
        unlink(SPP_SOCK);
        close(spp_fd);
    }
    close(slave_fd);
    close(master);
    log_line("spp bridge stop");
    return 0;
}
