/* SPDX-License-Identifier: MIT
 * mmap() for the radeon winsys on Windows. The only mappings are buffer
 * objects: GEM_MMAP already mapped the buffer into this process, and its
 * "offset" is that address. munmap() unmaps it through the escape.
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
#ifdef __cplusplus
extern "C" {
#endif
void *mmap(void *addr, size_t length, int prot, int flags, int fd, long long offset);
int munmap(void *addr, size_t length);
#ifdef __cplusplus
}
#endif
