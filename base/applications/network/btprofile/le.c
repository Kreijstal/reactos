/* SPDX-License-Identifier: GPL-3.0-or-later
 * GATT discovery, BASS broadcast assistant and Mesh Proxy transport.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <bthdef.h>
#include <initguid.h>
#include <bluetoothleapis.h>
#include "profile.h"

#define MESH_PROXY 0x1828
#define MESH_DATA_IN 0x2add
#define MESH_DATA_OUT 0x2ade
#define ASCS 0x184e
#define BASS 0x184f
#define PACS 0x1850
#define CAS 0x1853
#define BASS_CONTROL 0x2bc7
#define BASS_STATE 0x2bc8

static int Hex(PCWSTR text, unsigned digits, unsigned *out)
{
    size_t n = wcslen(text);
    if (!n || n > digits || wcsspn(text, L"0123456789abcdefABCDEF") != n)
        return 0;
    *out = wcstoul(text, NULL, 16);
    return 1;
}

/* The generic device is used for discovery. Attribute reads and writes
 * require the individual service PDO, including its instance handle. */
static HANDLE Interface(uint64_t address, USHORT service)
{
    const GUID *guid = service ? &GUID_BLUETOOTH_GATT_SERVICE_DEVICE_INTERFACE :
                                &GUID_BLUETOOTHLE_DEVICE_INTERFACE;
    HDEVINFO devices = SetupDiGetClassDevsW(guid, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    SP_DEVICE_INTERFACE_DATA iface = {sizeof(iface)};
    SP_DEVINFO_DATA info = {sizeof(info)};
    DWORD index;
    HANDLE file = INVALID_HANDLE_VALUE;
    WCHAR target[40];

    if (devices == INVALID_HANDLE_VALUE)
        return file;
    if (service)
        _snwprintf(target, ARRAYSIZE(target), L"_%012I64x\\%04x", address, service);
    else
        _snwprintf(target, ARRAYSIZE(target), L"BTHLE\\Dev_%012I64x\\", address);
    for (index = 0; SetupDiEnumDeviceInterfaces(devices, NULL, guid, index, &iface); ++index)
    {
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail;
        DWORD needed = 0;
        ULONG status, problem;
        WCHAR instance[256];
        size_t n;
        SetupDiGetDeviceInterfaceDetailW(devices, &iface, NULL, 0, &needed, NULL);
        if (!needed || !(detail = malloc(needed)))
            continue;
        detail->cbSize = sizeof(*detail);
        if (SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, needed, NULL, &info) &&
            SetupDiGetDeviceInstanceIdW(devices, &info, instance, ARRAYSIZE(instance), NULL) &&
            CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) == CR_SUCCESS &&
            (status & DN_STARTED) && !(status & DN_HAS_PROBLEM))
        {
            n = wcslen(instance);
            if (!address)
                printf("%ls\n", instance);
            else if (service ? n >= wcslen(target) && !_wcsicmp(instance + n - wcslen(target), target) :
                     !_wcsnicmp(instance, target, wcslen(target)))
                file = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        }
        free(detail);
        if (file != INVALID_HANDLE_VALUE)
            break;
    }
    SetupDiDestroyDeviceInfoList(devices);
    return file;
}

static USHORT Uuid16(BTH_LE_UUID id)
{
    BTH_LE_UUID test = {0};
    if (id.IsShortUuid)
        return id.Value.ShortUuid;
    test.IsShortUuid = TRUE;
    test.Value.ShortUuid = (USHORT)id.Value.LongUuid.Data1;
    return IsBthLEUuidMatch(id, test) ? test.Value.ShortUuid : 0;
}

typedef struct
{
    HANDLE service;
    BTH_LE_GATT_CHARACTERISTIC *ch;
} ATTRIBUTE;

static int ReadValue(ATTRIBUTE *attr, BOOL bass)
{
    BYTE buffer[sizeof(BTH_LE_GATT_CHARACTERISTIC_VALUE) + BTH_LE_ATT_MAX_VALUE_SIZE];
    BTH_LE_GATT_CHARACTERISTIC_VALUE *value = (void *)buffer;
    USHORT actual;
    ULONG i;
    HRESULT hr = BluetoothGATTGetCharacteristicValue(attr->service, attr->ch, sizeof(buffer), value, &actual,
                                                     BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_DEVICE);
    if (FAILED(hr))
    {
        fprintf(stderr, "ATT read failed (0x%08lx).\n", hr);
        return 0;
    }
    if (bass && value->DataSize >= 15)
    {
        BYTE *d = value->Data;
        printf("source=%02x broadcast=%02x%02x%02x PA=%u encryption=%u ",
               d[0], d[11], d[10], d[9], d[12], d[13]);
    }
    for (i = 0; i < value->DataSize; ++i)
        printf("%02x", value->Data[i]);
    puts("");
    return 1;
}

