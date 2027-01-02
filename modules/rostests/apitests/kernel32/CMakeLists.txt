
add_subdirectory(redirptest)

add_message_headers(ANSI FormatMessage.mc)

list(APPEND SOURCE
    ConditionVariable.c
    ConsoleCP.c
    ConsoleFont.c
    CopyOnWriteProtect.c
    ConsoleCtrlHandler.c
    CreateProcess.c
    CreateProcessDos.c
    BindIoCompletionCallback.c
    CallbackException.c
    ChildProcess.c
    CreateProcessWow64.c
    CreateRemoteThreadEx.c
    AppContainerPath.c
    AppendRace.c
    CdRomMedia.c
    CommitTwice.c
    DebugActiveProcessStop.c
    DebugFreeze.c
    DebugLoadDll.c
    DebugSetContext.c
    DefaultActCtx.c
    DepPolicy.c
    DeleteReparsePoint.c
    DeviceIoControl.c
    DiskFlush.c
    DiskLargeTransfer.c
    DnsHostnameToComputerName.c
    DynamicTimeZone.c
    dosdev.c
    EnumSystemCodePages.c
    ExceptionFpuState.c
    ExecuteCopyView.c
    Ext2Control.c
    FiberActCtx.c
    FileInUse.c
    EndedProcessMemory.c
    FindActCtxSectionStringW.c
    DeleteWhileEnum.c
    FileNameInfo.c
    FindFiles.c
    FindNextFile.c
    FLS.c
    FlushDisk.c
    FormatMessage.c
    FullMemory.c
    GetComputerNameEx.c
    GetCPInfo.c
    GetCurrentDirectory.c
    GetDriveType.c
    GetEnvironmentVariable.c
    GetFileSize.c
    GetFinalPathNameByHandle.c
    GetLocaleInfo.c
    GetModuleFileName.c
    GetOverlappedResultEx.c
    HandleFlags.c
    HeapLowMemory.c
    GetSystemWow64Directory.c
    GetVolumeInformation.c
    HardLinkData.c
    HighestAddress.c
    HeapValidate.c
    ILOnlyImage.c
    InitOnce.c
    interlck.c
    IsDBCSLeadByteEx.c
    JapaneseCalendar.c
    JobObject.c
    JobSelfTerminate.c
    LargeDisk.c
    LCMapString.c
    LoadLibraryExW.c
    LocaleNameToLCID.c
    lstrcpynW.c
    lstrlen.c
    Mailslot.c
    MailslotClose.c
    MappedMemoryType.c
    MoveFileClusters.c
    MultiByteToWideChar.c
    NewThreadContext.c
    ObjectLabel.c
    Oplock.c
    PagerIdle.c
    PassThrough.c
    CrashHelperPipe.c
    Pipes.c
    PrivateNamespace.c
    PrivMoveFileIdentityW.c
    ProtectPagedOut.c
    ProtectThreads.c
    QueryPerformanceCounter.c
    QueueUserAPC.c
    RamDisk.c
    ReadPastEnd.c
    ReplaceFile.c
    ReplaceLink.c
    RetrievalPointers.c
    ReadFile.c
    RenameShortName.c
    ScsiAdapter.c
    ScsiConcurrentInquiry.c
    SegmentGs.c
    SerialPort.c
    SetComputerNameExW.c
    SetConsoleWindowInfo.c
    SetCurrentDirectory.c
    SetSearchPathMode.c
    SetUnhandledExceptionFilter.c
    ShareAccess.c
    SRWLock.c
    SuspendThread.c
    SystemFirmware.c
    TerminateProcess.c
    ThreadProcessor.c
    SyscallStackSegment.c
    ThreadStackFree.c
    ThreadStackUse.c
    ThreadTeb.c
    ThreadpoolCallback.c
    Toolhelp.c
    TrapExitApc.c
    FileRecordRace.c
    JunctionRename.c
    TimeSlice.c
    TunnelCache.c
    UEFIFirmware.c
    UsbConcurrentDevices.c
    UsbDiskDescriptor.c
    UsbDiskQueue.c
    UsbDiskRemoval.c
    UsbDiskVerify.c
    VirtualAlloc2.c
    VirtualFreeHoles.c
    ViewProtection.c
    VirtualUnlock.c
    WideCharToMultiByte.c
    Wow64Services.c
    WriteFile.c
    WriteFiles.c
    WriteFromView.c
    XState.c
)

if(DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    list(APPEND SOURCE PseudoConsole.c)
endif()

list(APPEND PCH_SKIP_SOURCE
    TlsFree.c
    testlist.c)

add_executable(kernel32_apitest
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    kernel32_apitest.rc)

target_link_libraries(kernel32_apitest wine ${PSEH_LIB})
set_module_type(kernel32_apitest win32cui)
add_delay_importlibs(kernel32_apitest advapi32 shlwapi user32)
add_importlibs(kernel32_apitest netapi32 msvcrt kernel32 ntdll)
add_dependencies(kernel32_apitest FormatMessage)
add_pch(kernel32_apitest precomp.h "${PCH_SKIP_SOURCE}")
add_rostests_file(TARGET kernel32_apitest)

list(APPEND MANIFEST_FILES
    classtest.manifest
    classtest2.manifest
    comctl32dep.manifest
    dep1.manifest
    deptest.manifest
    xmlns.manifest)

foreach(item ${MANIFEST_FILES})
    add_rostests_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/${item}")
endforeach(item)
