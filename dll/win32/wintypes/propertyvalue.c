/*
 * Copyright 2022-2025 Zhiyi Zhang for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/* Adapted from Wine dlls/wintypes/main.c at 1134f5fac4fab00cfa1a972e0b23bd5cb62d46f5. */
#include "private.h"

WINE_DEFAULT_DEBUG_CHANNEL(wintypes);

struct property_value_statics
{
    IActivationFactory IActivationFactory_iface;
    IPropertyValueStatics IPropertyValueStatics_iface;
    LONG ref;
};

static inline struct property_value_statics *impl_pvs_from_IActivationFactory(IActivationFactory *iface)
{
    return CONTAINING_RECORD(iface, struct property_value_statics, IActivationFactory_iface);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_factory_QueryInterface(IActivationFactory *iface, REFIID iid,
        void **out)
{
    struct property_value_statics *impl = impl_pvs_from_IActivationFactory(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IUnknown)
            || IsEqualGUID(iid, &IID_IInspectable)
            || IsEqualGUID(iid, &IID_IAgileObject)
            || IsEqualGUID(iid, &IID_IActivationFactory))
    {
        IUnknown_AddRef(iface);
        *out = iface;
        return S_OK;
    }

    if (IsEqualGUID(iid, &IID_IPropertyValueStatics))
    {
        IUnknown_AddRef(iface);
        *out = &impl->IPropertyValueStatics_iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE property_value_statics_factory_AddRef(IActivationFactory *iface)
{
    struct property_value_statics *impl = impl_pvs_from_IActivationFactory(iface);
    ULONG ref = InterlockedIncrement(&impl->ref);
    TRACE("iface %p, ref %lu.\n", iface, ref);
    return ref;
}

static ULONG STDMETHODCALLTYPE property_value_statics_factory_Release(IActivationFactory *iface)
{
    struct property_value_statics *impl = impl_pvs_from_IActivationFactory(iface);
    ULONG ref = InterlockedDecrement(&impl->ref);
    TRACE("iface %p, ref %lu.\n", iface, ref);
    return ref;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_factory_GetIids(IActivationFactory *iface, ULONG *iid_count,
        IID **iids)
{
    FIXME("iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_factory_GetRuntimeClassName(IActivationFactory *iface,
        HSTRING *class_name)
{
    FIXME("iface %p, class_name %p stub!\n", iface, class_name);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_factory_GetTrustLevel(IActivationFactory *iface,
        TrustLevel *trust_level)
{
    FIXME("iface %p, trust_level %p stub!\n", iface, trust_level);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_factory_ActivateInstance(IActivationFactory *iface,
        IInspectable **instance)
{
    FIXME("iface %p, instance %p stub!\n", iface, instance);
    return E_NOTIMPL;
}

static const struct IActivationFactoryVtbl property_value_statics_factory_vtbl =
{
    property_value_statics_factory_QueryInterface,
    property_value_statics_factory_AddRef,
    property_value_statics_factory_Release,
    /* IInspectable methods */
    property_value_statics_factory_GetIids,
    property_value_statics_factory_GetRuntimeClassName,
    property_value_statics_factory_GetTrustLevel,
    /* IActivationFactory methods */
    property_value_statics_factory_ActivateInstance,
};

struct property_value
{
    IPropertyValue IPropertyValue_iface;
    union
    {
        IReference_BYTE byte_iface;
        IReference_INT16 int16_iface;
        IReference_INT32 int32_iface;
        IReference_UINT32 uint32_iface;
        IReference_INT64 int64_iface;
        IReference_UINT64 uint64_iface;
        IReference_boolean boolean_iface;
        IReference_FLOAT float_iface;
        IReference_DOUBLE double_iface;
        IReference_DateTime datetime_iface;
        IReference_TimeSpan timespan_iface;
        IReference_GUID guid_iface;
        IReference_Point point_iface;
        IReference_Size size_iface;
        IReference_Rect rect_iface;
        IReference_HSTRING hstring_iface;
    } irefs;
    PropertyType type;
    unsigned int value_size;
    void *value;
    LONG ref;
};

static inline struct property_value *impl_from_IPropertyValue(IPropertyValue *iface)
{
    return CONTAINING_RECORD(iface, struct property_value, IPropertyValue_iface);
}

static inline struct property_value *impl_from_IInspectable(IInspectable *iface)
{
    return CONTAINING_RECORD(iface, struct property_value, IPropertyValue_iface);
}

#define property_value_get_primitive(type) _property_value_get_primitive(iface, type, value, sizeof(*value))
static HRESULT _property_value_get_primitive(IPropertyValue *iface, PropertyType type, void *value, size_t size)
{
    struct property_value *impl = impl_from_IPropertyValue(iface);

    if (!value)
        return E_POINTER;

    if (impl->type != type)
        return TYPE_E_TYPEMISMATCH;

    memcpy(value, impl->value, size);
    return S_OK;
}

#define property_value_get_primitive_array(type) _property_value_get_primitive_array(iface, type, value_size, (void **)value, sizeof(**value))
static HRESULT _property_value_get_primitive_array(IPropertyValue *iface, PropertyType type, unsigned int *value_size,
        void **value, size_t unit_size)
{
    struct property_value *impl = impl_from_IPropertyValue(iface);

    if (!value_size || !value)
        return E_POINTER;

    if (impl->type != type)
        return TYPE_E_TYPEMISMATCH;

    /* The caller owns the returned array, independently of the box. */
    *value_size = 0;
    *value = NULL;
    if (!impl->value_size)
        return S_OK;
    *value = CoTaskMemAlloc(impl->value_size * unit_size);
    if (!*value)
        return E_OUTOFMEMORY;
    memcpy(*value, impl->value, impl->value_size * unit_size);
    *value_size = impl->value_size;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE property_value_QueryInterface(IPropertyValue *iface, REFIID riid, void **out)
{
    struct property_value *impl = impl_from_IPropertyValue(iface);

    TRACE("%p, %s, %p\n", impl, debugstr_guid(riid), out);

    if (IsEqualIID(riid, &IID_IUnknown)
        || IsEqualIID(riid, &IID_IInspectable)
        || IsEqualIID(riid, &IID_IPropertyValue))
    {
        IPropertyValue_AddRef(iface);
        *out = &impl->IPropertyValue_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_BYTE) && impl->type == PropertyType_UInt8)
    {
        IReference_BYTE_AddRef(&impl->irefs.byte_iface);
        *out = &impl->irefs.byte_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_INT16) && impl->type == PropertyType_Int16)
    {
        IReference_INT16_AddRef(&impl->irefs.int16_iface);
        *out = &impl->irefs.int16_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_INT32) && impl->type == PropertyType_Int32)
    {
        IReference_INT32_AddRef(&impl->irefs.int32_iface);
        *out = &impl->irefs.int32_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_UINT32) && impl->type == PropertyType_UInt32)
    {
        IReference_UINT32_AddRef(&impl->irefs.uint32_iface);
        *out = &impl->irefs.uint32_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_INT64) && impl->type == PropertyType_Int64)
    {
        IReference_INT64_AddRef(&impl->irefs.int64_iface);
        *out = &impl->irefs.int64_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_UINT64) && impl->type == PropertyType_UInt64)
    {
        IReference_UINT64_AddRef(&impl->irefs.uint64_iface);
        *out = &impl->irefs.uint64_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_boolean) && impl->type == PropertyType_Boolean)
    {
        IReference_boolean_AddRef(&impl->irefs.boolean_iface);
        *out = &impl->irefs.boolean_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_FLOAT) && impl->type == PropertyType_Single)
    {
        IReference_FLOAT_AddRef(&impl->irefs.float_iface);
        *out = &impl->irefs.float_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_DOUBLE) && impl->type == PropertyType_Double)
    {
        IReference_DOUBLE_AddRef(&impl->irefs.double_iface);
        *out = &impl->irefs.double_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_DateTime) && impl->type == PropertyType_DateTime)
    {
        IReference_DateTime_AddRef(&impl->irefs.datetime_iface);
        *out = &impl->irefs.datetime_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_TimeSpan) && impl->type == PropertyType_TimeSpan)
    {
        IReference_TimeSpan_AddRef(&impl->irefs.timespan_iface);
        *out = &impl->irefs.timespan_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_GUID) && impl->type == PropertyType_Guid)
    {
        IReference_GUID_AddRef(&impl->irefs.guid_iface);
        *out = &impl->irefs.guid_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_Point) && impl->type == PropertyType_Point)
    {
        IReference_Point_AddRef(&impl->irefs.point_iface);
        *out = &impl->irefs.point_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_Size) && impl->type == PropertyType_Size)
    {
        IReference_Size_AddRef(&impl->irefs.size_iface);
        *out = &impl->irefs.size_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_Rect) && impl->type == PropertyType_Rect)
    {
        IReference_Rect_AddRef(&impl->irefs.rect_iface);
        *out = &impl->irefs.rect_iface;
        return S_OK;
    }
    else if (IsEqualIID(riid, &IID_IReference_HSTRING) && impl->type == PropertyType_String)
    {
        IReference_HSTRING_AddRef(&impl->irefs.hstring_iface);
        *out = &impl->irefs.hstring_iface;
        return S_OK;
    }

    FIXME("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE property_value_AddRef(IPropertyValue *iface)
{
    struct property_value *impl = impl_from_IPropertyValue(iface);
    ULONG refcount = InterlockedIncrement(&impl->ref);

    TRACE("%p, refcount %lu.\n", iface, refcount);

    return refcount;
}

static ULONG STDMETHODCALLTYPE property_value_Release(IPropertyValue *iface)
{
    struct property_value *impl = impl_from_IPropertyValue(iface);
    ULONG refcount = InterlockedDecrement(&impl->ref);

    TRACE("%p, refcount %lu.\n", iface, refcount);

    if (!refcount)
    {
        if (impl->value)
        {
            if (impl->type == PropertyType_String)
            {
                WindowsDeleteString(*(HSTRING *)impl->value);
            }
            else if (impl->type == PropertyType_StringArray)
            {
                HSTRING *string_array = impl->value;
                unsigned int i;

                for (i = 0; i < impl->value_size; i++)
                    WindowsDeleteString(string_array[i]);
            }
            free(impl->value);
        }
        free(impl);
    }

    return refcount;
}

static HRESULT STDMETHODCALLTYPE property_value_GetIids(IPropertyValue *iface, ULONG *iid_count, IID **iids)
{
    FIXME("iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_GetRuntimeClassName(IPropertyValue *iface, HSTRING *class_name)
{
    FIXME("iface %p, class_name %p stub!\n", iface, class_name);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_GetTrustLevel(IPropertyValue *iface, TrustLevel *trust_level)
{
    FIXME("iface %p, trust_level %p stub!\n", iface, trust_level);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_get_Type(IPropertyValue *iface, enum PropertyType *type)
{
    struct property_value *impl = impl_from_IPropertyValue(iface);

    TRACE("iface %p, type %p.\n", iface, type);

    if (!type)
        return E_POINTER;

    *type = impl->type;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE property_value_get_IsNumericScalar(IPropertyValue *iface, boolean *value)
{
    TRACE("iface %p, value %p.\n", iface, value);

    *value = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt8(IPropertyValue *iface, BYTE *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_UInt8);
}

static HRESULT STDMETHODCALLTYPE property_value_GetInt16(IPropertyValue *iface, INT16 *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Int16);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt16(IPropertyValue *iface, UINT16 *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_UInt16);
}

static HRESULT STDMETHODCALLTYPE property_value_GetInt32(IPropertyValue *iface, INT32 *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Int32);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt32(IPropertyValue *iface, UINT32 *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_UInt32);
}

static HRESULT STDMETHODCALLTYPE property_value_GetInt64(IPropertyValue *iface, INT64 *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Int64);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt64(IPropertyValue *iface, UINT64 *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_UInt64);
}

static HRESULT STDMETHODCALLTYPE property_value_GetSingle(IPropertyValue *iface, FLOAT *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Single);
}

static HRESULT STDMETHODCALLTYPE property_value_GetDouble(IPropertyValue *iface, DOUBLE *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Double);
}

static HRESULT STDMETHODCALLTYPE property_value_GetChar16(IPropertyValue *iface, WCHAR *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Char16);
}