static int WriteValue(void *context, const uint8_t *data, size_t length)
{
    ATTRIBUTE *attr = context;
    BYTE buffer[sizeof(BTH_LE_GATT_CHARACTERISTIC_VALUE) + BTH_LE_ATT_MAX_VALUE_SIZE];
    BTH_LE_GATT_CHARACTERISTIC_VALUE *value = (void *)buffer;
    HRESULT hr;
    if (length > BTH_LE_ATT_MAX_VALUE_SIZE || (!attr->ch->IsWritable && !attr->ch->IsWritableWithoutResponse))
        return 0;
    value->DataSize = (ULONG)length;
    memcpy(value->Data, data, length);
    hr = BluetoothGATTSetCharacteristicValue(attr->service, attr->ch, value, 0,
            attr->ch->IsWritable ? 0 : BLUETOOTH_GATT_FLAG_WRITE_WITHOUT_RESPONSE);
    if (FAILED(hr))
        fprintf(stderr, "ATT write failed (0x%08lx).\n", hr);
    return SUCCEEDED(hr);
}

typedef struct
{
    HANDLE done;
    BOOL mesh;
    int result;
    BT_MESH_RX message;
    ULONG size;
    BYTE data[BTH_LE_ATT_MAX_VALUE_SIZE];
} NOTIFICATION;

static void CALLBACK Changed(BTH_LE_GATT_EVENT_TYPE type, PVOID parameter, PVOID context)
{
    BLUETOOTH_GATT_VALUE_CHANGED_EVENT *event = parameter;
    NOTIFICATION *n = context;
    BTH_LE_GATT_CHARACTERISTIC_VALUE *value;

    if (type != CharacteristicValueChangedEvent || n->result)
        return;
    value = event->CharacteristicValue;
    if (!value || value->DataSize > sizeof(n->data) || value->DataSize > event->CharacteristicValueDataSize)
        n->result = -1;
    else if (n->mesh)
        n->result = BtMeshReceive(&n->message, value->Data, value->DataSize);
    else
    {
        n->size = value->DataSize;
        memcpy(n->data, value->Data, n->size);
        n->result = 1;
    }
    if (n->result)
        SetEvent(n->done);
}

/* Collect one notification or one complete Proxy PDU. Preserve the
 * peer's prior subscription, including another client's indication bit. */
static int ReceiveValue(ATTRIBUTE *attr, BOOL mesh)
{
    BLUETOOTH_GATT_VALUE_CHANGED_EVENT_REGISTRATION reg = {0};
    BLUETOOTH_GATT_EVENT_HANDLE handle = NULL;
    BTH_LE_GATT_DESCRIPTOR *list = NULL;
    BTH_LE_GATT_DESCRIPTOR_VALUE saved = {0}, config;
    NOTIFICATION n = {0};
    USHORT i, count, actual;
    ULONG j;
    BOOL changed = FALSE;
    int ok = 0;
    HRESULT hr;

    if (!attr->ch->IsNotifiable && (!attr->ch->IsIndicatable || mesh))
        return 0;
    hr = BluetoothGATTGetDescriptors(attr->service, attr->ch, 0, NULL, &count, 0);
    if (hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA) || !count || !(list = calloc(count, sizeof(*list))))
        return 0;
    hr = BluetoothGATTGetDescriptors(attr->service, attr->ch, count, list, &actual, 0);
    if (FAILED(hr) || actual > count)
        goto cleanup;
    for (i = 0; i < actual; ++i)
        if (list[i].DescriptorType == ClientCharacteristicConfiguration)
            break;
    if (i == actual || FAILED(BluetoothGATTGetDescriptorValue(attr->service, &list[i], sizeof(saved),
                               &saved, NULL, BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_DEVICE)))
        goto cleanup;
    n.mesh = mesh;
    n.done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!n.done)
        goto cleanup;
    reg.NumCharacteristics = 1;
    reg.Characteristics[0] = *attr->ch;
    if (FAILED(BluetoothGATTRegisterEvent(attr->service, CharacteristicValueChangedEvent,
                                          &reg, Changed, &n, &handle, 0)))
        goto cleanup;
    config = saved;
    if (attr->ch->IsNotifiable)
        config.ClientCharacteristicConfiguration.IsSubscribeToNotification = TRUE;
    else
        config.ClientCharacteristicConfiguration.IsSubscribeToIndication = TRUE;
    if (memcmp(&config.ClientCharacteristicConfiguration, &saved.ClientCharacteristicConfiguration,
               sizeof(config.ClientCharacteristicConfiguration)))
    {
        if (FAILED(BluetoothGATTSetDescriptorValue(attr->service, &list[i], &config, 0)))
            goto cleanup;
        changed = TRUE;
    }
    ok = WaitForSingleObject(n.done, 20000) == WAIT_OBJECT_0;
