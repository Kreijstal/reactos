
#define STANDALONE
#include <apitest.h>

extern void func_ActCtxWithXmlNamespaces(void);
extern void func_AppendRace(void);
extern void func_AppContainerPath(void);
extern void func_CdRomMedia(void);
extern void func_CommitTwice(void);
extern void func_ConditionVariable(void);
extern void func_ConsoleCP(void);
extern void func_ConsoleFont(void);
extern void func_CopyOnWriteProtect(void);
extern void func_ConsoleCtrlHandler(void);
#if DLL_EXPORT_VERSION >= 0x0A00
extern void func_PseudoConsole(void);
#endif
extern void func_CreateProcess(void);
extern void func_CreateProcessDos(void);
extern void func_BindIoCompletionCallback(void);
extern void func_CallbackException(void);
extern void func_ChildProcess(void);
extern void func_CreateProcessWow64(void);
extern void func_CreateRemoteThreadEx(void);
extern void func_DebugActiveProcessStop(void);
extern void func_DebugFreeze(void);
extern void func_DebugLoadDll(void);
extern void func_DebugSetContext(void);
extern void func_DefaultActCtx(void);
extern void func_DeleteReparsePoint(void);
extern void func_DeviceIoControl(void);
extern void func_DiskFlush(void);
extern void func_DiskLargeTransfer(void);
extern void func_DnsHostnameToComputerName(void);
extern void func_DynamicTimeZone(void);
extern void func_dosdev(void);
extern void func_EnumSystemCodePages(void);
extern void func_ExceptionFpuState(void);
extern void func_ExecuteCopyView(void);
extern void func_Ext2Control(void);
extern void func_FiberActCtx(void);
extern void func_FileInUse(void);
extern void func_EndedProcessMemory(void);
extern void func_FindActCtxSectionStringW(void);
extern void func_DeleteWhileEnum(void);
extern void func_DepPolicy(void);
extern void func_FileNameInfo(void);
extern void func_FindFiles(void);
extern void func_FindNextFile(void);
extern void func_FLS(void);
extern void func_FlushDisk(void);
extern void func_FormatMessage(void);
extern void func_FullMemory(void);
extern void func_GetComputerNameEx(void);
extern void func_GetCPInfo(void);
extern void func_GetCurrentDirectory(void);
extern void func_GetDriveType(void);
extern void func_GetEnvironmentVariable(void);
extern void func_GetFileSize(void);
extern void func_GetFinalPathNameByHandle(void);
extern void func_GetLocaleInfo(void);
extern void func_GetModuleFileName(void);
extern void func_GetOverlappedResultEx(void);
extern void func_HandleFlags(void);
extern void func_HeapLowMemory(void);
extern void func_GetSystemWow64Directory(void);
extern void func_GetVolumeInformation(void);
extern void func_HardLinkData(void);
extern void func_HeapValidate(void);
extern void func_HighestAddress(void);
extern void func_TlsFree(void);
extern void func_ILOnlyImage(void);
extern void func_InitOnce(void);
extern void func_interlck(void);
extern void func_IsDBCSLeadByteEx(void);
extern void func_JapaneseCalendar(void);
extern void func_JobObject(void);
extern void func_JobSelfTerminate(void);
extern void func_LargeDisk(void);
extern void func_LCMapString(void);
extern void func_LoadLibraryExW(void);
extern void func_LocaleNameToLCID(void);
extern void func_lstrcpynW(void);
extern void func_lstrlen(void);
extern void func_MailslotClose(void);
extern void func_MailslotRead(void);
extern void func_MappedMemoryType(void);
extern void func_MoveFileClusters(void);
extern void func_MultiByteToWideChar(void);
extern void func_NewThreadContext(void);
extern void func_ObjectLabel(void);
extern void func_PagerIdle(void);
extern void func_PassThrough(void);
extern void func_CrashHelperPipe(void);
extern void func_Pipes(void);
extern void func_PrivateNamespace(void);
extern void func_Oplock(void);
extern void func_PrivMoveFileIdentityW(void);
extern void func_ProtectPagedOut(void);
extern void func_ProtectThreads(void);
extern void func_QueryPerformanceCounter(void);
extern void func_QueueUserAPC(void);
extern void func_RamDisk(void);
extern void func_ReadPastEnd(void);
extern void func_ReplaceFile(void);
extern void func_ReplaceLink(void);
extern void func_RetrievalPointers(void);
extern void func_ScsiAdapter(void);
extern void func_ScsiConcurrentInquiry(void);
extern void func_SegmentGs(void);
extern void func_RenameShortName(void);
extern void func_SerialPort(void);
extern void func_SetComputerNameExW(void);
extern void func_SetConsoleWindowInfo(void);
extern void func_SetCurrentDirectory(void);
extern void func_SetUnhandledExceptionFilter(void);
extern void func_ShareAccess(void);
extern void func_SRWLock(void);
extern void func_SuspendThread(void);
extern void func_SystemFirmware(void);
extern void func_TerminateProcess(void);
extern void func_ThreadProcessor(void);
extern void func_SyscallStackSegment(void);
extern void func_ThreadStackFree(void);
extern void func_ThreadStackUse(void);
extern void func_ThreadTeb(void);
extern void func_ThreadpoolCallback(void);
extern void func_Toolhelp(void);
extern void func_TrapExitApc(void);
extern void func_FileRecordRace(void);
extern void func_JunctionRename(void);
extern void func_ReadFile(void);
extern void func_SetSearchPathMode(void);
extern void func_TimeSlice(void);
extern void func_TunnelCache(void);
extern void func_UEFIFirmware(void);
extern void func_UsbConcurrentDevices(void);
extern void func_UsbDiskDescriptor(void);
extern void func_UsbDiskQueue(void);
extern void func_UsbDiskRemoval(void);
extern void func_UsbDiskVerify(void);
extern void func_VirtualAlloc2(void);
extern void func_VirtualFreeHoles(void);
extern void func_ViewProtection(void);
extern void func_VirtualUnlock(void);
extern void func_WideCharToMultiByte(void);
extern void func_WriteFiles(void);
extern void func_WriteFromView(void);
extern void func_Wow64Services(void);
extern void func_WriteFile(void);
extern void func_XState(void);