static HRESULT STDMETHODCALLTYPE property_value_GetBoolean(IPropertyValue *iface, boolean *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Boolean);
}

static HRESULT STDMETHODCALLTYPE property_value_GetString(IPropertyValue *iface, HSTRING *value)
{
    HRESULT hr;

    TRACE("iface %p, value %p.\n", iface, value);

    hr = property_value_get_primitive(PropertyType_String);
    if (SUCCEEDED(hr))
        hr = WindowsDuplicateString(*value, value);
    return hr;
}

static HRESULT STDMETHODCALLTYPE property_value_GetGuid(IPropertyValue *iface, GUID *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Guid);
}

static HRESULT STDMETHODCALLTYPE property_value_GetDateTime(IPropertyValue *iface,
                                                            struct DateTime *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_DateTime);
}

static HRESULT STDMETHODCALLTYPE property_value_GetTimeSpan(IPropertyValue *iface, struct TimeSpan *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_TimeSpan);
}

static HRESULT STDMETHODCALLTYPE property_value_GetPoint(IPropertyValue *iface, struct Point *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Point);
}

static HRESULT STDMETHODCALLTYPE property_value_GetSize(IPropertyValue *iface, struct Size *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Size);
}

static HRESULT STDMETHODCALLTYPE property_value_GetRect(IPropertyValue *iface, struct Rect *value)
{
    TRACE("iface %p, value %p.\n", iface, value);
    return property_value_get_primitive(PropertyType_Rect);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt8Array(IPropertyValue *iface, UINT32 *value_size, BYTE **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_UInt8Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetInt16Array(IPropertyValue *iface, UINT32 *value_size, INT16 **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_Int16Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt16Array(IPropertyValue *iface, UINT32 *value_size, UINT16 **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_UInt16Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetInt32Array(IPropertyValue *iface, UINT32 *value_size, INT32 **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_Int32Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt32Array(IPropertyValue *iface, UINT32 *value_size, UINT32 **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_UInt32Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetInt64Array(IPropertyValue *iface, UINT32 *value_size, INT64 **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_Int64Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetUInt64Array(IPropertyValue *iface, UINT32 *value_size, UINT64 **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_UInt64Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetSingleArray(IPropertyValue *iface, UINT32 *value_size, FLOAT **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_SingleArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetDoubleArray(IPropertyValue *iface, UINT32 *value_size, DOUBLE **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_DoubleArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetChar16Array(IPropertyValue *iface, UINT32 *value_size, WCHAR **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_Char16Array);
}

static HRESULT STDMETHODCALLTYPE property_value_GetBooleanArray(IPropertyValue *iface, UINT32 *value_size, boolean **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_BooleanArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetStringArray(IPropertyValue *iface, UINT32 *value_size, HSTRING **value)
{
    unsigned int i;
    HRESULT hr;

    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);

    hr = property_value_get_primitive_array(PropertyType_StringArray);
    if (SUCCEEDED(hr))
    {
        for (i = 0; i < *value_size; i++)
        {
            if (FAILED(hr = WindowsDuplicateString((*value)[i], &(*value)[i])))
            {
                while (i) WindowsDeleteString((*value)[--i]);
                CoTaskMemFree(*value);
                *value = NULL;
                *value_size = 0;
                break;
            }
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE property_value_GetInspectableArray(IPropertyValue *iface, UINT32 *value_size, IInspectable ***value)
{
    FIXME("iface %p, value_size %p, value %p stub!\n", iface, value_size, value);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_GetGuidArray(IPropertyValue *iface, UINT32 *value_size, GUID **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_GuidArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetDateTimeArray(IPropertyValue *iface, UINT32 *value_size, struct DateTime **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_DateTimeArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetTimeSpanArray(IPropertyValue *iface, UINT32 *value_size, struct TimeSpan **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_TimeSpanArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetPointArray(IPropertyValue *iface, UINT32 *value_size, struct Point **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_PointArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetSizeArray(IPropertyValue *iface, UINT32 *value_size, struct Size **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_SizeArray);
}

static HRESULT STDMETHODCALLTYPE property_value_GetRectArray(IPropertyValue *iface, UINT32 *value_size, struct Rect **value)
{
    TRACE("iface %p, value_size %p, value %p.\n", iface, value_size, value);
    return property_value_get_primitive_array(PropertyType_RectArray);
}

static const struct IPropertyValueVtbl property_value_vtbl =
{
    property_value_QueryInterface,
    property_value_AddRef,
    property_value_Release,
    /* IInspectable methods */
    property_value_GetIids,
    property_value_GetRuntimeClassName,
    property_value_GetTrustLevel,
    /* IPropertyValue methods */
    property_value_get_Type,
    property_value_get_IsNumericScalar,
    property_value_GetUInt8,
    property_value_GetInt16,
    property_value_GetUInt16,
    property_value_GetInt32,
    property_value_GetUInt32,
    property_value_GetInt64,
    property_value_GetUInt64,
    property_value_GetSingle,
    property_value_GetDouble,
    property_value_GetChar16,
    property_value_GetBoolean,
    property_value_GetString,
    property_value_GetGuid,
    property_value_GetDateTime,
    property_value_GetTimeSpan,
    property_value_GetPoint,
    property_value_GetSize,
    property_value_GetRect,
    property_value_GetUInt8Array,
    property_value_GetInt16Array,
    property_value_GetUInt16Array,
    property_value_GetInt32Array,
    property_value_GetUInt32Array,
    property_value_GetInt64Array,
    property_value_GetUInt64Array,
    property_value_GetSingleArray,
    property_value_GetDoubleArray,
    property_value_GetChar16Array,
    property_value_GetBooleanArray,
    property_value_GetStringArray,
    property_value_GetInspectableArray,
    property_value_GetGuidArray,
    property_value_GetDateTimeArray,
    property_value_GetTimeSpanArray,
    property_value_GetPointArray,
    property_value_GetSizeArray,
    property_value_GetRectArray,
};

#define create_primitive_property_value(type) _create_primitive_property_value(type, &value, 1, sizeof(value), property_value)
#define create_primitive_property_value_array(type) _create_primitive_property_value(type, value, value_size, sizeof(*value), property_value)
static HRESULT _create_primitive_property_value(PropertyType type, void *value,
        unsigned int count, size_t unit_size, IInspectable **property_value)
{
    struct property_value *impl;

    if (!property_value)
        return E_POINTER;
    *property_value = NULL;
    if (count && !value)
        return E_POINTER;
    if (count && unit_size > ~(size_t)0 / count)
        return E_OUTOFMEMORY;

    impl = calloc(1, sizeof(*impl));
    if (!impl)
        return E_OUTOFMEMORY;

    impl->IPropertyValue_iface.lpVtbl = &property_value_vtbl;
    impl->type = type;
    impl->ref = 1;
    if (type != PropertyType_Empty && count)
    {
        impl->value = malloc(unit_size * count);
        if (!impl->value)
        {
            free(impl);
            return E_OUTOFMEMORY;
        }
        memcpy(impl->value, value, unit_size * count);
        impl->value_size = count;
    }

    *property_value = (IInspectable *)&impl->IPropertyValue_iface;
    return S_OK;
}

#define create_primitive_property_value_iref(type, iref_vtbl, vtbl)                      \
    do                                                                                   \
    {                                                                                    \
        HRESULT hr = create_primitive_property_value(type);                              \
        if (hr == S_OK)                                                                  \
        {                                                                                \
            struct property_value *value_impl = impl_from_IInspectable(*property_value); \
            value_impl->iref_vtbl = &vtbl;                                               \
        }                                                                                \
        return hr;                                                                       \
    } while (0)

DEFINE_IINSPECTABLE_(iref_byte, IReference_BYTE, struct property_value,
                     impl_from_IReference_BYTE, irefs.byte_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_byte_get_Value(IReference_BYTE *iface, UINT8 *value)
{
    struct property_value *impl = impl_from_IReference_BYTE(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetUInt8(&impl->IPropertyValue_iface, value);
}

static const struct IReference_BYTEVtbl iref_byte_vtbl =
{
    iref_byte_QueryInterface,
    iref_byte_AddRef,
    iref_byte_Release,
    /* IInspectable methods */
    iref_byte_GetIids,
    iref_byte_GetRuntimeClassName,
    iref_byte_GetTrustLevel,
    /* IReference<BYTE> methods */
    iref_byte_get_Value,
};

DEFINE_IINSPECTABLE_(iref_int16, IReference_INT16, struct property_value,
                     impl_from_IReference_INT16, irefs.int16_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_int16_get_Value(IReference_INT16 *iface, INT16 *value)
{
    struct property_value *impl = impl_from_IReference_INT16(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetInt16(&impl->IPropertyValue_iface, value);
}

static const struct IReference_INT16Vtbl iref_int16_vtbl =
{
    iref_int16_QueryInterface,
    iref_int16_AddRef,
    iref_int16_Release,
    /* IInspectable methods */
    iref_int16_GetIids,
    iref_int16_GetRuntimeClassName,
    iref_int16_GetTrustLevel,
    /* IReference<INT16> methods */
    iref_int16_get_Value,
};

DEFINE_IINSPECTABLE_(iref_int32, IReference_INT32, struct property_value,
                     impl_from_IReference_INT32, irefs.int32_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_int32_get_Value(IReference_INT32 *iface, INT32 *value)
{
    struct property_value *impl = impl_from_IReference_INT32(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetInt32(&impl->IPropertyValue_iface, value);
}

static const struct IReference_INT32Vtbl iref_int32_vtbl =
{
    iref_int32_QueryInterface,
    iref_int32_AddRef,
    iref_int32_Release,
    /* IInspectable methods */
    iref_int32_GetIids,
    iref_int32_GetRuntimeClassName,
    iref_int32_GetTrustLevel,
    /* IReference<INT32> methods */
    iref_int32_get_Value,
};

DEFINE_IINSPECTABLE_(iref_uint32, IReference_UINT32, struct property_value,
                     impl_from_IReference_UINT32, irefs.uint32_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_uint32_get_Value(IReference_UINT32 *iface, UINT32 *value)
{
    struct property_value *impl = impl_from_IReference_UINT32(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetUInt32(&impl->IPropertyValue_iface, value);
}

static const struct IReference_UINT32Vtbl iref_uint32_vtbl =
{
    iref_uint32_QueryInterface,
    iref_uint32_AddRef,
    iref_uint32_Release,
    /* IInspectable methods */
    iref_uint32_GetIids,
    iref_uint32_GetRuntimeClassName,
    iref_uint32_GetTrustLevel,
    /* IReference<UINT32> methods */
    iref_uint32_get_Value,
};

DEFINE_IINSPECTABLE_(iref_int64, IReference_INT64, struct property_value,
                     impl_from_IReference_INT64, irefs.int64_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_int64_get_Value(IReference_INT64 *iface, INT64 *value)
{
    struct property_value *impl = impl_from_IReference_INT64(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetInt64(&impl->IPropertyValue_iface, value);
}

static const struct IReference_INT64Vtbl iref_int64_vtbl =
{
    iref_int64_QueryInterface,
    iref_int64_AddRef,
    iref_int64_Release,
    /* IInspectable methods */
    iref_int64_GetIids,
    iref_int64_GetRuntimeClassName,
    iref_int64_GetTrustLevel,
    /* IReference<INT64> methods */
    iref_int64_get_Value,
};

DEFINE_IINSPECTABLE_(iref_uint64, IReference_UINT64, struct property_value,
                     impl_from_IReference_UINT64, irefs.uint64_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_uint64_get_Value(IReference_UINT64 *iface, UINT64 *value)
{
    struct property_value *impl = impl_from_IReference_UINT64(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetUInt64(&impl->IPropertyValue_iface, value);
}

static const struct IReference_UINT64Vtbl iref_uint64_vtbl =
{
    iref_uint64_QueryInterface,
    iref_uint64_AddRef,
    iref_uint64_Release,
    /* IInspectable methods */
    iref_uint64_GetIids,
    iref_uint64_GetRuntimeClassName,
    iref_uint64_GetTrustLevel,
    /* IReference<UINT64> methods */
    iref_uint64_get_Value,
};

DEFINE_IINSPECTABLE_(iref_boolean, IReference_boolean, struct property_value,
                     impl_from_IReference_boolean, irefs.boolean_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_boolean_get_Value(IReference_boolean *iface, boolean *value)
{
    struct property_value *impl = impl_from_IReference_boolean(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetBoolean(&impl->IPropertyValue_iface, value);
}

static const struct IReference_booleanVtbl iref_boolean_vtbl =
{
    iref_boolean_QueryInterface,
    iref_boolean_AddRef,
    iref_boolean_Release,
    /* IInspectable methods */
    iref_boolean_GetIids,
    iref_boolean_GetRuntimeClassName,
    iref_boolean_GetTrustLevel,
    /* IReference<boolean> methods */
    iref_boolean_get_Value,
};

DEFINE_IINSPECTABLE_(iref_hstring, IReference_HSTRING, struct property_value,
                     impl_from_IReference_HSTRING, irefs.hstring_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_hstring_get_Value(IReference_HSTRING *iface, HSTRING *value)
{
    struct property_value *impl = impl_from_IReference_HSTRING(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetString(&impl->IPropertyValue_iface, value);
}

static const struct IReference_HSTRINGVtbl iref_hstring_vtbl =
{
    iref_hstring_QueryInterface,
    iref_hstring_AddRef,
    iref_hstring_Release,
    /* IInspectable methods */
    iref_hstring_GetIids,
    iref_hstring_GetRuntimeClassName,
    iref_hstring_GetTrustLevel,
    /* IReference<HSTRING> methods */
    iref_hstring_get_Value,
};

DEFINE_IINSPECTABLE_(iref_float, IReference_FLOAT, struct property_value,
                     impl_from_IReference_FLOAT, irefs.float_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_float_get_Value(IReference_FLOAT *iface, FLOAT *value)
{
    struct property_value *impl = impl_from_IReference_FLOAT(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetSingle(&impl->IPropertyValue_iface, value);
}

static const struct IReference_FLOATVtbl iref_float_vtbl =
{
    iref_float_QueryInterface,
    iref_float_AddRef,
    iref_float_Release,
    /* IInspectable methods */
    iref_float_GetIids,
    iref_float_GetRuntimeClassName,
    iref_float_GetTrustLevel,
    /* IReference<FLOAT> methods */
    iref_float_get_Value,
};

DEFINE_IINSPECTABLE_(iref_double, IReference_DOUBLE, struct property_value,
                     impl_from_IReference_DOUBLE, irefs.double_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_double_get_Value(IReference_DOUBLE *iface, DOUBLE *value)
{
    struct property_value *impl = impl_from_IReference_DOUBLE(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetDouble(&impl->IPropertyValue_iface, value);
}

static const struct IReference_DOUBLEVtbl iref_double_vtbl =
{
    iref_double_QueryInterface,
    iref_double_AddRef,
    iref_double_Release,
    /* IInspectable methods */
    iref_double_GetIids,
    iref_double_GetRuntimeClassName,
    iref_double_GetTrustLevel,
    /* IReference<DOUBLE> methods */
    iref_double_get_Value,
};

DEFINE_IINSPECTABLE_(iref_datetime, IReference_DateTime, struct property_value,
                     impl_from_IReference_DateTime, irefs.datetime_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_datetime_get_Value(IReference_DateTime *iface, DateTime *value)
{
    struct property_value *impl = impl_from_IReference_DateTime(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetDateTime(&impl->IPropertyValue_iface, value);
}

static const struct IReference_DateTimeVtbl iref_datetime_vtbl =
{
    iref_datetime_QueryInterface,
    iref_datetime_AddRef,
    iref_datetime_Release,
    /* IInspectable methods */
    iref_datetime_GetIids,
    iref_datetime_GetRuntimeClassName,
    iref_datetime_GetTrustLevel,
    /* IReference<DateTime> methods */
    iref_datetime_get_Value,
};

DEFINE_IINSPECTABLE_(iref_timespan, IReference_TimeSpan, struct property_value,
                     impl_from_IReference_TimeSpan, irefs.timespan_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_timespan_get_Value(IReference_TimeSpan *iface, TimeSpan *value)
{
    struct property_value *impl = impl_from_IReference_TimeSpan(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetTimeSpan(&impl->IPropertyValue_iface, value);
}

static const struct IReference_TimeSpanVtbl iref_timespan_vtbl =
{
    iref_timespan_QueryInterface,
    iref_timespan_AddRef,
    iref_timespan_Release,
    /* IInspectable methods */
    iref_timespan_GetIids,
    iref_timespan_GetRuntimeClassName,
    iref_timespan_GetTrustLevel,
    /* IReference<TimeSpan> methods */
    iref_timespan_get_Value,
};

DEFINE_IINSPECTABLE_(iref_guid, IReference_GUID, struct property_value,
                     impl_from_IReference_GUID, irefs.guid_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_guid_get_Value(IReference_GUID *iface, GUID *value)
{
    struct property_value *impl = impl_from_IReference_GUID(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetGuid(&impl->IPropertyValue_iface, value);
}

static const struct IReference_GUIDVtbl iref_guid_vtbl =
{
    iref_guid_QueryInterface,
    iref_guid_AddRef,
    iref_guid_Release,
    /* IInspectable methods */
    iref_guid_GetIids,
    iref_guid_GetRuntimeClassName,
    iref_guid_GetTrustLevel,
    /* IReference<GUID> methods */
    iref_guid_get_Value,
};

DEFINE_IINSPECTABLE_(iref_point, IReference_Point, struct property_value,
                     impl_from_IReference_Point, irefs.point_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_point_get_Value(IReference_Point *iface, Point *value)
{
    struct property_value *impl = impl_from_IReference_Point(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetPoint(&impl->IPropertyValue_iface, value);
}

static const struct IReference_PointVtbl iref_point_vtbl =
{
    iref_point_QueryInterface,
    iref_point_AddRef,
    iref_point_Release,
    /* IInspectable methods */
    iref_point_GetIids,
    iref_point_GetRuntimeClassName,
    iref_point_GetTrustLevel,
    /* IReference<Point> methods */
    iref_point_get_Value,
};

DEFINE_IINSPECTABLE_(iref_size, IReference_Size, struct property_value,
                     impl_from_IReference_Size, irefs.size_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_size_get_Value(IReference_Size *iface, Size *value)
{
    struct property_value *impl = impl_from_IReference_Size(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetSize(&impl->IPropertyValue_iface, value);
}

static const struct IReference_SizeVtbl iref_size_vtbl =
{
    iref_size_QueryInterface,
    iref_size_AddRef,
    iref_size_Release,
    /* IInspectable methods */
    iref_size_GetIids,
    iref_size_GetRuntimeClassName,
    iref_size_GetTrustLevel,
    /* IReference<Size> methods */
    iref_size_get_Value,
};

DEFINE_IINSPECTABLE_(iref_rect, IReference_Rect, struct property_value,
                     impl_from_IReference_Rect, irefs.rect_iface, &impl->IPropertyValue_iface);

static HRESULT STDMETHODCALLTYPE iref_rect_get_Value(IReference_Rect *iface, Rect *value)
{
    struct property_value *impl = impl_from_IReference_Rect(iface);

    TRACE("iface %p, value %p.\n", iface, value);

    return property_value_GetRect(&impl->IPropertyValue_iface, value);
}

static const struct IReference_RectVtbl iref_rect_vtbl =
{
    iref_rect_QueryInterface,
    iref_rect_AddRef,
    iref_rect_Release,
    /* IInspectable methods */
    iref_rect_GetIids,
    iref_rect_GetRuntimeClassName,
    iref_rect_GetTrustLevel,
    /* IReference<Rect> methods */
    iref_rect_get_Value,
};

DEFINE_IINSPECTABLE(property_value_statics, IPropertyValueStatics, struct property_value_statics, IActivationFactory_iface)

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateEmpty(IPropertyValueStatics *iface,
        IInspectable **property_value)
{
    TRACE("iface %p, property_value %p.\n", iface, property_value);

    if (!property_value)
        return E_POINTER;

    *property_value = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt8(IPropertyValueStatics *iface,
        BYTE value, IInspectable **property_value)
{
    TRACE("iface %p, value %#x, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_UInt8, irefs.byte_iface.lpVtbl, iref_byte_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInt16(IPropertyValueStatics *iface,
        INT16 value, IInspectable **property_value)
{
    TRACE("iface %p, value %d, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_Int16, irefs.int16_iface.lpVtbl, iref_int16_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt16(IPropertyValueStatics *iface,
        UINT16 value, IInspectable **property_value)
{
    TRACE("iface %p, value %u, property_value %p.\n", iface, value, property_value);
    return create_primitive_property_value(PropertyType_UInt16);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInt32(IPropertyValueStatics *iface,
        INT32 value, IInspectable **property_value)
{
    TRACE("iface %p, value %d, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_Int32, irefs.int32_iface.lpVtbl, iref_int32_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt32(IPropertyValueStatics *iface,
        UINT32 value, IInspectable **property_value)
{
    TRACE("iface %p, value %u, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_UInt32, irefs.uint32_iface.lpVtbl, iref_uint32_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInt64(IPropertyValueStatics *iface,
        INT64 value, IInspectable **property_value)
{
    TRACE("iface %p, value %I64d, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_Int64, irefs.int64_iface.lpVtbl, iref_int64_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt64(IPropertyValueStatics *iface,
        UINT64 value, IInspectable **property_value)
{
    TRACE("iface %p, value %I64u, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_UInt64, irefs.uint64_iface.lpVtbl, iref_uint64_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateSingle(IPropertyValueStatics *iface,
        FLOAT value, IInspectable **property_value)
{
    TRACE("iface %p, value %f, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_Single, irefs.float_iface.lpVtbl, iref_float_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateDouble(IPropertyValueStatics *iface,
        DOUBLE value, IInspectable **property_value)
{
    TRACE("iface %p, value %f, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_Double, irefs.double_iface.lpVtbl, iref_double_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateChar16(IPropertyValueStatics *iface,
        WCHAR value, IInspectable **property_value)
{
    TRACE("iface %p, value %s, property_value %p.\n", iface, wine_dbgstr_wn(&value, 1), property_value);
    return create_primitive_property_value(PropertyType_Char16);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateBoolean(IPropertyValueStatics *iface,
        boolean value, IInspectable **property_value)
{
    TRACE("iface %p, value %d, property_value %p.\n", iface, value, property_value);
    create_primitive_property_value_iref(PropertyType_Boolean, irefs.boolean_iface.lpVtbl, iref_boolean_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateString(IPropertyValueStatics *iface,
        HSTRING value_str, IInspectable **property_value)
{
    HSTRING value;
    HRESULT hr;

    TRACE("iface %p, value %s, property_value %p.\n", iface, debugstr_hstring(value_str), property_value);

    if (!property_value)
        return E_POINTER;

    if (FAILED(hr = WindowsDuplicateString(value_str, &value)))
    {
        *property_value = NULL;
        return hr;
    }

    hr = create_primitive_property_value(PropertyType_String);
    if (SUCCEEDED(hr))
        impl_from_IInspectable(*property_value)->irefs.hstring_iface.lpVtbl = &iref_hstring_vtbl;
    else
        WindowsDeleteString(value);
    return hr;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInspectable(IPropertyValueStatics *iface,
        IInspectable *value, IInspectable **property_value)
{
    FIXME("iface %p, value %p, property_value %p stub!\n", iface, value, property_value);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateGuid(IPropertyValueStatics *iface,
        GUID value, IInspectable **property_value)
{
    TRACE("iface %p, value %s, property_value %p.\n", iface, wine_dbgstr_guid(&value), property_value);
    create_primitive_property_value_iref(PropertyType_Guid, irefs.guid_iface.lpVtbl, iref_guid_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateDateTime(IPropertyValueStatics *iface,
        DateTime value, IInspectable **property_value)
{
    TRACE("iface %p, value %I64d, property_value %p.\n", iface, value.UniversalTime, property_value);
    create_primitive_property_value_iref(PropertyType_DateTime, irefs.datetime_iface.lpVtbl, iref_datetime_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateTimeSpan(IPropertyValueStatics *iface,
        TimeSpan value, IInspectable **property_value)
{
    TRACE("iface %p, value %I64d, property_value %p.\n", iface, value.Duration, property_value);
    create_primitive_property_value_iref(PropertyType_TimeSpan, irefs.timespan_iface.lpVtbl, iref_timespan_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreatePoint(IPropertyValueStatics *iface,
        Point value, IInspectable **property_value)
{
    TRACE("iface %p, value (%f, %f), property_value %p.\n", iface, value.X, value.Y, property_value);
    create_primitive_property_value_iref(PropertyType_Point, irefs.point_iface.lpVtbl, iref_point_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateSize(IPropertyValueStatics *iface,
        Size value, IInspectable **property_value)
{
    TRACE("iface %p, value (%fx%f), property_value %p.\n", iface, value.Width, value.Height, property_value);
    create_primitive_property_value_iref(PropertyType_Size, irefs.size_iface.lpVtbl, iref_size_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateRect(IPropertyValueStatics *iface,
        Rect value, IInspectable **property_value)
{
    TRACE("iface %p, value (%f, %f %fx%f), property_value %p.\n", iface, value.X, value.Y,
            value.Width, value.Height, property_value);
    create_primitive_property_value_iref(PropertyType_Rect, irefs.rect_iface.lpVtbl, iref_rect_vtbl);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt8Array(IPropertyValueStatics *iface,
        UINT32 value_size, BYTE *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_UInt8Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInt16Array(IPropertyValueStatics *iface,
        UINT32 value_size, INT16 *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_Int16Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt16Array(IPropertyValueStatics *iface,
        UINT32 value_size, UINT16 *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_UInt16Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInt32Array(IPropertyValueStatics *iface,
        UINT32 value_size, INT32 *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_Int32Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt32Array(IPropertyValueStatics *iface,
        UINT32 value_size, UINT32 *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_UInt32Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInt64Array(IPropertyValueStatics *iface,
        UINT32 value_size, INT64 *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_Int64Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateUInt64Array(IPropertyValueStatics *iface,
        UINT32 value_size, UINT64 *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_UInt64Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateSingleArray(IPropertyValueStatics *iface,
        UINT32 value_size, FLOAT *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_SingleArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateDoubleArray(IPropertyValueStatics *iface,
        UINT32 value_size, DOUBLE *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_DoubleArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateChar16Array(IPropertyValueStatics *iface,
        UINT32 value_size, WCHAR *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_Char16Array);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateBooleanArray(IPropertyValueStatics *iface,
        UINT32 value_size, boolean *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_BooleanArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateStringArray(IPropertyValueStatics *iface,
        UINT32 value_size, HSTRING *value, IInspectable **property_value)
{
    struct property_value *impl;
    HSTRING *strings;
    unsigned int i;
    HRESULT hr;

    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);

    if (FAILED(hr = create_primitive_property_value_array(PropertyType_StringArray)))
        return hr;
    impl = impl_from_IInspectable(*property_value);
    strings = impl->value;
    for (i = 0; i < value_size; i++)
    {
        if (FAILED(hr = WindowsDuplicateString(value[i], &strings[i])))
        {
            impl->value_size = i;
            IPropertyValue_Release(&impl->IPropertyValue_iface);
            *property_value = NULL;
            return hr;
        }
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateInspectableArray(IPropertyValueStatics *iface,
        UINT32 value_size, IInspectable **value, IInspectable **property_value)
{
    FIXME("iface %p, value_size %u, value %p, property_value %p stub!\n", iface, value_size, value, property_value);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateGuidArray(IPropertyValueStatics *iface,
        UINT32 value_size, GUID *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_GuidArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateDateTimeArray(IPropertyValueStatics *iface,
        UINT32 value_size, DateTime *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_DateTimeArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateTimeSpanArray(IPropertyValueStatics *iface,
        UINT32 value_size, TimeSpan *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_TimeSpanArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreatePointArray(IPropertyValueStatics *iface,
        UINT32 value_size, Point *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_PointArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateSizeArray(IPropertyValueStatics *iface,
        UINT32 value_size, Size *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_SizeArray);
}

static HRESULT STDMETHODCALLTYPE property_value_statics_CreateRectArray(IPropertyValueStatics *iface,
        UINT32 value_size, Rect *value, IInspectable **property_value)
{
    TRACE("iface %p, value_size %u, value %p, property_value %p.\n", iface, value_size, value, property_value);
    return create_primitive_property_value_array(PropertyType_RectArray);
}

static const struct IPropertyValueStaticsVtbl property_value_statics_vtbl =
{
    property_value_statics_QueryInterface,
    property_value_statics_AddRef,
    property_value_statics_Release,
    /* IInspectable methods */
    property_value_statics_GetIids,
    property_value_statics_GetRuntimeClassName,
    property_value_statics_GetTrustLevel,
    /* IPropertyValueStatics methods */
    property_value_statics_CreateEmpty,
    property_value_statics_CreateUInt8,
    property_value_statics_CreateInt16,
    property_value_statics_CreateUInt16,
    property_value_statics_CreateInt32,
    property_value_statics_CreateUInt32,
    property_value_statics_CreateInt64,
    property_value_statics_CreateUInt64,
    property_value_statics_CreateSingle,
    property_value_statics_CreateDouble,
    property_value_statics_CreateChar16,
    property_value_statics_CreateBoolean,
    property_value_statics_CreateString,
    property_value_statics_CreateInspectable,
    property_value_statics_CreateGuid,
    property_value_statics_CreateDateTime,
    property_value_statics_CreateTimeSpan,
    property_value_statics_CreatePoint,
    property_value_statics_CreateSize,
    property_value_statics_CreateRect,
    property_value_statics_CreateUInt8Array,
    property_value_statics_CreateInt16Array,
    property_value_statics_CreateUInt16Array,
    property_value_statics_CreateInt32Array,
    property_value_statics_CreateUInt32Array,
    property_value_statics_CreateInt64Array,
    property_value_statics_CreateUInt64Array,
    property_value_statics_CreateSingleArray,
    property_value_statics_CreateDoubleArray,
    property_value_statics_CreateChar16Array,
    property_value_statics_CreateBooleanArray,
    property_value_statics_CreateStringArray,
    property_value_statics_CreateInspectableArray,
    property_value_statics_CreateGuidArray,
    property_value_statics_CreateDateTimeArray,
    property_value_statics_CreateTimeSpanArray,
    property_value_statics_CreatePointArray,
    property_value_statics_CreateSizeArray,
    property_value_statics_CreateRectArray,
};

static struct property_value_statics property_value_statics =
{
    {&property_value_statics_factory_vtbl},
    {&property_value_statics_vtbl},
    1
};

IActivationFactory *property_value_activation_factory = &property_value_statics.IActivationFactory_iface;
