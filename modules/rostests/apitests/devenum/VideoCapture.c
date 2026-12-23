/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test capturing from cameras with DirectShow
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#define COBJMACROS
#include <windef.h>
#include <winbase.h>
#include <objbase.h>
#include <oleauto.h>
#include <dshow.h>
#include <qedit.h>

#define FRAME_COUNT 10

static LONG FramesLeft;
static LONG BadFrames;
static HANDLE FramesDone;
static LONG ExpectedSize;

static HRESULT WINAPI Callback_QueryInterface(ISampleGrabberCB *iface, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_ISampleGrabberCB))
    {
        *ppv = iface;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI Callback_AddRef(ISampleGrabberCB *iface)
{
    return 2;
}

static ULONG WINAPI Callback_Release(ISampleGrabberCB *iface)
{
    return 1;
}

static HRESULT WINAPI Callback_SampleCB(ISampleGrabberCB *iface, double Time, IMediaSample *Sample)
{
    LONG Length = IMediaSample_GetActualDataLength(Sample);

    /* The size is only known for uncompressed pictures */
    if (Length <= 0 || (ExpectedSize && Length != ExpectedSize))
        InterlockedIncrement(&BadFrames);

    if (InterlockedDecrement(&FramesLeft) == 0)
        SetEvent(FramesDone);

    return S_OK;
}

static HRESULT WINAPI Callback_BufferCB(ISampleGrabberCB *iface, double Time, BYTE *Buffer, LONG Length)
{
    return E_NOTIMPL;
}

static ISampleGrabberCBVtbl CallbackVtbl =
{
    Callback_QueryInterface,
    Callback_AddRef,
    Callback_Release,
    Callback_SampleCB,
    Callback_BufferCB
};

static ISampleGrabberCB Callback = { &CallbackVtbl };

static void TestCamera(IBaseFilter *Camera)
{
    ICaptureGraphBuilder2 *Builder = NULL;
    IGraphBuilder *Graph = NULL;
    IMediaControl *Control = NULL;
    ISampleGrabber *Grabber = NULL;
    IBaseFilter *GrabberFilter = NULL, *Renderer = NULL;
    AM_MEDIA_TYPE Type;
    HRESULT hr;
    int Round;

    hr = CoCreateInstance(&CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER, &IID_IGraphBuilder, (void **)&Graph);
    ok(hr == S_OK, "No filter graph, hr %#lx\n", hr);
    hr = CoCreateInstance(&CLSID_CaptureGraphBuilder2, NULL, CLSCTX_INPROC_SERVER,
                          &IID_ICaptureGraphBuilder2, (void **)&Builder);
    ok(hr == S_OK, "No capture graph builder, hr %#lx\n", hr);
    hr = CoCreateInstance(&CLSID_SampleGrabber, NULL, CLSCTX_INPROC_SERVER, &IID_IBaseFilter, (void **)&GrabberFilter);
    ok(hr == S_OK, "No sample grabber, hr %#lx\n", hr);
    hr = CoCreateInstance(&CLSID_NullRenderer, NULL, CLSCTX_INPROC_SERVER, &IID_IBaseFilter, (void **)&Renderer);
    ok(hr == S_OK, "No null renderer, hr %#lx\n", hr);
    if (!Graph || !Builder || !GrabberFilter || !Renderer)
        goto Cleanup;

    ICaptureGraphBuilder2_SetFiltergraph(Builder, Graph);
    hr = IGraphBuilder_AddFilter(Graph, Camera, L"Camera");
    ok(hr == S_OK, "AddFilter returned %#lx\n", hr);
    hr = IGraphBuilder_AddFilter(Graph, GrabberFilter, L"Grabber");
    ok(hr == S_OK, "AddFilter returned %#lx\n", hr);
    hr = IGraphBuilder_AddFilter(Graph, Renderer, L"Renderer");
    ok(hr == S_OK, "AddFilter returned %#lx\n", hr);

    IBaseFilter_QueryInterface(GrabberFilter, &IID_ISampleGrabber, (void **)&Grabber);
    ZeroMemory(&Type, sizeof(Type));
    Type.majortype = MEDIATYPE_Video;
    ISampleGrabber_SetMediaType(Grabber, &Type);

    hr = ICaptureGraphBuilder2_RenderStream(Builder, &PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                                            (IUnknown *)Camera, GrabberFilter, Renderer);
    ok(hr == S_OK, "RenderStream returned %#lx\n", hr);
    if (FAILED(hr))
        goto Cleanup;

    hr = ISampleGrabber_GetConnectedMediaType(Grabber, &Type);
    ok(hr == S_OK, "GetConnectedMediaType returned %#lx\n", hr);
    ExpectedSize = 0;
    if (hr == S_OK)
    {
        ok(IsEqualGUID(&Type.majortype, &MEDIATYPE_Video), "Not a video format\n");
        if (IsEqualGUID(&Type.subtype, &MEDIASUBTYPE_YUY2) &&
            IsEqualGUID(&Type.formattype, &FORMAT_VideoInfo))
        {
            VIDEOINFOHEADER *Info = (VIDEOINFOHEADER *)Type.pbFormat;

            ExpectedSize = Info->bmiHeader.biWidth * abs(Info->bmiHeader.biHeight) * 2;
        }
        CoTaskMemFree(Type.pbFormat);
    }

    ISampleGrabber_SetCallback(Grabber, &Callback, 0);
    IGraphBuilder_QueryInterface(Graph, &IID_IMediaControl, (void **)&Control);

    /* The camera has to start again after it was stopped */
    for (Round = 0; Round < 2; Round++)
    {
        BadFrames = 0;
        FramesLeft = FRAME_COUNT;
        ResetEvent(FramesDone);

        hr = IMediaControl_Run(Control);
        ok(SUCCEEDED(hr), "Run returned %#lx\n", hr);
        ok(WaitForSingleObject(FramesDone, 10000) == WAIT_OBJECT_0,
           "Round %d: %ld frames are missing\n", Round, FramesLeft);
        hr = IMediaControl_Stop(Control);
        ok(hr == S_OK, "Stop returned %#lx\n", hr);
        ok(BadFrames == 0, "Round %d: %ld bad frames\n", Round, BadFrames);
    }

    ISampleGrabber_SetCallback(Grabber, NULL, 0);

Cleanup:
    if (Control)
        IMediaControl_Release(Control);
    if (Grabber)
        ISampleGrabber_Release(Grabber);
    if (Renderer)
        IBaseFilter_Release(Renderer);
    if (GrabberFilter)
        IBaseFilter_Release(GrabberFilter);
    if (Builder)
        ICaptureGraphBuilder2_Release(Builder);
    if (Graph)
        ok(IGraphBuilder_Release(Graph) == 0, "The graph was not freed\n");
}

START_TEST(VideoCapture)
{
    ICreateDevEnum *DevEnum;
    IEnumMoniker *Enum = NULL;
    IMoniker *Moniker;
    UINT Count = 0;
    HRESULT hr;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    ok(hr == S_OK, "CoInitializeEx returned %#lx\n", hr);
    FramesDone = CreateEventW(NULL, TRUE, FALSE, NULL);

    hr = CoCreateInstance(&CLSID_SystemDeviceEnum, NULL, CLSCTX_INPROC_SERVER,
                          &IID_ICreateDevEnum, (void **)&DevEnum);
    ok(hr == S_OK, "No device enumerator, hr %#lx\n", hr);
    if (FAILED(hr))
        return;

    hr = ICreateDevEnum_CreateClassEnumerator(DevEnum, &CLSID_VideoInputDeviceCategory, &Enum, 0);
    ok(hr == S_OK || hr == S_FALSE, "CreateClassEnumerator returned %#lx\n", hr);

    while (Enum && IEnumMoniker_Next(Enum, 1, &Moniker, NULL) == S_OK)
    {
        IPropertyBag *Bag;
        IBaseFilter *Camera;
        LPOLESTR Name = NULL;
        VARIANT Value;

        hr = IMoniker_GetDisplayName(Moniker, NULL, NULL, &Name);
        ok(hr == S_OK, "GetDisplayName returned %#lx\n", hr);

        /* Older capture drivers are not of interest here */
        if (hr != S_OK || wcsncmp(Name, L"@device:pnp:", 12) != 0)
        {
            CoTaskMemFree(Name);
            IMoniker_Release(Moniker);
            continue;
        }

        Count++;
        trace("%S\n", Name);
        CoTaskMemFree(Name);

        hr = IMoniker_BindToStorage(Moniker, NULL, NULL, &IID_IPropertyBag, (void **)&Bag);
        ok(hr == S_OK, "BindToStorage returned %#lx\n", hr);
        if (hr == S_OK)
        {
            VariantInit(&Value);
            hr = IPropertyBag_Read(Bag, L"FriendlyName", &Value, NULL);
            ok(hr == S_OK && V_VT(&Value) == VT_BSTR, "No FriendlyName, hr %#lx\n", hr);
            VariantClear(&Value);
            hr = IPropertyBag_Read(Bag, L"DevicePath", &Value, NULL);
            ok(hr == S_OK && V_VT(&Value) == VT_BSTR, "No DevicePath, hr %#lx\n", hr);
            VariantClear(&Value);
            IPropertyBag_Release(Bag);
        }

        hr = IMoniker_BindToObject(Moniker, NULL, NULL, &IID_IBaseFilter, (void **)&Camera);
        ok(hr == S_OK, "BindToObject returned %#lx\n", hr);
        if (hr == S_OK)
        {
            TestCamera(Camera);
            IBaseFilter_Release(Camera);
        }
        IMoniker_Release(Moniker);
    }

    if (Count == 0)
        skip("No cameras\n");

    if (Enum)
        IEnumMoniker_Release(Enum);
    ICreateDevEnum_Release(DevEnum);
    CloseHandle(FramesDone);
    CoUninitialize();
}
