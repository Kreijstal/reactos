/*
 * PROJECT:     ReactOS WoW64
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System calls of 32-bit programs that Wine has no thunk for
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ros_wow64_private.h"

/*
 * LPC ports. A 32-bit program builds its PORT_MESSAGE, and the views of a
 * connection, in the 64-bit layout, on Windows as well (see the port test of
 * ntdll_winetest). They need no conversion.
 */

NTSTATUS
WINAPI
wow64_NtAcceptConnectPort(UINT *args)
{
    ULONG *PortHandle32 = get_ptr(&args);
    ULONG PortContext = get_ulong(&args);
    PPORT_MESSAGE ConnectionRequest = get_ptr(&args);
    BOOLEAN AcceptConnection = get_ulong(&args);
    PPORT_VIEW ServerView = get_ptr(&args);
    PREMOTE_PORT_VIEW ClientView = get_ptr(&args);
    HANDLE PortHandle = NULL;
    NTSTATUS Status;

    *PortHandle32 = 0;
    Status = NtAcceptConnectPort(&PortHandle,
                                 ULongToPtr(PortContext),
                                 ConnectionRequest,
                                 AcceptConnection,
                                 ServerView,
                                 ClientView);
    put_handle(PortHandle32, PortHandle);
    return Status;
}

NTSTATUS
WINAPI
wow64_NtConnectPort(UINT *args)
{
    ULONG *PortHandle32 = get_ptr(&args);
    UNICODE_STRING32 *PortName32 = get_ptr(&args);
    PSECURITY_QUALITY_OF_SERVICE SecurityQos = get_ptr(&args);
    PPORT_VIEW ClientView = get_ptr(&args);
    PREMOTE_PORT_VIEW ServerView = get_ptr(&args);
    PULONG MaxMessageLength = get_ptr(&args);
    PVOID ConnectionInformation = get_ptr(&args);
    PULONG ConnectionInformationLength = get_ptr(&args);
    UNICODE_STRING PortName;
    HANDLE PortHandle = NULL;
    NTSTATUS Status;

    *PortHandle32 = 0;
    Status = NtConnectPort(&PortHandle,
                           unicode_str_32to64(&PortName, PortName32),
                           SecurityQos,
                           ClientView,
                           ServerView,
                           MaxMessageLength,
                           ConnectionInformation,
                           ConnectionInformationLength);
    put_handle(PortHandle32, PortHandle);
    return Status;
}

NTSTATUS
WINAPI
wow64_NtCreateWaitablePort(UINT *args)
{
    ULONG *PortHandle32 = get_ptr(&args);
    OBJECT_ATTRIBUTES32 *ObjectAttributes32 = get_ptr(&args);
    ULONG MaxConnectInfoLength = get_ulong(&args);
    ULONG MaxDataLength = get_ulong(&args);
    ULONG NPMessageQueueSize = get_ulong(&args);
    struct object_attr64 ObjectAttributes;
    HANDLE PortHandle = NULL;
    NTSTATUS Status;

    *PortHandle32 = 0;
    Status = NtCreateWaitablePort(&PortHandle,
                                  objattr_32to64(&ObjectAttributes, ObjectAttributes32),
                                  MaxConnectInfoLength,
                                  MaxDataLength,
                                  NPMessageQueueSize);
    put_handle(PortHandle32, PortHandle);
    return Status;
}

NTSTATUS
WINAPI
wow64_NtListenPort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE ConnectionRequest = get_ptr(&args);

    return NtListenPort(PortHandle, ConnectionRequest);
}

NTSTATUS
WINAPI
wow64_NtReplyPort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE LpcReply = get_ptr(&args);

    return NtReplyPort(PortHandle, LpcReply);
}

NTSTATUS
WINAPI
wow64_NtReplyWaitReplyPort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE ReplyMessage = get_ptr(&args);

    return NtReplyWaitReplyPort(PortHandle, ReplyMessage);
}