cleanup:
    if (handle)
        BluetoothGATTUnregisterEvent(handle, 0);
    if (changed && FAILED(BluetoothGATTSetDescriptorValue(attr->service, &list[i], &saved, 0)))
    {
        fputs("Failed to restore the previous subscription.\n", stderr);
        ok = 0;
    }
    if (n.done)
        CloseHandle(n.done);
    free(list);
    if (!ok || n.result != 1)
        return 0;
    if (mesh)
        printf("type=%u ", n.message.type);
    for (j = 0; j < (mesh ? n.message.length : n.size); ++j)
        printf("%02x", mesh ? n.message.data[j] : n.data[j]);
    puts("");
    return 1;
}

typedef struct
{
    unsigned service, characteristic, type;
    BOOL receive, mesh;
    uint8_t data[BTH_LE_ATT_MAX_VALUE_SIZE];
    size_t length;
} OPERATION;

static int ParseValue(PCWSTR text, OPERATION *op, size_t capacity)
{
    unsigned byte;
    size_t i, n = wcslen(text);
    if (!n || (n & 1) || n / 2 > capacity)
        return 0;
    for (i = 0; i < n; i += 2)
    {
        WCHAR hex[3] = {text[i], text[i + 1], 0};
        if (!Hex(hex, 2, &byte))
            return 0;
        op->data[i / 2] = (uint8_t)byte;
    }
    op->length = n / 2;
    return 1;
}

static int ParseOperation(int argc, WCHAR **args, OPERATION *op)
{
    unsigned sid, broadcast, id;
    uint64_t source;
    if (argc == 3 && !_wcsicmp(args[1], L"le-info"))
        return 1;
    if (argc == 3 && !_wcsicmp(args[1], L"mesh-receive"))
    {
        op->mesh = TRUE;
        op->receive = TRUE;
        op->service = MESH_PROXY;
        op->characteristic = MESH_DATA_OUT;
        return 1;
    }
    op->receive = !_wcsicmp(args[1], L"le-watch");
    if (argc == 6 && !_wcsicmp(args[1], L"le-write"))
        return Hex(args[3], 4, &op->service) && op->service &&
               Hex(args[4], 4, &op->characteristic) && op->characteristic &&
               ParseValue(args[5], op, sizeof(op->data));
    if (argc == 5 && (op->receive || !_wcsicmp(args[1], L"le-read")))
        return Hex(args[3], 4, &op->service) && op->service &&
               Hex(args[4], 4, &op->characteristic) && op->characteristic;
    if (argc == 5 && !_wcsicmp(args[1], L"mesh-send"))
    {
        op->mesh = TRUE;
        op->service = MESH_PROXY;
        op->characteristic = MESH_DATA_IN;
        return Hex(args[3], 1, &op->type) && op->type <= 2 &&
               ParseValue(args[4], op, sizeof(((BT_MESH_RX *)0)->data));
    }
    op->service = BASS;
    op->characteristic = BASS_CONTROL;
    if (argc == 7 && !_wcsicmp(args[1], L"auracast-add"))
    {
        unsigned type = !_wcsicmp(args[4], L"random");
        op->length = 21;
        return (type || !_wcsicmp(args[4], L"public")) && BtAddress(args[3], &source) &&
               Hex(args[5], 1, &sid) && Hex(args[6], 6, &broadcast) &&
               BtBassAdd(op->data, source, type, sid, broadcast);
    }
    if (argc != 4 || !Hex(args[3], 2, &id))
        return 0;
    op->data[1] = (uint8_t)id;
    if (!_wcsicmp(args[1], L"auracast-stop"))
    {
        op->data[0] = 3; /* Modify Source. No PA synchronization, no subgroups. */
        op->data[3] = op->data[4] = 0xff;
        op->length = 6;
        return 1;
    }
    if (!_wcsicmp(args[1], L"auracast-remove"))
    {
        op->data[0] = 5;
        op->length = 2;
        return 1;
    }
    return 0;
}

/* The radio can publish the database before PnP enables the service
 * interfaces. Only value access needs the service handle. Bound the total
 * wait across services and never retry an attribute write. */
static HANDLE OpenGattService(uint64_t address, USHORT handle, DWORD started)
{
    HANDLE file;
    for (;;)
    {
        file = Interface(address, handle);
        if (file != INVALID_HANDLE_VALUE)
            return file;
        if (GetTickCount() - started >= 8000)
        {
            fprintf(stderr, "Service handle %04x is unavailable. Check that the device has started.\n", handle);
            return INVALID_HANDLE_VALUE;
        }
        Sleep(100);
    }
}

