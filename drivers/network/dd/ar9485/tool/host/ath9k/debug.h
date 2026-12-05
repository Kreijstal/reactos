/* Host stand-in for ReactOS <debug.h>: DPRINT1 goes to the test's log. */
#ifndef _AR9485_HOST_DEBUG_H_
#define _AR9485_HOST_DEBUG_H_
int HostDbgPrint(const char *Format, ...);
#define DPRINT1(...) HostDbgPrint(__VA_ARGS__)
#define DPRINT(...)  ((void)0)
#endif