NTSTATUS
WINAPI
wow64_NtReplyWaitReceivePortEx(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    ULONG *PortContext32 = get_ptr(&args);
    PPORT_MESSAGE ReplyMessage = get_ptr(&args);
    PPORT_MESSAGE ReceiveMessage = get_ptr(&args);
    PLARGE_INTEGER Timeout = get_ptr(&args);
    PVOID PortContext = NULL;
    NTSTATUS Status;

    Status = NtReplyWaitReceivePortEx(PortHandle,
                                      PortContext32 ? &PortContext : NULL,
                                      ReplyMessage,
                                      ReceiveMessage,
                                      Timeout);
    if (PortContext32 && NT_SUCCESS(Status))
        *PortContext32 = PtrToUlong(PortContext);
    return Status;
}

NTSTATUS
WINAPI
wow64_NtReplyWaitReceivePort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    ULONG *PortContext32 = get_ptr(&args);
    PPORT_MESSAGE ReplyMessage = get_ptr(&args);
    PPORT_MESSAGE ReceiveMessage = get_ptr(&args);
    PVOID PortContext = NULL;
    NTSTATUS Status;

    Status = NtReplyWaitReceivePort(PortHandle,
                                    PortContext32 ? &PortContext : NULL,
                                    ReplyMessage,
                                    ReceiveMessage);
    if (PortContext32 && NT_SUCCESS(Status))
        *PortContext32 = PtrToUlong(PortContext);
    return Status;
}

NTSTATUS
WINAPI
wow64_NtRequestPort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE LpcMessage = get_ptr(&args);

    return NtRequestPort(PortHandle, LpcMessage);
}

NTSTATUS
WINAPI
wow64_NtImpersonateClientOfPort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE ClientMessage = get_ptr(&args);

    return NtImpersonateClientOfPort(PortHandle, ClientMessage);
}

NTSTATUS
WINAPI
wow64_NtReadRequestData(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE Message = get_ptr(&args);
    ULONG Index = get_ulong(&args);
    PVOID Buffer = get_ptr(&args);
    ULONG BufferLength = get_ulong(&args);
    PULONG ReturnLength = get_ptr(&args);

    return NtReadRequestData(PortHandle, Message, Index, Buffer, BufferLength, ReturnLength);
}

NTSTATUS
WINAPI
wow64_NtWriteRequestData(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);
    PPORT_MESSAGE Message = get_ptr(&args);
    ULONG Index = get_ulong(&args);
    PVOID Buffer = get_ptr(&args);
    ULONG BufferLength = get_ulong(&args);
    PULONG ReturnLength = get_ptr(&args);

    return NtWriteRequestData(PortHandle, Message, Index, Buffer, BufferLength, ReturnLength);
}

NTSTATUS
WINAPI
wow64_NtSetDefaultHardErrorPort(UINT *args)
{
    HANDLE PortHandle = get_handle(&args);

    return NtSetDefaultHardErrorPort(PortHandle);
}

/* Access checks and their audits */

typedef struct _OBJECT_TYPE_LIST32
{
    USHORT Level;
    USHORT Sbz;
    ULONG ObjectType;
} OBJECT_TYPE_LIST32, *POBJECT_TYPE_LIST32;

static
POBJECT_TYPE_LIST
ObjectTypeList32To64(const OBJECT_TYPE_LIST32 *List32, ULONG Count)
{
    POBJECT_TYPE_LIST List;
    ULONG i;

    if (List32 == NULL || Count == 0)
        return NULL;

    /* The count is the caller's: a list this long cannot be a real one */
    if (Count > MAXUSHORT)
        RtlRaiseStatus(STATUS_INVALID_PARAMETER);

    List = Wow64AllocateTemp(Count * sizeof(*List));
    for (i = 0; i < Count; i++)
    {
        List[i].Level = List32[i].Level;
        List[i].Sbz = List32[i].Sbz;
        List[i].ObjectType = ULongToPtr(List32[i].ObjectType);
    }
    return List;
}

