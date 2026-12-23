/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Device starts and enumerations against a shutdown, declarations
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/*
 * poshutdownpnp_drv drives a root-enumerated bus with one child. The start of
 * the child restarts the machine from another thread and takes three seconds
 * more. The bus is told about the shutdown (IRP_MJ_SHUTDOWN), looks whether
 * the start still runs, asks for its own enumeration and waits for it. The
 * result is kept in CMOS RAM until the next boot.
 */

#define POSHUTDOWNPNP_SERVICE_NAME  L"KmtPoShutdownPnp"
#define POSHUTDOWNPNP_IMAGE_NAME    L"poshutdownpnp_drv.sys"
#define POSHUTDOWNPNP_BUS_ID        L"KmtPoShutdownPnp"
#define POSHUTDOWNPNP_CHILD_ID      L"KmtPoShutdownPnp\\Child"
#define POSHUTDOWNPNP_CHILD_PATH    POSHUTDOWNPNP_CHILD_ID L"\\0"

#define CMOS_STATE      0x68    /* test state, written only by the test */
#define CMOS_RESULT     0x69    /* RESULT_ bits */
#define CMOS_PRESENT    0x6F    /* 0xA7 from the SSDT's _INI on every boot */

#define STATE_ARMED     0x5C
#define SSDT_PRESENT    0xA7

#define RESULT_VALID        0x80    /* the bus was told about the shutdown */
#define RESULT_STARTING     0x01    /* the child was still being started then */
#define RESULT_ENUMERATED   0x02    /* the bus was enumerated after that */

/* REG_DWORD values under Services\KmtPoShutdownPnp\Parameters. Set by user mode, deleted by the driver: */
#define POSHUTDOWNPNP_VALUE_RESTART L"Restart"
/* Set by DriverEntry: */
#define POSHUTDOWNPNP_VALUE_PRESENT L"Present"
#define POSHUTDOWNPNP_VALUE_ARMED   L"Armed"
#define POSHUTDOWNPNP_VALUE_RESULT  L"Result"
