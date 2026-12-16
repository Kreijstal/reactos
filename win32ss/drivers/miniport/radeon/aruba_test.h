/* SPDX-License-Identifier: MIT
 * Read-only X550DP diagnostic. Shared by the miniport, mesafb and
 * wglgears. No pointers, firmware, packet submission or arbitrary MMIO.
 */
#pragma once
#define ARUBA_QUERY_TEST 0x41525542 /* ExtEscape 'ARUB' */
#define ARUBA_QUERY_UPLOADS 0x41525543 /* Successful display uploads, ULONG */
#define IOCTL_ARUBA_QUERY_TEST CTL_CODE(FILE_DEVICE_VIDEO, 0x984, METHOD_BUFFERED, FILE_ANY_ACCESS)

enum ARUBA_TEST_STAGE
{
    ArubaNoDma,
    ArubaDisabled,     /* Parameters\GfxProbe is 0 */
    ArubaNoMicrocode,  /* ARUBA_pfp.bin/ARUBA_me.bin missing or the wrong size */
    ArubaNoReservation,
    ArubaPreflight,
    ArubaHalt,
    ArubaFirmware,
    ArubaRings,
    ArubaInitialize,
    ArubaIndirect,
    ArubaDraw,
    ArubaReadback,
    ArubaCleanup,
    ArubaPassed
};

typedef struct
{
    ULONG Stage, Grbm, Me, Rlc, Occupied, Rptr, Wptr, Fence, Pixels, Errors;
    ULONG IbFence, RingScratch, IbScratch; /* GFX ring and IB self-test */
    ULONG ConflictRegister, ConflictValue;
    char DmaFailure[64];
} ARUBA_TEST_RESULT;
