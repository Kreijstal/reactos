/* ReactOS WinRT property value tests. SPDX-License-Identifier: MIT */
#define COBJMACROS
#define WIDL_using_Windows_Foundation
#include <initguid.h>
#include <apitest.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>

static HRESULT (WINAPI *create_string)(PCWSTR, UINT32, HSTRING *);
static HRESULT (WINAPI *delete_string)(HSTRING);
static PCWSTR (WINAPI *raw_buffer)(HSTRING, UINT32 *);

static void test_number(IPropertyValueStatics *factory)
{
    IInspectable *object = NULL;
    IPropertyValue *value = NULL;
    IReference_INT32 *ref = NULL;
    PropertyType type = PropertyType_Empty;
    INT32 number = 0;
    GUID guid;
    HRESULT hr;

    hr = IPropertyValueStatics_CreateInt32(factory, -123, &object);
    ok_hex(hr, S_OK);
    if (!object) return;
    hr = IInspectable_QueryInterface(object, &IID_IPropertyValue, (void **)&value);
    ok_hex(hr, S_OK);
    if (value)
    {
        hr = IPropertyValue_get_Type(value, &type);
        ok_hex(hr, S_OK);
        ok_int(type, PropertyType_Int32);
        hr = IPropertyValue_GetGuid(value, &guid);
        ok_hex(hr, TYPE_E_TYPEMISMATCH);
        IPropertyValue_Release(value);
    }
    hr = IInspectable_QueryInterface(object, &IID_IReference_INT32, (void **)&ref);
    ok_hex(hr, S_OK);
    IInspectable_Release(object);
    if (ref)
    {
        hr = IReference_INT32_get_Value(ref, &number);
        ok_hex(hr, S_OK);
        ok_int(number, -123);
        IReference_INT32_Release(ref);
    }
}

static void test_strings(IPropertyValueStatics *factory)
{
    static const WCHAR text[] = L"Tab\0Row";
    IInspectable *object = NULL;
    IPropertyValue *value = NULL;
    IReference_HSTRING *ref = NULL;
    HSTRING input[2] = {NULL, NULL}, output = NULL, *array = NULL;
    UINT32 length = 0, count = 0, i;
    const WCHAR *data;
    HRESULT hr;

    hr = create_string(text, _countof(text) - 1, &input[0]);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) return;
    hr = IPropertyValueStatics_CreateString(factory, input[0], &object);
    ok_hex(hr, S_OK);
    if (object)
    {
        hr = IInspectable_QueryInterface(object, &IID_IReference_HSTRING, (void **)&ref);
        ok_hex(hr, S_OK);
        IInspectable_Release(object);
        object = NULL;
    }
    hr = IPropertyValueStatics_CreateStringArray(factory, _countof(input), input, &object);
    ok_hex(hr, S_OK);
    delete_string(input[0]);

    if (ref)
    {
        hr = IReference_HSTRING_get_Value(ref, &output);
        ok_hex(hr, S_OK);
        IReference_HSTRING_Release(ref);
    }
    if (object)
    {
        hr = IInspectable_QueryInterface(object, &IID_IPropertyValue, (void **)&value);
        ok_hex(hr, S_OK);
        IInspectable_Release(object);
    }
    if (value)
    {
        hr = IPropertyValue_GetStringArray(value, &count, &array);
        ok_hex(hr, S_OK);
        IPropertyValue_Release(value);
        ok_int(count, 2);
        if (array && count == 2)
        {
            data = raw_buffer(array[0], &length);
            ok(length == _countof(text) - 1 && !memcmp(data, text, length * sizeof(WCHAR)),
               "Boxed string array lost its contents\n");
            ok(!array[1], "Expected an empty string\n");
        }
        for (i = 0; i < count; ++i) delete_string(array[i]);
        CoTaskMemFree(array);
    }
    data = raw_buffer(output, &length);
    ok(length == _countof(text) - 1 && !memcmp(data, text, length * sizeof(WCHAR)),
       "Boxed string lost its contents\n");
    delete_string(output);
}

static void test_arrays(IPropertyValueStatics *factory)
{
    INT32 input[] = {42, -7}, *first = NULL, *second = NULL;
    UINT32 count = 0;
    IInspectable *object = NULL;
    IPropertyValue *value = NULL;
    HRESULT hr;

    hr = IPropertyValueStatics_CreateInt32Array(factory, _countof(input), input, &object);
    ok_hex(hr, S_OK);
    if (!object) return;
    input[0] = 0;
    hr = IInspectable_QueryInterface(object, &IID_IPropertyValue, (void **)&value);
    ok_hex(hr, S_OK);
    IInspectable_Release(object);
    if (!value) return;
    hr = IPropertyValue_GetInt32Array(value, &count, &first);
    ok_hex(hr, S_OK);
    ok_int(count, 2);
    if (first && count == 2) first[0] = 100;
    hr = IPropertyValue_GetInt32Array(value, &count, &second);
    ok_hex(hr, S_OK);
    ok(first != second, "The getters returned the same array\n");
    IPropertyValue_Release(value);
    ok_int(count, 2);
    if (second && count == 2)
    {
        ok_int(second[0], 42);
        ok_int(second[1], -7);
    }
    CoTaskMemFree(first);
    CoTaskMemFree(second);
}

START_TEST(PropertyValue)
{
    static const WCHAR class_name[] = L"Windows.Foundation.PropertyValue";
    HRESULT (WINAPI *initialize)(RO_INIT_TYPE);
    void (WINAPI *uninitialize)(void);
    HRESULT (WINAPI *get_factory)(HSTRING, REFIID, void **);
    HMODULE module = LoadLibraryW(L"combase.dll");
    IPropertyValueStatics *factory = NULL;
    HSTRING name = NULL;
    HRESULT hr;

    if (!module) { win_skip("WinRT runtime is unavailable\n"); return; }
    initialize = (void *)GetProcAddress(module, "RoInitialize");
    uninitialize = (void *)GetProcAddress(module, "RoUninitialize");
    create_string = (void *)GetProcAddress(module, "WindowsCreateString");
    delete_string = (void *)GetProcAddress(module, "WindowsDeleteString");
    raw_buffer = (void *)GetProcAddress(module, "WindowsGetStringRawBuffer");
    get_factory = (void *)GetProcAddress(module, "RoGetActivationFactory");
    if (!initialize || !uninitialize || !create_string || !delete_string || !raw_buffer || !get_factory)
    {
        win_skip("WinRT entrypoints unavailable\n");
        FreeLibrary(module);
        return;
    }
    hr = initialize(RO_INIT_MULTITHREADED);
    ok_hex(hr, S_OK);
    if (SUCCEEDED(hr))
    {
        hr = create_string(class_name, _countof(class_name) - 1, &name);
        ok_hex(hr, S_OK);
        if (SUCCEEDED(hr))
        {
            hr = get_factory(name, &IID_IPropertyValueStatics, (void **)&factory);
            ok_hex(hr, S_OK);
            delete_string(name);
            if (factory)
            {
                test_number(factory);
                test_strings(factory);
                test_arrays(factory);
                IPropertyValueStatics_Release(factory);
            }
        }
        uninitialize();
    }
    FreeLibrary(module);
}