static
NTSTATUS
CheckAccessByType(UINT *args, BOOLEAN ResultList)
{
    SECURITY_DESCRIPTOR *SecurityDescriptor32 = get_ptr(&args);
    PSID PrincipalSelfSid = get_ptr(&args);
    HANDLE ClientToken = get_handle(&args);
    ACCESS_MASK DesiredAccess = get_ulong(&args);
    POBJECT_TYPE_LIST32 ObjectTypeList32 = get_ptr(&args);
    ULONG ObjectTypeListLength = get_ulong(&args);
    PGENERIC_MAPPING GenericMapping = get_ptr(&args);
    PPRIVILEGE_SET PrivilegeSet = get_ptr(&args);
    PULONG PrivilegeSetLength = get_ptr(&args);
    PACCESS_MASK GrantedAccess = get_ptr(&args);
    PNTSTATUS AccessStatus = get_ptr(&args);
    SECURITY_DESCRIPTOR SecurityDescriptor;

    return (ResultList ? NtAccessCheckByTypeResultList : NtAccessCheckByType)(
               secdesc_32to64(&SecurityDescriptor, SecurityDescriptor32),
               PrincipalSelfSid,
               ClientToken,
               DesiredAccess,
               ObjectTypeList32To64(ObjectTypeList32, ObjectTypeListLength),
               ObjectTypeListLength,
               GenericMapping,
               PrivilegeSet,
               PrivilegeSetLength,
               GrantedAccess,
               AccessStatus);
}

NTSTATUS
WINAPI
wow64_NtAccessCheckByType(UINT *args)
{
    return CheckAccessByType(args, FALSE);
}

NTSTATUS
WINAPI
wow64_NtAccessCheckByTypeResultList(UINT *args)
{
    return CheckAccessByType(args, TRUE);
}

NTSTATUS
WINAPI
wow64_NtAccessCheckAndAuditAlarm(UINT *args)
{
    UNICODE_STRING32 *SubsystemName32 = get_ptr(&args);
    PVOID HandleId = get_ptr(&args);
    UNICODE_STRING32 *ObjectTypeName32 = get_ptr(&args);
    UNICODE_STRING32 *ObjectName32 = get_ptr(&args);
    SECURITY_DESCRIPTOR *SecurityDescriptor32 = get_ptr(&args);
    ACCESS_MASK DesiredAccess = get_ulong(&args);
    PGENERIC_MAPPING GenericMapping = get_ptr(&args);
    BOOLEAN ObjectCreation = get_ulong(&args);
    PACCESS_MASK GrantedAccess = get_ptr(&args);
    PNTSTATUS AccessStatus = get_ptr(&args);
    PBOOLEAN GenerateOnClose = get_ptr(&args);
    UNICODE_STRING SubsystemName, ObjectTypeName, ObjectName;
    SECURITY_DESCRIPTOR SecurityDescriptor;

    return NtAccessCheckAndAuditAlarm(unicode_str_32to64(&SubsystemName, SubsystemName32),
                                      HandleId,
                                      unicode_str_32to64(&ObjectTypeName, ObjectTypeName32),
                                      unicode_str_32to64(&ObjectName, ObjectName32),
                                      secdesc_32to64(&SecurityDescriptor, SecurityDescriptor32),
                                      DesiredAccess,
                                      GenericMapping,
                                      ObjectCreation,
                                      GrantedAccess,
                                      AccessStatus,
                                      GenerateOnClose);
}

NTSTATUS
WINAPI
wow64_NtOpenObjectAuditAlarm(UINT *args)
{
    UNICODE_STRING32 *SubsystemName32 = get_ptr(&args);
    PVOID HandleId = get_ptr(&args);
    UNICODE_STRING32 *ObjectTypeName32 = get_ptr(&args);
    UNICODE_STRING32 *ObjectName32 = get_ptr(&args);
    SECURITY_DESCRIPTOR *SecurityDescriptor32 = get_ptr(&args);
    HANDLE ClientToken = get_handle(&args);
    ACCESS_MASK DesiredAccess = get_ulong(&args);
    ACCESS_MASK GrantedAccess = get_ulong(&args);
    PPRIVILEGE_SET Privileges = get_ptr(&args);
    BOOLEAN ObjectCreation = get_ulong(&args);
    BOOLEAN AccessGranted = get_ulong(&args);
    PBOOLEAN GenerateOnClose = get_ptr(&args);
    UNICODE_STRING SubsystemName, ObjectTypeName, ObjectName;
    SECURITY_DESCRIPTOR SecurityDescriptor;

    return NtOpenObjectAuditAlarm(unicode_str_32to64(&SubsystemName, SubsystemName32),
                                  HandleId,
                                  unicode_str_32to64(&ObjectTypeName, ObjectTypeName32),
                                  unicode_str_32to64(&ObjectName, ObjectName32),
                                  secdesc_32to64(&SecurityDescriptor, SecurityDescriptor32),
                                  ClientToken,
                                  DesiredAccess,
                                  GrantedAccess,
                                  Privileges,
                                  ObjectCreation,
                                  AccessGranted,
                                  GenerateOnClose);
}

