/* ReactOS WinRT stream regression. SPDX-License-Identifier: MIT */
#define COBJMACROS
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Storage_Streams
#include <initguid.h>
#include <apitest.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.storage.streams.h>
#include <robuffer.h>

START_TEST(DataWriter)
{
    HRESULT (WINAPI *initialize)(RO_INIT_TYPE);
    HRESULT (WINAPI *create_string)(PCWSTR, UINT32, HSTRING *);
    HRESULT (WINAPI *delete_string)(HSTRING);
    HRESULT (WINAPI *activate)(HSTRING, IInspectable **);
    void (WINAPI *uninitialize)(void);
    const WCHAR class_name[] = L"Windows.Storage.Streams.DataWriter";
    HMODULE module = LoadLibraryW(L"combase.dll");
    HSTRING name = NULL;
    IInspectable *object = NULL;
    IDataWriter *writer = NULL;
    IBuffer *buffer = NULL;
    IBufferByteAccess *access = NULL;
    BYTE expected[300], *data = NULL;
    UINT32 length = 0;
    HRESULT hr;
    unsigned int i;

    if (!module) { win_skip("WinRT runtime is unavailable\n"); return; }
    initialize = (void *)GetProcAddress(module, "RoInitialize");
    create_string = (void *)GetProcAddress(module, "WindowsCreateString");
    delete_string = (void *)GetProcAddress(module, "WindowsDeleteString");
    activate = (void *)GetProcAddress(module, "RoActivateInstance");
    uninitialize = (void *)GetProcAddress(module, "RoUninitialize");
    if (!initialize || !create_string || !delete_string || !activate || !uninitialize)
    { win_skip("WinRT entrypoints unavailable\n"); FreeLibrary(module); return; }
    hr = initialize(RO_INIT_MULTITHREADED);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) { FreeLibrary(module); return; }
    hr = create_string(class_name, _countof(class_name) - 1, &name);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) goto done;
    hr = activate(name, &object);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) goto done;
    hr = IInspectable_QueryInterface(object, &IID_IDataWriter, (void **)&writer);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) goto done;
    hr = IDataWriter_get_UnstoredBufferLength(writer, &length);
    ok_hex(hr, S_OK); ok_int(length, 0);
    for (i = 0; i < sizeof(expected); ++i) expected[i] = (BYTE)i;
    hr = IDataWriter_WriteBytes(writer, 100, expected);
    ok_hex(hr, S_OK);
    /* Force growth beyond the initial allocation: the existing prefix must survive. */
    hr = IDataWriter_WriteBytes(writer, 200, expected + 100);
    ok_hex(hr, S_OK);
    hr = IDataWriter_get_UnstoredBufferLength(writer, &length);
    ok_hex(hr, S_OK); ok_int(length, 300);
    hr = IDataWriter_DetachBuffer(writer, &buffer);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) goto done;
    hr = IBuffer_get_Length(buffer, &length);
    ok_hex(hr, S_OK); ok_int(length, 300);
    hr = IBuffer_QueryInterface(buffer, &IID_IBufferByteAccess, (void **)&access);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) goto done;
    hr = IBufferByteAccess_Buffer(access, &data);
    ok_hex(hr, S_OK);
    if (SUCCEEDED(hr) && length == sizeof(expected))
        ok(!memcmp(data, expected, sizeof(expected)), "Buffer contents changed during growth\n");
    hr = IDataWriter_get_UnstoredBufferLength(writer, &length);
    ok_hex(hr, S_OK); ok_int(length, 0);
    hr = IDataWriter_WriteBytes(writer, 1, expected);
    ok_hex(hr, S_OK);
    length = 0;
    IBuffer_get_Length(buffer, &length);
    ok_int(length, 300);
    ok(data && data[0] == expected[0], "Detached buffer changed on subsequent write\n");
done:
    if (access) IBufferByteAccess_Release(access);
    if (buffer) IBuffer_Release(buffer);
    if (writer) IDataWriter_Release(writer);
    if (object) IInspectable_Release(object);
    if (name) delete_string(name);
    uninitialize();
    FreeLibrary(module);
}
