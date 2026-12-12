/* SPDX-License-Identifier: GPL-3.0-or-later
 * Hardware smoke test for the IT8613E voltage provider.
 */
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <stdio.h>
#include <initguid.h>
#include "sensorprovider.h"

static const GUID ProviderId =
    {0x35806A50, 0x45AB, 0x4946, {0xA7, 0x74, 0x43, 0x8F, 0x69, 0xB2, 0x28, 0x36}};

static int
TestProvider(HANDLE Device)
{
    REACTOS_SENSOR_PROVIDER_INFORMATION Info;
    REACTOS_SENSOR_READ_INPUT Input = {REACTOS_SENSOR_PROVIDER_INTERFACE_VERSION, sizeof(Input), 0, 0};
    REACTOS_SENSOR_READING Reading;
    DWORD Bytes;

    if (!DeviceIoControl(Device, IOCTL_REACTOS_SENSOR_QUERY_PROVIDER, NULL, 0,
                         &Info, sizeof(Info), &Bytes, NULL) || Bytes != sizeof(Info))
        return 1;
    if (!IsEqualGUID(&Info.ProviderId, &ProviderId))
        return 2;
    if (Info.Version != Input.Version || Info.Size != sizeof(Info) ||
        !Info.ChannelCount || Info.ChannelCount > REACTOS_SENSOR_PROVIDER_MAX_CHANNELS)
        return 1;

    for (; Input.ChannelIndex < Info.ChannelCount; ++Input.ChannelIndex)
    {
        PREACTOS_SENSOR_CHANNEL_INFORMATION Channel = &Info.Channels[Input.ChannelIndex];
        if (!DeviceIoControl(Device, IOCTL_REACTOS_SENSOR_READ_CHANNEL, &Input, sizeof(Input),
                             &Reading, sizeof(Reading), &Bytes, NULL) ||
            Bytes != sizeof(Reading) || Reading.Size != sizeof(Reading) ||
            Reading.Version != Input.Version || !IsEqualGUID(&Reading.SensorId, &Channel->SensorId) ||
            Reading.Type != REACTOS_SENSOR_TYPE_VOLTAGE ||
            Reading.Unit != REACTOS_SENSOR_UNIT_MICROVOLTS || Reading.RawValue > 255)
            return 1;
        printf("%.*ls: %ld uV\n", REACTOS_SENSOR_PROVIDER_STRING_LENGTH, Channel->Name, (LONG)Reading.Value);
    }

    /* The channel index just beyond the last valid channel must be rejected. */
    if (DeviceIoControl(Device, IOCTL_REACTOS_SENSOR_READ_CHANNEL, &Input, sizeof(Input),
                        &Reading, sizeof(Reading), &Bytes, NULL) || GetLastError() != ERROR_INVALID_PARAMETER)
        return 1;
    return 0;
}

int main(void)
{
    const GUID *Class = &GUID_DEVINTERFACE_REACTOS_SENSOR_PROVIDER;
    SP_DEVICE_INTERFACE_DATA Interface;
    HDEVINFO Devices;
    DWORD Index;
    int Result = 2;

    Devices = SetupDiGetClassDevsW(Class, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (Devices == INVALID_HANDLE_VALUE)
        return 1;
    Interface.cbSize = sizeof(Interface);
    for (Index = 0; ; ++Index)
    {
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W Detail;
        DWORD Size = 0;
        HANDLE Device;

        if (!SetupDiEnumDeviceInterfaces(Devices, NULL, Class, Index, &Interface))
        {
            if (GetLastError() != ERROR_NO_MORE_ITEMS)
                Result = 1;
            break;
        }
        SetupDiGetDeviceInterfaceDetailW(Devices, &Interface, NULL, 0, &Size, NULL);
        if (Size < sizeof(*Detail) || !(Detail = HeapAlloc(GetProcessHeap(), 0, Size)))
        {
            Result = 1;
            break;
        }
        Detail->cbSize = sizeof(*Detail);
        Device = INVALID_HANDLE_VALUE;
        if (SetupDiGetDeviceInterfaceDetailW(Devices, &Interface, Detail, Size, NULL, NULL))
            Device = CreateFileW(Detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, 0, NULL);
        HeapFree(GetProcessHeap(), 0, Detail);
        if (Device == INVALID_HANDLE_VALUE)
        {
            Result = 1;
            break;
        }
        Result = TestProvider(Device);
        CloseHandle(Device);
        if (Result != 2)
            break;
    }
    SetupDiDestroyDeviceInfoList(Devices);
    if (Result == 2)
        puts("No IT8613E provider found.");
    return Result;
}
