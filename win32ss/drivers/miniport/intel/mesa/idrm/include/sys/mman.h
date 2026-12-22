/* SPDX-License-Identifier: MIT
 * mmap() for the iris driver on Windows. The only mappings are buffer
 * objects, by the map handle GEM_INFO returned: intelfb.sys maps the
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
#define mmap(a, l, p, f, fd, o) idrm_mmap(a, l, p, f, fd, o)
#define munmap(a, l) idrm_munmap(a, l)
#ifdef __cplusplus
extern "C" {
#endif
void *idrm_mmap(void *addr, size_t length, int prot, int flags, int fd, long long offset);
int idrm_munmap(void *addr, size_t length);
#ifdef __cplusplus
}
#endif
