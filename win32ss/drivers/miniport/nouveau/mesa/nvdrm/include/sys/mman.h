/* SPDX-License-Identifier: MIT
 * mmap() for the nouveau winsys on Windows. The only mappings are buffer
 * objects, by the map handle GEM_INFO returned: nouveau.sys maps the
 * buffer into this process through BAR1. munmap() gives it back.
 */
#pragma once
#include <stddef.h>
#include <sys/types.h>
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_FAILED ((void *)-1)
#define mmap nvdrm_mmap
#define munmap nvdrm_munmap
#ifdef __cplusplus
extern "C" {
#endif
void *mmap(void *addr, size_t length, int prot, int flags, int fd, long long offset);
int munmap(void *addr, size_t length);
#ifdef __cplusplus
}
#endif
