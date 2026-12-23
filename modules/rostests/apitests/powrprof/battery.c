/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Compares SystemBatteryState with what the composite battery reports
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <winioctl.h>
#include <batclass.h>
#include <powrprof.h>

START_TEST(battery)
{
    HANDLE Battery;
    ULONG Wait = 0, Tag = 0, Bytes;
    BATTERY_QUERY_INFORMATION Query = { 0 };
    BATTERY_INFORMATION Info = { 0 };
    BATTERY_WAIT_STATUS WaitStatus = { 0 };
    BATTERY_STATUS BattStatus = { 0 };
    SYSTEM_BATTERY_STATE State;
    LONG Status;
    BOOL Ret;

    Battery = CreateFileW(L"\\\\?\\GLOBALROOT\\Device\\CompositeBattery", GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Battery == INVALID_HANDLE_VALUE ||
        !DeviceIoControl(Battery, IOCTL_BATTERY_QUERY_TAG, &Wait, sizeof(Wait), &Tag, sizeof(Tag), &Bytes, NULL))
    {
        skip("No battery, error %lu\n", GetLastError());
        if (Battery != INVALID_HANDLE_VALUE)
            CloseHandle(Battery);
        return;
    }
    ok(Tag != BATTERY_TAG_INVALID, "The tag is invalid\n");

    Query.BatteryTag = Tag;
    Query.InformationLevel = BatteryInformation;
    Ret = DeviceIoControl(Battery, IOCTL_BATTERY_QUERY_INFORMATION, &Query, sizeof(Query), &Info, sizeof(Info), &Bytes, NULL);
    ok(Ret, "IOCTL_BATTERY_QUERY_INFORMATION failed: %lu\n", GetLastError());

    WaitStatus.BatteryTag = Tag;
    Ret = DeviceIoControl(Battery, IOCTL_BATTERY_QUERY_STATUS, &WaitStatus, sizeof(WaitStatus), &BattStatus, sizeof(BattStatus), &Bytes, NULL);
    ok(Ret, "IOCTL_BATTERY_QUERY_STATUS failed: %lu\n", GetLastError());
    CloseHandle(Battery);

    FillMemory(&State, sizeof(State), 0x55);
    Status = CallNtPowerInformation(SystemBatteryState, NULL, 0, &State, sizeof(State));
    ok(Status == 0, "CallNtPowerInformation returned 0x%08lx\n", Status);
    if (Status != 0 || !Ret)
        return;

    ok(State.BatteryPresent == TRUE, "BatteryPresent is %d\n", State.BatteryPresent);
    ok(State.MaxCapacity == Info.FullChargedCapacity, "MaxCapacity is %lu, expected %lu\n",
       State.MaxCapacity, Info.FullChargedCapacity);
    /* It can change in between */
    ok(State.RemainingCapacity <= BattStatus.Capacity + 100 && State.RemainingCapacity + 100 >= BattStatus.Capacity,
       "RemainingCapacity is %lu, expected about %lu\n", State.RemainingCapacity, BattStatus.Capacity);

    if (State.Discharging && (LONG)State.Rate < 0 && State.Rate != BATTERY_UNKNOWN_RATE)
    {
        ULONG Expected = (ULONG)((ULONGLONG)State.RemainingCapacity * 3600 / -(LONG)State.Rate);
        ok(State.EstimatedTime == Expected, "EstimatedTime is %lu, expected %lu\n", State.EstimatedTime, Expected);
    }
    else
    {
        ok(State.EstimatedTime == BATTERY_UNKNOWN_TIME, "EstimatedTime is %lu\n", State.EstimatedTime);
    }
}
