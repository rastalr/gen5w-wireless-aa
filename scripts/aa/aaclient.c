/*
 * aaclient.c - minimal TCP client for the AA core accept test.
 *
 * Connects to host:port, then prints every received chunk with a timestamp
 * and hex bytes until the deadline.  Used on the HU itself
 * (127.0.0.1:5278) so the vendor INPUT firewall does not have to be touched.
 *
 * Optional: `-r HEX` sends HEX once, right after the first received chunk
 * (used to answer the core's VERSION_REQUEST with the phone's
 * VERSION_RESPONSE and observe the next protocol step).
 *
 * Build: gcc -O2 -static -s -o artifacts/aaclient src/aaclient.c
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int parse_hex(const char *s, uint8_t *out, size_t max)
{
    size_t n = 0;
    while (*s) {
        if (*s == ' ' || *s == ':' || *s == '-' || *s == ',') { s++; continue; }
        int hi = -1, lo = -1;
        for (int k = 0; k < 2; k++) {
            char c = *s++;
            int v;
            if (c >= '0' && c <= '9') v = c - '0';
            else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
            else return -1;
            if (k == 0) hi = v; else lo = v;
        }
        if (n >= max) return -1;
        out[n++] = (uint8_t)((hi << 4) | lo);
    }
    return (int)n;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s HOST PORT SECONDS [-r HEX]\n", argv[0]);
        return 2;
    }

    const char *host = argv[1];
    int port = atoi(argv[2]);
    double seconds = atof(argv[3]);
    uint8_t reply[256];
    int reply_len = 0;
    int did_reply = 0;

    for (int i = 4; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "-r")) {
            reply_len = parse_hex(argv[++i], reply, sizeof(reply));
            if (reply_len < 0) {
                fprintf(stderr, "bad hex\n");
                return 2;
            }
        }
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        fprintf(stderr, "bad host %s\n", host);
        return 2;
    }

    double t0 = now_ms();
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "connect %s:%d failed: %s\n", host, port, strerror(errno));
        return 1;
    }
    printf("[%7.1f] connected\n", now_ms() - t0);
    fflush(stdout);

    struct timeval tv = { 0, 500000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    unsigned long total = 0;
    double end = now_ms() + seconds * 1000.0;
    uint8_t buf[8192];

    while (now_ms() < end) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            printf("[%7.1f] rx %4ld:", now_ms() - t0, (long)n);
            for (ssize_t i = 0; i < n; i++)
                printf(" %02x", buf[i]);
            printf("\n");
            fflush(stdout);
            total += (unsigned long)n;
            if (reply_len > 0 && !did_reply) {
                ssize_t w = send(fd, reply, (size_t)reply_len, MSG_NOSIGNAL);
                printf("[%7.1f] tx %4d bytes: %s\n", now_ms() - t0,
                       reply_len, "");
                fflush(stdout);
                did_reply = 1;
            }
        } else if (n == 0) {
            printf("[%7.1f] EOF\n", now_ms() - t0);
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            printf("[%7.1f] recv error: %s\n", now_ms() - t0, strerror(errno));
            break;
        }
    }

    printf("TOTAL %lu bytes\n", total);
    close(fd);
    return 0;
}