static int VisitService(HANDLE device, uint64_t address, BTH_LE_GATT_SERVICE *service,
                        const OPERATION *op, DWORD started)
{
    BTH_LE_GATT_CHARACTERISTIC *list = NULL;
    USHORT uuid = Uuid16(service->ServiceUuid);
    USHORT count = 0, i, capacity;
    ATTRIBUTE attr = {INVALID_HANDLE_VALUE, NULL};
    int ok = 0;
    HRESULT hr;

    if (!op->service)
        printf("Service %04x handle %04x %s\n", uuid, service->AttributeHandle,
               uuid == ASCS ? "Audio Stream Control" : uuid == PACS ? "Published Audio Capabilities" :
               uuid == BASS ? "Broadcast Audio Scan" : uuid == CAS ? "Common Audio" :
               uuid == MESH_PROXY ? "Mesh Proxy" : "");
    hr = BluetoothGATTGetCharacteristics(device, service, 0, NULL, &count, 0);
    if (hr == S_OK && !count)
    {
        ok = !op->service;
        goto cleanup;
    }
    if (hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA) || !count || !(list = calloc(count, sizeof(*list))))
        goto cleanup;
    capacity = count;
    hr = BluetoothGATTGetCharacteristics(device, service, capacity, list, &count, 0);
    if (FAILED(hr) || count > capacity)
        goto cleanup;
    ok = !op->service;
    for (i = 0; i < count; ++i)
    {
        USHORT ch = Uuid16(list[i].CharacteristicUuid);
        attr.ch = &list[i];
        if (!op->service)
        {
            printf("  %04x handle %04x %c%c%c\n", ch, list[i].CharacteristicValueHandle, list[i].IsReadable ? 'R' : '-',
                   list[i].IsWritable || list[i].IsWritableWithoutResponse ? 'W' : '-',
                   list[i].IsNotifiable || list[i].IsIndicatable ? 'N' : '-');
            if (!list[i].IsReadable || !((uuid == BASS && ch == BASS_STATE) || uuid == PACS || uuid == ASCS))
                continue;
        }
        else if (ch != op->characteristic)
            continue;
        if (attr.service == INVALID_HANDLE_VALUE)
        {
            attr.service = OpenGattService(address, service->AttributeHandle, started);
            if (attr.service == INVALID_HANDLE_VALUE)
            {
                ok = 0;
                break;
            }
        }
        if (!op->service)
        {
            if (!ReadValue(&attr, uuid == BASS))
                ok = 0;
            continue;
        }
        if (op->receive)
            ok = ReceiveValue(&attr, op->mesh);
        else if (!op->length)
            ok = ReadValue(&attr, uuid == BASS && ch == BASS_STATE);
        else if (op->mesh)
        {
            BT_STREAM bearer = {&attr, NULL, WriteValue};
            ok = BtMeshSend(&bearer, op->type, op->data, op->length);
        }
        else
            ok = WriteValue(&attr, op->data, op->length);
        break;
    }
cleanup:
    free(list);
    if (attr.service != INVALID_HANDLE_VALUE)
        CloseHandle(attr.service);
    return ok;
}

int LeCommand(int argc, WCHAR **argv, uint64_t address)
{
    OPERATION op = {0};
    BTH_LE_GATT_SERVICE *services = NULL;
    USHORT count = 0, i, capacity;
    HANDLE device;
    DWORD started;
    HRESULT hr;
    int ok = 0;

    if (!address)
    {
        Interface(0, 0);
        return 0;
    }
    if (!ParseOperation(argc, argv, &op))
        return 2;
    device = Interface(address, 0);
    if (device == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "No LE device interface for %012I64X.\n", address);
        return 1;
    }
    hr = BluetoothGATTGetServices(device, 0, NULL, &count, 0);
    if (hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA) || !count || !(services = calloc(count, sizeof(*services))))
        goto cleanup;
    capacity = count;
    hr = BluetoothGATTGetServices(device, capacity, services, &count, 0);
    if (FAILED(hr) || count > capacity)
        goto cleanup;
    started = GetTickCount();
    ok = !op.service;
    for (i = 0; i < count; ++i)
    {
        if (op.service && op.service != Uuid16(services[i].ServiceUuid))
            continue;
        if (op.service)
        {
            ok = VisitService(device, address, &services[i], &op, started);
            break;
        }
        if (!VisitService(device, address, &services[i], &op, started))
            ok = 0;
    }
cleanup:
    if (!ok)
        fprintf(stderr, "Could not complete the requested GATT operation.\n");
    free(services);
    CloseHandle(device);
    return ok ? 0 : 1;
}
