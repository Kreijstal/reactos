/*
 * PROJECT:     ReactOS Media Foundation Platform
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Memory buffers and explicit capability failures for optional media.
 */
#define COBJMACROS
#define CONST_VTABLE
#include <windef.h>
#include <winbase.h>
#include <mfobjects.h>
#include <initguid.h>

DEFINE_GUID(BufferInterface, 0x045fa593, 0x8799, 0x42b8, 0xbc, 0x8d, 0x89, 0x68, 0xc6, 0x45, 0x35, 0x07);
DEFINE_GUID(UnknownInterface, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46);

typedef struct
{
    IMFMediaBuffer Interface;
    LONG References;
    DWORD Capacity;
    DWORD Length;
    BYTE *Data;
} MEDIA_BUFFER;

static HRESULT WINAPI BufferQueryInterface(IMFMediaBuffer *Interface, REFIID Iid, void **Object)
{
    if (!Object) return E_POINTER;
    *Object = NULL;
    if (!IsEqualGUID(Iid, &BufferInterface) && !IsEqualGUID(Iid, &UnknownInterface))
        return E_NOINTERFACE;
    *Object = Interface;
    IMFMediaBuffer_AddRef(Interface);
    return S_OK;
}

static ULONG WINAPI BufferAddRef(IMFMediaBuffer *Interface)
{
    return InterlockedIncrement(&((MEDIA_BUFFER *)Interface)->References);
}

static ULONG WINAPI BufferRelease(IMFMediaBuffer *Interface)
{
    MEDIA_BUFFER *Buffer = (MEDIA_BUFFER *)Interface;
    ULONG References = InterlockedDecrement(&Buffer->References);
    if (!References) HeapFree(GetProcessHeap(), 0, Buffer);
    return References;
}

static HRESULT WINAPI BufferLock(IMFMediaBuffer *Interface, BYTE **Data, DWORD *Capacity, DWORD *Length)
{
    MEDIA_BUFFER *Buffer = (MEDIA_BUFFER *)Interface;
    if (!Data) return E_INVALIDARG;
    *Data = Buffer->Data;
    if (Capacity) *Capacity = Buffer->Capacity;
    if (Length) *Length = Buffer->Length;
    return S_OK;
}

static HRESULT WINAPI BufferUnlock(IMFMediaBuffer *Interface)
{
    UNREFERENCED_PARAMETER(Interface);
    return S_OK;
}

static HRESULT WINAPI BufferGetLength(IMFMediaBuffer *Interface, DWORD *Length)
{
    if (!Length) return E_INVALIDARG;
    *Length = ((MEDIA_BUFFER *)Interface)->Length;
    return S_OK;
}

static HRESULT WINAPI BufferSetLength(IMFMediaBuffer *Interface, DWORD Length)
{
    MEDIA_BUFFER *Buffer = (MEDIA_BUFFER *)Interface;
    if (Length > Buffer->Capacity) return E_INVALIDARG;
    Buffer->Length = Length;
    return S_OK;
}

static HRESULT WINAPI BufferGetCapacity(IMFMediaBuffer *Interface, DWORD *Capacity)
{
    if (!Capacity) return E_INVALIDARG;
    *Capacity = ((MEDIA_BUFFER *)Interface)->Capacity;
    return S_OK;
}

static const IMFMediaBufferVtbl BufferVtbl =
{
    BufferQueryInterface, BufferAddRef, BufferRelease, BufferLock, BufferUnlock,
    BufferGetLength, BufferSetLength, BufferGetCapacity
};

HRESULT WINAPI MFCreateAlignedMemoryBuffer(DWORD Capacity, DWORD Alignment, IMFMediaBuffer **Result)
{
    MEDIA_BUFFER *Buffer;
    SIZE_T Size;
    if (!Result) return E_POINTER;
    *Result = NULL;
    if ((Alignment & (Alignment + 1)) || Alignment > 0x7fffffff) return E_INVALIDARG;
    Size = (SIZE_T)sizeof(*Buffer) + Alignment + Capacity;
    if (Size < Capacity) return E_OUTOFMEMORY;
    Buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (!Buffer) return E_OUTOFMEMORY;
    Buffer->Interface.lpVtbl = &BufferVtbl;
    Buffer->References = 1;
    Buffer->Capacity = Capacity;
    Buffer->Data = (BYTE *)(((ULONG_PTR)(Buffer + 1) + Alignment) & ~(ULONG_PTR)Alignment);
    *Result = &Buffer->Interface;
    return S_OK;
}

HRESULT WINAPI MFCreateMemoryBuffer(DWORD Capacity, IMFMediaBuffer **Result)
{
    return MFCreateAlignedMemoryBuffer(Capacity, 15, Result);
}

/* No work queues, transforms, media types or DXGI devices are available yet.
 * Report that fact so optional users can select a software/other backend. */
HRESULT WINAPI MFStartup(ULONG Version, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Version);
    UNREFERENCED_PARAMETER(Flags);
    return E_NOTIMPL;
}

HRESULT WINAPI MFShutdown(void)
{
    return (HRESULT)0xc00d36b6; /* MF_E_NOT_INITIALIZED */
}

HRESULT WINAPI MFCreateMediaType(IMFMediaType **Result)
{
    if (!Result) return E_POINTER;
    *Result = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI MFCreateSample(IMFSample **Result)
{
    if (!Result) return E_POINTER;
    *Result = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI MFCreateDXGIDeviceManager(UINT *Token, void **Result)
{
    if (!Result) return E_POINTER;
    *Result = NULL;
    if (!Token) return E_POINTER;
    return E_NOTIMPL;
}

HRESULT WINAPI MFCreateDXGISurfaceBuffer(REFIID Iid, IUnknown *Surface, UINT Index,
                                         BOOL BottomUp, IMFMediaBuffer **Result)
{
    UNREFERENCED_PARAMETER(Iid);
    UNREFERENCED_PARAMETER(Surface);
    UNREFERENCED_PARAMETER(Index);
    UNREFERENCED_PARAMETER(BottomUp);
    if (!Result) return E_POINTER;
    *Result = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI MFInitMediaTypeFromWaveFormatEx(IMFMediaType *Type, const void *Format, UINT32 Size)
{
    if (!Type || !Format || !Size) return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI MFTEnumEx(GUID Category, UINT32 Flags, const void *Input, const void *Output,
                        void ***Transforms, UINT32 *Count)
{
    UNREFERENCED_PARAMETER(Category);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Input);
    UNREFERENCED_PARAMETER(Output);
    if (!Transforms || !Count) return E_POINTER;
    *Transforms = NULL;
    *Count = 0;
    return E_NOTIMPL;
}
