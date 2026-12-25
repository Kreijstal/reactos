/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Kernel streaming test, user-mode part
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include <kmt_test.h>
#include "KsTest.h"

static
VOID
RunKsTest(
    _In_ DWORD ControlCode)
{
    DWORD Error;

    Error = KmtLoadAndOpenDriver(L"Ks", FALSE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
        return;

    Error = KmtSendToDriver(ControlCode);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);

    KmtCloseDriver();
    KmtUnloadDriver();
}

START_TEST(KsDeviceHeader)
{
    RunKsTest(IOCTL_TEST_DEVICE_HEADER);
}

START_TEST(KsCancelableQueue)
{
    RunKsTest(IOCTL_TEST_CANCELABLE_QUEUE);
}

START_TEST(KsPinClose)
{
    RunKsTest(IOCTL_TEST_PIN_CLOSE);
}

START_TEST(KsPinCreate)
{
    RunKsTest(IOCTL_TEST_PIN_CREATE);
}

START_TEST(KsPinNoDispatch)
{
    RunKsTest(IOCTL_TEST_PIN_NO_DISPATCH);
}

START_TEST(KsPinObjects)
{
    RunKsTest(IOCTL_TEST_PIN_OBJECTS);
}

START_TEST(KsPinRemoval)
{
    RunKsTest(IOCTL_TEST_PIN_REMOVAL);
}

START_TEST(KsPropertySize)
{
    RunKsTest(IOCTL_TEST_PROPERTY_SIZE);
}

START_TEST(KsStreamPointers)
{
    RunKsTest(IOCTL_TEST_STREAM_POINTERS);
}
