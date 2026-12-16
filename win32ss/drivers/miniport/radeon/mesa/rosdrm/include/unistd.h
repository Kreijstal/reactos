/* SPDX-License-Identifier: MIT
 * MinGW's unistd.h plus the sysconf() queries the radeon winsys makes.
 */
#pragma once
#include_next <unistd.h>
#define _SC_PAGESIZE 30
#define _SC_NPROCESSORS_ONLN 84
#ifdef __cplusplus
extern "C" {
#endif
long sysconf(int name);
#ifdef __cplusplus
}
#endif