const struct test winetest_testlist[] =
{
    { "ActCtxWithXmlNamespaces",     func_ActCtxWithXmlNamespaces },
    { "AppendRace",                  func_AppendRace },
    { "AppContainerPath",            func_AppContainerPath },
    { "CdRomMedia",                  func_CdRomMedia },
    { "CommitTwice",                 func_CommitTwice },
    { "ConditionVariable",           func_ConditionVariable },
    { "ConsoleCP",                   func_ConsoleCP },
    { "ConsoleFont",                  func_ConsoleFont },
    { "CopyOnWriteProtect", func_CopyOnWriteProtect },
    { "ConsoleCtrlHandler",          func_ConsoleCtrlHandler },
#if DLL_EXPORT_VERSION >= 0x0A00
    { "PseudoConsole",               func_PseudoConsole },
#endif
    { "CreateProcess",               func_CreateProcess },
    { "CreateProcessDos",            func_CreateProcessDos },
    { "BindIoCompletionCallback",    func_BindIoCompletionCallback },
    { "CallbackException",           func_CallbackException },
    { "ChildProcess",                func_ChildProcess },
    { "CreateProcessWow64",          func_CreateProcessWow64 },
    { "CreateRemoteThreadEx",        func_CreateRemoteThreadEx },
    { "DebugActiveProcessStop",      func_DebugActiveProcessStop },
    { "DebugFreeze",                 func_DebugFreeze },
    { "DebugLoadDll",                func_DebugLoadDll },
    { "DebugSetContext",             func_DebugSetContext },
    { "DefaultActCtx",               func_DefaultActCtx },
    { "DeleteReparsePoint",          func_DeleteReparsePoint },
    { "DeviceIoControl",             func_DeviceIoControl },
    { "DiskFlush",                   func_DiskFlush },
    { "DiskLargeTransfer",           func_DiskLargeTransfer },
    { "DnsHostnameToComputerName",   func_DnsHostnameToComputerName },
    { "DynamicTimeZone",             func_DynamicTimeZone },
    { "dosdev",                      func_dosdev },
    { "EnumSystemCodePages",         func_EnumSystemCodePages },
    { "ExceptionFpuState",           func_ExceptionFpuState },
    { "ExecuteCopyView", func_ExecuteCopyView },
    { "Ext2Control",                 func_Ext2Control },
    { "FiberActCtx",                 func_FiberActCtx },
    { "FileInUse",                   func_FileInUse },
    { "EndedProcessMemory",          func_EndedProcessMemory },
    { "FindActCtxSectionStringW",    func_FindActCtxSectionStringW },
    { "DeleteWhileEnum",             func_DeleteWhileEnum },
    { "DepPolicy", func_DepPolicy },
    { "FileNameInfo",                func_FileNameInfo },
    { "FindFiles",                   func_FindFiles },
    { "FindNextFile",                func_FindNextFile },
    { "FLS",                         func_FLS },
    { "FlushDisk",                   func_FlushDisk },
    { "FormatMessage",               func_FormatMessage },
    { "FullMemory",                  func_FullMemory },
    { "GetComputerNameEx",           func_GetComputerNameEx },
    { "GetCPInfo",                   func_GetCPInfo },
    { "GetCurrentDirectory",         func_GetCurrentDirectory },
    { "GetDriveType",                func_GetDriveType },
    { "GetEnvironmentVariable",      func_GetEnvironmentVariable },
    { "GetFileSize",                 func_GetFileSize },
    { "GetFinalPathNameByHandle",    func_GetFinalPathNameByHandle },
    { "GetLocaleInfo",               func_GetLocaleInfo },
    { "GetModuleFileName",           func_GetModuleFileName },
    { "GetOverlappedResultEx",       func_GetOverlappedResultEx },
    { "HandleFlags",                 func_HandleFlags },
    { "HeapLowMemory",               func_HeapLowMemory },
    { "GetSystemWow64Directory",     func_GetSystemWow64Directory },
    { "GetVolumeInformation",        func_GetVolumeInformation },
    { "HardLinkData",                func_HardLinkData },
    { "HeapValidate",                func_HeapValidate },
    { "HighestAddress",              func_HighestAddress },
    { "TlsFree",                     func_TlsFree },
    { "ILOnlyImage",                 func_ILOnlyImage },
    { "InitOnce",                    func_InitOnce },
    { "interlck",                    func_interlck },
    { "IsDBCSLeadByteEx",            func_IsDBCSLeadByteEx },
    { "JapaneseCalendar",            func_JapaneseCalendar },
    { "JobObject",                   func_JobObject },
    { "JobSelfTerminate",            func_JobSelfTerminate },
    { "LargeDisk",                   func_LargeDisk },
    { "LCMapString",                 func_LCMapString },
    { "LoadLibraryExW",              func_LoadLibraryExW },
    { "LocaleNameToLCID",            func_LocaleNameToLCID },
    { "lstrcpynW",                   func_lstrcpynW },
    { "lstrlen",                     func_lstrlen },
    { "MailslotClose",               func_MailslotClose },
    { "MailslotRead",                func_MailslotRead },
    { "MappedMemoryType", func_MappedMemoryType },
    { "MoveFileClusters",            func_MoveFileClusters },
    { "MultiByteToWideChar",         func_MultiByteToWideChar },
    { "NewThreadContext",            func_NewThreadContext },
    { "ObjectLabel",                 func_ObjectLabel },
    { "PagerIdle",                   func_PagerIdle },
    { "PassThrough",                 func_PassThrough },
    { "CrashHelperPipe",             func_CrashHelperPipe },
    { "Pipes",                       func_Pipes },
    { "PrivateNamespace",            func_PrivateNamespace },
    { "Oplock",                      func_Oplock },
    { "PrivMoveFileIdentityW",       func_PrivMoveFileIdentityW },
    { "ProtectPagedOut",             func_ProtectPagedOut },
    { "ProtectThreads",              func_ProtectThreads },
    { "QueryPerformanceCounter",     func_QueryPerformanceCounter },
    { "QueueUserAPC",                func_QueueUserAPC },
    { "RamDisk",                     func_RamDisk },
    { "ReadPastEnd",           func_ReadPastEnd },
    { "ReplaceFile",           func_ReplaceFile },
    { "ReplaceLink",           func_ReplaceLink },
    { "RetrievalPointers",           func_RetrievalPointers },
    { "ScsiAdapter",                 func_ScsiAdapter },
    { "ScsiConcurrentInquiry",       func_ScsiConcurrentInquiry },
    { "SegmentGs",                   func_SegmentGs },
    { "RenameShortName",             func_RenameShortName },
    { "SerialPort",                  func_SerialPort },
    { "SetComputerNameExW",          func_SetComputerNameExW },
    { "SetConsoleWindowInfo",        func_SetConsoleWindowInfo },
    { "SetCurrentDirectory",         func_SetCurrentDirectory },
    { "SetUnhandledExceptionFilter", func_SetUnhandledExceptionFilter },
    { "ShareAccess",                 func_ShareAccess },
    { "SRWLock",                     func_SRWLock },
    { "SuspendThread",               func_SuspendThread },
    { "SystemFirmware",              func_SystemFirmware },
    { "TerminateProcess",            func_TerminateProcess },
    { "ThreadProcessor",             func_ThreadProcessor },
    { "SyscallStackSegment", func_SyscallStackSegment },
    { "ThreadStackFree",             func_ThreadStackFree },
    { "ThreadStackUse",              func_ThreadStackUse },
    { "ThreadTeb",                   func_ThreadTeb },
    { "ThreadpoolCallback",          func_ThreadpoolCallback },
    { "Toolhelp",                    func_Toolhelp },
    { "TrapExitApc",                 func_TrapExitApc },
    { "FileRecordRace",              func_FileRecordRace },
    { "JunctionRename",              func_JunctionRename },
    { "ReadFile",                      func_ReadFile },
    { "SetSearchPathMode",             func_SetSearchPathMode },
    { "TimeSlice",                   func_TimeSlice },
    { "TunnelCache",                 func_TunnelCache },
    { "UEFIFirmware",                func_UEFIFirmware },
    { "UsbConcurrentDevices",        func_UsbConcurrentDevices },
    { "UsbDiskDescriptor",           func_UsbDiskDescriptor },
    { "UsbDiskQueue",                func_UsbDiskQueue },
    { "UsbDiskRemoval",              func_UsbDiskRemoval },
    { "UsbDiskVerify",               func_UsbDiskVerify },
    { "VirtualAlloc2",               func_VirtualAlloc2 },
    { "VirtualFreeHoles",            func_VirtualFreeHoles },
    { "ViewProtection",               func_ViewProtection },
    { "VirtualUnlock",               func_VirtualUnlock },
    { "WideCharToMultiByte",         func_WideCharToMultiByte },
    { "WriteFiles",                  func_WriteFiles },
    { "WriteFromView",               func_WriteFromView },
    { "Wow64Services",               func_Wow64Services },
    { "WriteFile",                     func_WriteFile },
    { "XState",                      func_XState },
    { 0, 0 }
};
