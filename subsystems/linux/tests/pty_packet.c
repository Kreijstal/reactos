/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Exercise Linux PTY packet framing, flow control and canonical input.
 * Build with cc -Wall -Wextra -o pty_packet pty_packet.c
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d failed: %s\n", __LINE__, #expr); \
    return 1; \
} } while (0)

static int expect_read(int fd, const char *expected, size_t length, int priority)
{
    struct pollfd pfd = { .fd = fd, .events = POLLIN | POLLPRI };
    char buf[64];

    CHECK(poll(&pfd, 1, 2000) == 1);
    CHECK(pfd.revents & POLLIN);
    CHECK(!!(pfd.revents & POLLPRI) == priority);
    CHECK(read(fd, buf, sizeof(buf)) == (ssize_t)length);
    CHECK(memcmp(buf, expected, length) == 0);
    return 0;
}

int main(void)
{
    int master, slave, state, flag = 1;
    struct termio attrs;
    char *path;

    master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    CHECK(master >= 0);
    CHECK(grantpt(master) == 0);
    CHECK(unlockpt(master) == 0);
    path = ptsname(master);
    CHECK(path != NULL);
    slave = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    CHECK(slave >= 0);

    CHECK(ioctl(slave, TIOCGETD, &state) == 0 && state == 0);
    CHECK(ioctl(slave, TCGETA, &attrs) == 0);
    attrs.c_lflag = (attrs.c_lflag | ICANON) & ~ECHO;
    CHECK(ioctl(slave, TCSETA, &attrs) == 0);
    CHECK(write(master, "a\nb\n", 4) == 4);
    CHECK(expect_read(slave, "a\n", 2, 0) == 0);
    CHECK(expect_read(slave, "b\n", 2, 0) == 0);

    CHECK(ioctl(master, TIOCPKT, &flag) == 0);
    CHECK(ioctl(master, TIOCGPKT, &state) == 0 && state == 1);
    CHECK(tcflush(slave, TCIFLUSH) == 0);
    CHECK(expect_read(master, (char[]){TIOCPKT_FLUSHREAD}, 1, 1) == 0);
    CHECK(tcflush(slave, TCOFLUSH) == 0);
    CHECK(expect_read(master, (char[]){TIOCPKT_FLUSHWRITE}, 1, 1) == 0);
    CHECK(tcflow(slave, TCOOFF) == 0);
    CHECK(expect_read(master, (char[]){TIOCPKT_STOP}, 1, 1) == 0);
    CHECK(tcflow(slave, TCOON) == 0);
    CHECK(expect_read(master, (char[]){TIOCPKT_START}, 1, 1) == 0);
    CHECK(write(slave, "ok", 2) == 2);
    CHECK(expect_read(master, "\0ok", 3, 0) == 0);
    flag = 0;
    CHECK(ioctl(master, TIOCPKT, &flag) == 0);
    CHECK(ioctl(master, TIOCGPKT, &state) == 0 && state == 0);
    CHECK(write(slave, "ok", 2) == 2);
    CHECK(expect_read(master, "ok", 2, 0) == 0);
    close(slave);
    close(master);
    puts("PTY packet and canonical input tests passed");
    return 0;
}
