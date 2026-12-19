/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test the mixer library behind wdmaud with a filter it cannot read
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmixer.h>

static ULONG TopologyQueries;

static PVOID Alloc(ULONG NumberOfBytes)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, NumberOfBytes);
}

static VOID Free(PVOID Block)
{
    HeapFree(GetProcessHeap(), 0, Block);
}

static VOID Copy(PVOID Dst, PVOID Src, ULONG Length)
{
    CopyMemory(Dst, Src, Length);
}

/* A filter that has pins but fails every topology query */
static MIXER_STATUS Control(HANDLE hMixer, ULONG IoControlCode, PVOID InBuffer, ULONG InBufferSize,
                            PVOID OutBuffer, ULONG OutBufferSize, PULONG BytesReturned)
{
    PKSPROPERTY Property = InBuffer;

    *BytesReturned = 0;
    if (IoControlCode != IOCTL_KS_PROPERTY || InBufferSize < sizeof(KSPROPERTY))
        return MM_STATUS_UNSUCCESSFUL;

    if (IsEqualGUID(&Property->Set, &KSPROPSETID_Pin) && Property->Id == KSPROPERTY_PIN_CTYPES &&
        OutBufferSize >= sizeof(ULONG))
    {
        *(PULONG)OutBuffer = 2;
        *BytesReturned = sizeof(ULONG);
        return MM_STATUS_SUCCESS;
    }
    if (IsEqualGUID(&Property->Set, &KSPROPSETID_Topology))
        TopologyQueries++;
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS Open(LPWSTR DevicePath, PHANDLE hDevice)
{
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS Close(HANDLE hDevice)
{
    return MM_STATUS_SUCCESS;
}

static MIXER_STATUS OpenKey(HANDLE hKey, LPWSTR SubKey, ULONG DesiredAccess, PHANDLE OutKey)
{
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS QueryKeyValue(HANDLE hKey, LPWSTR KeyName, PVOID *ResultBuffer, PULONG ResultLength, PULONG KeyType)
{
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS CloseKey(HANDLE hKey)
{
    return MM_STATUS_SUCCESS;
}

static PVOID AllocEventData(ULONG ExtraBytes)
{
    return Alloc(ExtraBytes + 64);
}

static VOID FreeEventData(PVOID EventData)
{
    Free(EventData);
}

static WCHAR DeviceName[] = L"\\\\?\\unreadable_filter";

static MIXER_STATUS Enum(PVOID EnumContext, ULONG DeviceIndex, LPWSTR *Name, PHANDLE OutHandle, PHANDLE OutKey)
{
    if (DeviceIndex > 0)
        return MM_STATUS_NO_MORE_DEVICES;
    *Name = DeviceName;
    *OutHandle = (HANDLE)(ULONG_PTR)0x1234;
    *OutKey = NULL;
    return MM_STATUS_SUCCESS;
}

START_TEST(MixerLibrary)
{
    MIXER_CONTEXT Context = { sizeof(Context) };
    MIXER_STATUS Status;

    Context.Alloc = Alloc;
    Context.Control = Control;
    Context.Free = Free;
    Context.Open = Open;
    Context.Close = Close;
    Context.Copy = Copy;
    Context.OpenKey = OpenKey;
    Context.QueryKeyValue = QueryKeyValue;
    Context.CloseKey = CloseKey;
    Context.AllocEventData = AllocEventData;
    Context.FreeEventData = FreeEventData;

    /* A filter whose topology cannot be read is skipped, not used */
    Status = MMixerInitialize(&Context, Enum, (PVOID)1);
    ok(Status == MM_STATUS_SUCCESS, "MMixerInitialize returned %d\n", Status);
    ok(TopologyQueries > 0, "The topology was never queried\n");
    ok(MMixerGetCount(&Context) == 0, "Got %lu mixers\n", MMixerGetCount(&Context));
    ok(MMixerGetWaveOutCount(&Context) == 0, "Got %lu wave out devices\n", MMixerGetWaveOutCount(&Context));
    ok(MMixerGetWaveInCount(&Context) == 0, "Got %lu wave in devices\n", MMixerGetWaveInCount(&Context));
}
