/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     /init of a Linux test guest: load hpsa, exercise its disks
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Cross-checks cissemu against the Linux hpsa driver rather than against our
 * own miniport.  Loads scsi_transport_sas.ko and hpsa.ko from the initramfs,
 * waits for /dev/sda, then:
 *   - prints what sysfs says about the disk and the controller,
 *   - writes a pattern with O_DIRECT in 1 MiB requests (256 pages, so hpsa
 *     has to chain its scatter-gather list) from four processes at once,
 *   - reads it back and compares, also the last block of the disk,
 *   - fsync()s (SYNCHRONIZE CACHE) and powers off.
 * Mode "check" only reads the pattern back (a second boot: persistence).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHUNK       (1 << 20)
#define REGION      (8 << 20)
#define BASE        (1 << 20)

static void out(const char *s) { printf("INIT: %s\n", s); fflush(stdout); }
static void die(const char *s) { out(s); sync(); reboot(RB_POWER_OFF); for (;;) pause(); }

static void
load(const char *path)
{
    int fd = open(path, O_RDONLY);
    char b[256];
    if (fd < 0 || syscall(SYS_finit_module, fd, "", 0) != 0) {
        snprintf(b, sizeof b, "cannot load %s", path);
        die(b);
    }
    close(fd);
    snprintf(b, sizeof b, "loaded %s", path);
    out(b);
}

static void
cat(const char *path)
{
    char b[256];
    int fd = open(path, O_RDONLY), n;
    if (fd < 0) return;
    n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return;
    b[n] = 0;
    if (b[n - 1] == '\n') b[n - 1] = 0;
    printf("INIT: %s = %s\n", path, b);
    fflush(stdout);
}

static void
fill(uint8_t *p, uint64_t off, size_t len, uint32_t seed)
{
    for (size_t i = 0; i < len; i += 8) {
        uint64_t v = ((off + i) * 0x9E3779B97F4A7C15ull) ^ seed;
        memcpy(p + i, &v, 8);
    }
}

/* Process n of 4 writes or checks every 4th MiB of the region. */
static int
worker(int n, int write_it, uint32_t seed)
{
    uint8_t *buf, *ref;
    int fd = open("/dev/sda", O_RDWR | O_DIRECT), bad = 0;
    if (fd < 0 || posix_memalign((void **)&buf, 4096, CHUNK) || posix_memalign((void **)&ref, 4096, CHUNK))
        return 2;
    for (uint64_t off = BASE + (uint64_t)n * CHUNK; off < BASE + REGION; off += 4 * CHUNK) {
        fill(ref, off, CHUNK, seed);
        if (write_it && pwrite(fd, ref, CHUNK, off) != CHUNK) { printf("INIT: write at %#llx failed\n", (unsigned long long)off); return 3; }
    }
    if (write_it && fsync(fd)) return 4;
    for (uint64_t off = BASE + (uint64_t)n * CHUNK; off < BASE + REGION; off += 4 * CHUNK) {
        fill(ref, off, CHUNK, seed);
        memset(buf, 0, CHUNK);
        if (pread(fd, buf, CHUNK, off) != CHUNK) { printf("INIT: read at %#llx failed\n", (unsigned long long)off); return 5; }
        if (memcmp(buf, ref, CHUNK)) { printf("INIT: mismatch at %#llx\n", (unsigned long long)off); bad = 1; }
    }
    close(fd);
    return bad;
}

int
main(void)
{
    char mode[64] = "write";
    uint32_t seed = 0x4c494e58;     /* "LINX" */
    int i, st, fails = 0, fd;
    uint64_t size = 0;
    uint8_t *blk;

    mkdir("/proc", 0755); mkdir("/sys", 0755); mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", 0, 0);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
    fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) {
        char b[512]; int n = read(fd, b, sizeof b - 1); char *p;
        close(fd);
        if (n > 0) { b[n] = 0; if ((p = strstr(b, "cissmode="))) sscanf(p + 9, "%63s", mode); }
    }
    printf("INIT: mode %s\n", mode);
    load("/scsi_transport_sas.ko");
    load("/hpsa.ko");
    for (i = 0; i < 300 && access("/dev/sda", F_OK); i++) usleep(100000);
    if (access("/dev/sda", F_OK)) die("no /dev/sda");
    sleep(1);
    cat("/sys/block/sda/device/vendor");
    cat("/sys/block/sda/device/model");
    cat("/sys/block/sda/device/raid_level");
    cat("/sys/block/sda/device/lunid");
    cat("/sys/block/sda/device/unique_id");
    cat("/sys/block/sda/size");
    cat("/sys/block/sda/queue/max_segments");
    cat("/sys/block/sda/queue/max_hw_sectors_kb");
    cat("/sys/class/scsi_host/host0/firmware_revision");
    cat("/sys/class/scsi_host/host0/transport_mode");
    cat("/sys/class/scsi_host/host0/commands_outstanding");
    cat("/sys/class/scsi_host/host0/raid_offload_debug");
    cat("/sys/class/scsi_host/host0/ctlr_num");
    cat("/sys/class/scsi_host/host0/can_queue");
    cat("/proc/interrupts");

    fd = open("/dev/sda", O_RDWR | O_DIRECT);
    if (fd < 0) die("cannot open /dev/sda");
    {
        char b[64]; int f2 = open("/sys/block/sda/size", O_RDONLY), n = read(f2, b, sizeof b - 1);
        close(f2); b[n > 0 ? n : 0] = 0; size = strtoull(b, NULL, 10) * 512;
    }
    if (posix_memalign((void **)&blk, 4096, 4096)) die("memalign");

    if (!strcmp(mode, "write")) {
        for (i = 0; i < 4; i++)
            if (!fork()) _exit(worker(i, 1, seed));
        for (i = 0; i < 4; i++) { wait(&st); if (!WIFEXITED(st) || WEXITSTATUS(st)) fails++; }
        fill(blk, size - 4096, 4096, seed);
        if (pwrite(fd, blk, 4096, size - 4096) != 4096) fails++;
        if (fsync(fd)) fails++;
        printf("INIT: wrote %d MiB in 1 MiB requests from 4 processes and the last 4 KiB\n", REGION >> 20);
    }
    for (i = 0; i < 4; i++)
        if (!fork()) _exit(worker(i, 0, seed));
    for (i = 0; i < 4; i++) { wait(&st); if (!WIFEXITED(st) || WEXITSTATUS(st)) fails++; }
    {
        uint8_t ref[4096];
        fill(ref, size - 4096, 4096, seed);
        if (pread(fd, blk, 4096, size - 4096) != 4096 || memcmp(blk, ref, 4096)) {
            out("last block mismatch"); fails++;
        }
    }
    close(fd);
    printf("INIT: %s check of %llu-byte disk: %s\n", mode, (unsigned long long)size,
           fails ? "FAILED" : "PASSED");
    cat("/sys/class/scsi_host/host0/commands_outstanding");
    sync();
    die("done");
}