NTSTATUS
WINAPI
wow64_NtPrivilegeObjectAuditAlarm(UINT *args)
{
    UNICODE_STRING32 *SubsystemName32 = get_ptr(&args);
    PVOID HandleId = get_ptr(&args);
    HANDLE ClientToken = get_handle(&args);
    ACCESS_MASK DesiredAccess = get_ulong(&args);
    PPRIVILEGE_SET Privileges = get_ptr(&args);
    BOOLEAN AccessGranted = get_ulong(&args);
    UNICODE_STRING SubsystemName;

    return NtPrivilegeObjectAuditAlarm(unicode_str_32to64(&SubsystemName, SubsystemName32),
                                       HandleId,
                                       ClientToken,
                                       DesiredAccess,
                                       Privileges,
                                       AccessGranted);
}

NTSTATUS
WINAPI
wow64_NtPrivilegedServiceAuditAlarm(UINT *args)
{
    UNICODE_STRING32 *SubsystemName32 = get_ptr(&args);
    UNICODE_STRING32 *ServiceName32 = get_ptr(&args);
    HANDLE ClientToken = get_handle(&args);
    PPRIVILEGE_SET Privileges = get_ptr(&args);
    BOOLEAN AccessGranted = get_ulong(&args);
    UNICODE_STRING SubsystemName, ServiceName;

    return NtPrivilegedServiceAuditAlarm(unicode_str_32to64(&SubsystemName, SubsystemName32),
                                         unicode_str_32to64(&ServiceName, ServiceName32),
                                         ClientToken,
                                         Privileges,
                                         AccessGranted);
}

NTSTATUS
WINAPI
wow64_NtCloseObjectAuditAlarm(UINT *args)
{
    UNICODE_STRING32 *SubsystemName32 = get_ptr(&args);
    PVOID HandleId = get_ptr(&args);
    BOOLEAN GenerateOnClose = get_ulong(&args);
    UNICODE_STRING SubsystemName;

    return NtCloseObjectAuditAlarm(unicode_str_32to64(&SubsystemName, SubsystemName32),
                                   HandleId,
                                   GenerateOnClose);
}

NTSTATUS
WINAPI
wow64_NtDeleteObjectAuditAlarm(UINT *args)
{
    UNICODE_STRING32 *SubsystemName32 = get_ptr(&args);
    PVOID HandleId = get_ptr(&args);
    BOOLEAN GenerateOnClose = get_ulong(&args);
    UNICODE_STRING SubsystemName;

    return NtDeleteObjectAuditAlarm(unicode_str_32to64(&SubsystemName, SubsystemName32),
                                    HandleId,
                                    GenerateOnClose);
}

/* Registry */

typedef struct _KEY_VALUE_ENTRY32
{
    ULONG ValueName;
    ULONG DataLength;
    ULONG DataOffset;
    ULONG Type;
} KEY_VALUE_ENTRY32, *PKEY_VALUE_ENTRY32;

