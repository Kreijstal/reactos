/* ReactOS WinRT class activation. SPDX-License-Identifier: LGPL-2.1-or-later */
#include <initguid.h>
#include "private.h"
HRESULT WINAPI DllGetActivationFactory(HSTRING name, IActivationFactory **factory)
{
    const WCHAR *class_name;
    IActivationFactory *selected = NULL;
    if (!factory) return E_POINTER;
    *factory = NULL;
    if (!name) return E_INVALIDARG;
    class_name = WindowsGetStringRawBuffer(name, NULL);
    if (!wcscmp(class_name, L"Windows.Storage.Streams.DataWriter"))
        selected = data_writer_activation_factory;
    else if (!wcscmp(class_name, L"Windows.Storage.Streams.Buffer"))
        selected = buffer_activation_factory;
    else if (!wcscmp(class_name, L"Windows.Foundation.PropertyValue"))
        selected = property_value_activation_factory;
    if (!selected) return CLASS_E_CLASSNOTAVAILABLE;
    return IActivationFactory_QueryInterface(selected, &IID_IActivationFactory, (void **)factory);
}