NTSTATUS
WINAPI
wow64_NtQueryMultipleValueKey(UINT *args)
{
    HANDLE KeyHandle = get_handle(&args);
    PKEY_VALUE_ENTRY32 Entries32 = get_ptr(&args);
    ULONG EntryCount = get_ulong(&args);
    PVOID ValueBuffer = get_ptr(&args);
    PULONG BufferLength = get_ptr(&args);
    PULONG RequiredBufferLength = get_ptr(&args);
    PKEY_VALUE_ENTRY Entries;
    PUNICODE_STRING Names;
    NTSTATUS Status;
    ULONG i;

    /* The limit of the native call */
    if (EntryCount > 0x10000)
        return STATUS_INSUFFICIENT_RESOURCES;

    Entries = Wow64AllocateTemp(max(EntryCount, 1) * sizeof(*Entries));
    Names = Wow64AllocateTemp(max(EntryCount, 1) * sizeof(*Names));
    for (i = 0; i < EntryCount; i++)
    {
        Entries[i].ValueName = unicode_str_32to64(&Names[i],
                                                  ULongToPtr(Entries32[i].ValueName));
        Entries[i].DataLength = Entries32[i].DataLength;
        Entries[i].DataOffset = Entries32[i].DataOffset;
        Entries[i].Type = Entries32[i].Type;
    }

    Status = NtQueryMultipleValueKey(KeyHandle,
                                     Entries,
                                     EntryCount,
                                     ValueBuffer,
                                     BufferLength,
                                     RequiredBufferLength);
    if (NT_SUCCESS(Status) || Status == STATUS_BUFFER_OVERFLOW)
    {
        for (i = 0; i < EntryCount; i++)
        {
            Entries32[i].DataLength = Entries[i].DataLength;
            Entries32[i].DataOffset = Entries[i].DataOffset;
            Entries32[i].Type = Entries[i].Type;
        }
    }
    return Status;
}

NTSTATUS
WINAPI
wow64_NtSaveKeyEx(UINT *args)
{
    HANDLE KeyHandle = get_handle(&args);
    HANDLE FileHandle = get_handle(&args);
    ULONG Flags = get_ulong(&args);

    return NtSaveKeyEx(KeyHandle, FileHandle, Flags);
}

NTSTATUS
WINAPI
wow64_NtSaveMergedKeys(UINT *args)
{
    HANDLE HighPrecedenceKeyHandle = get_handle(&args);
    HANDLE LowPrecedenceKeyHandle = get_handle(&args);
    HANDLE FileHandle = get_handle(&args);

    return NtSaveMergedKeys(HighPrecedenceKeyHandle, LowPrecedenceKeyHandle, FileHandle);
}

NTSTATUS
WINAPI
wow64_NtUnloadKey2(UINT *args)
{
    OBJECT_ATTRIBUTES32 *TargetKey32 = get_ptr(&args);
    ULONG Flags = get_ulong(&args);
    struct object_attr64 TargetKey;

    return NtUnloadKey2(objattr_32to64(&TargetKey, TargetKey32), Flags);
}

NTSTATUS
WINAPI
wow64_NtUnloadKeyEx(UINT *args)
{
    OBJECT_ATTRIBUTES32 *TargetKey32 = get_ptr(&args);
    HANDLE Event = get_handle(&args);
    struct object_attr64 TargetKey;

    return NtUnloadKeyEx(objattr_32to64(&TargetKey, TargetKey32), Event);
}

NTSTATUS
WINAPI
wow64_NtQueryOpenSubKeys(UINT *args)
{
    OBJECT_ATTRIBUTES32 *TargetKey32 = get_ptr(&args);
    PULONG HandleCount = get_ptr(&args);
    struct object_attr64 TargetKey;

    return NtQueryOpenSubKeys(objattr_32to64(&TargetKey, TargetKey32), HandleCount);
}

/* Private namespaces. A boundary descriptor holds no pointers. */

#if (NTDDI_VERSION >= 0x06000000)
static
NTSTATUS
CreateOrOpenPrivateNamespace(UINT *args, BOOLEAN Create)
{
    ULONG *NamespaceHandle32 = get_ptr(&args);
    ACCESS_MASK DesiredAccess = get_ulong(&args);
    OBJECT_ATTRIBUTES32 *ObjectAttributes32 = get_ptr(&args);
    POBJECT_BOUNDARY_DESCRIPTOR BoundaryDescriptor = get_ptr(&args);
    struct object_attr64 ObjectAttributes;
    HANDLE NamespaceHandle = NULL;
    NTSTATUS Status;

    *NamespaceHandle32 = 0;
    Status = (Create ? NtCreatePrivateNamespace : NtOpenPrivateNamespace)(
                 &NamespaceHandle,
                 DesiredAccess,
                 objattr_32to64(&ObjectAttributes, ObjectAttributes32),
                 BoundaryDescriptor);
    put_handle(NamespaceHandle32, NamespaceHandle);
    return Status;
}

NTSTATUS
WINAPI
wow64_NtCreatePrivateNamespace(UINT *args)
{
    return CreateOrOpenPrivateNamespace(args, TRUE);
}

NTSTATUS
WINAPI
wow64_NtOpenPrivateNamespace(UINT *args)
{
    return CreateOrOpenPrivateNamespace(args, FALSE);
}

NTSTATUS
WINAPI
wow64_NtDeletePrivateNamespace(UINT *args)
{
    HANDLE NamespaceHandle = get_handle(&args);

    return NtDeletePrivateNamespace(NamespaceHandle);
}
#endif

/* Power, sections, firmware variables, profiling */

NTSTATUS
WINAPI
wow64_NtGetDevicePowerState(UINT *args)
{
    HANDLE Device = get_handle(&args);
    PDEVICE_POWER_STATE PowerState = get_ptr(&args);

    return NtGetDevicePowerState(Device, PowerState);
}

NTSTATUS
WINAPI
wow64_NtIsSystemResumeAutomatic(UINT *args)
{
    UNREFERENCED_PARAMETER(args);
    return NtIsSystemResumeAutomatic();
}

NTSTATUS
WINAPI
wow64_NtRequestWakeupLatency(UINT *args)
{
    LATENCY_TIME Latency = get_ulong(&args);

    return NtRequestWakeupLatency(Latency);
}

NTSTATUS
WINAPI
wow64_NtSetSystemPowerState(UINT *args)
{
    POWER_ACTION SystemAction = get_ulong(&args);
    SYSTEM_POWER_STATE MinSystemState = get_ulong(&args);
    ULONG Flags = get_ulong(&args);

    return NtSetSystemPowerState(SystemAction, MinSystemState, Flags);
}

NTSTATUS
WINAPI
wow64_NtExtendSection(UINT *args)
{
    HANDLE SectionHandle = get_handle(&args);
    PLARGE_INTEGER NewMaximumSize = get_ptr(&args);

    return NtExtendSection(SectionHandle, NewMaximumSize);
}

NTSTATUS
WINAPI
wow64_NtSetSystemEnvironmentValue(UINT *args)
{
    UNICODE_STRING32 *VariableName32 = get_ptr(&args);
    UNICODE_STRING32 *Value32 = get_ptr(&args);
    UNICODE_STRING VariableName, Value;

    return NtSetSystemEnvironmentValue(unicode_str_32to64(&VariableName, VariableName32),
                                       unicode_str_32to64(&Value, Value32));
}

NTSTATUS
WINAPI
wow64_NtSetSystemEnvironmentValueEx(UINT *args)
{
    UNICODE_STRING32 *VariableName32 = get_ptr(&args);
    LPGUID VendorGuid = get_ptr(&args);
    PVOID Value = get_ptr(&args);
    ULONG ValueLength = get_ulong(&args);
    ULONG Attributes = get_ulong(&args);
    UNICODE_STRING VariableName;

    return NtSetSystemEnvironmentValueEx(unicode_str_32to64(&VariableName, VariableName32),
                                         VendorGuid,
                                         Value,
                                         ValueLength,
                                         Attributes);
}

NTSTATUS
WINAPI
wow64_NtQueryIntervalProfile(UINT *args)
{
    KPROFILE_SOURCE ProfileSource = get_ulong(&args);
    PULONG Interval = get_ptr(&args);

    return NtQueryIntervalProfile(ProfileSource, Interval);
}

NTSTATUS
WINAPI
wow64_NtSetUuidSeed(UINT *args)
{
    PUCHAR UuidSeed = get_ptr(&args);

    return NtSetUuidSeed(UuidSeed);
}
