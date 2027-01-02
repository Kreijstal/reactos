
include_directories(include)

#
# subdirectories containing special-purpose drivers
#
add_subdirectory(cng)
add_subdirectory(example)
add_subdirectory(fltmgr)
add_subdirectory(hidparse)
add_subdirectory(kernel32)
add_subdirectory(kmdf)
add_subdirectory(kmt_exit_drv)
add_subdirectory(ks)
add_subdirectory(ndis)
add_subdirectory(netio)
add_subdirectory(ntos_cc)
add_subdirectory(ntos_io)
add_subdirectory(ntos_mm)
add_subdirectory(ntos_po)
add_subdirectory(tcpip)

list(APPEND COMMON_SOURCE
    example/GuardedMemory.c
    rtl/RtlAvlTree.c
    rtl/RtlException.c
    ../apitests/rtl/RtlIntSafe.c
    rtl/RtlMemory.c
    rtl/RtlRegistry.c
    rtl/RtlSplayTree.c
    rtl/RtlStack.c
    rtl/RtlStrSafe.c
    rtl/RtlUnicodeString.c)

if(ARCH STREQUAL "i386")

elseif(ARCH STREQUAL "amd64")
    add_asm_files(kmtest_common_asm ../apitests/rtl/amd64/RtlCaptureContext-asm.s)
    list(APPEND COMMON_SOURCE
        ../apitests/rtl/amd64/RtlCaptureContext.c
        ${kmtest_common_asm}
    )
endif()

#
# kmtest_drv.sys driver
#
list(APPEND KMTEST_DRV_SOURCE
    kmtest_drv/guid.c
    kmtest_drv/kmtest_drv.c
    kmtest_drv/structs.c
    kmtest_drv/testlist.c
    kmtest_drv/vm_detect.c

    afd/AfdEventSelect.c
    example/Example.c
    example/KernelType.c
    hal/HalPerformanceCounter.c
    hal/HalSystemInfo.c
    npfs/NpfsConnect.c
    npfs/NpfsCreate.c
    npfs/NpfsFileInfo.c
    npfs/NpfsHelpers.c
    npfs/NpfsReadWrite.c
    npfs/NpfsVolumeInfo.c
    novp_fsrtl/FsRtlRemoveDotsFromPath.c
    ntos_cm/CmKeyName.c
    ntos_cm/CmNotify.c
    ntos_cm/CmSecurity.c
    ntos_ex/ExAllocatePool2.c
    ntos_ex/ExCallback.c
    ntos_ex/ExDoubleList.c
    ntos_ex/ExExtTimer.c
    ntos_ex/ExFirmwareTable.c
    ntos_ex/ExFastMutex.c
    ntos_ex/ExHardError.c
    ntos_ex/ExInterlocked.c
    ntos_ex/ExPerformanceCounters.c
    ntos_ex/ExPools.c
    ntos_ex/ExPushLock.c
    ntos_ex/ExPushLockStress.c
    ntos_ex/ExResource.c
    ntos_ex/ExSequencedList.c
    ntos_ex/ExSingleList.c
    ntos_ex/ExSListFreed.c
    ntos_ex/ExSpinLockRw.c
    ntos_ex/ExTimer.c
    ntos_ex/ExTimerResolution.c
    ntos_ex/ExUuid.c
    ntos_ex/ExWorkerOnDemand.c
    ntos_ex/RtlRbTree.c
    ntos_fsrtl/FsRtlDissect.c
    ntos_fsrtl/FsRtlExpression.c
    ntos_fsrtl/FsRtlFileLock.c
    ntos_fsrtl/FsRtlLegal.c
    ntos_fsrtl/FsRtlMcb.c
    ntos_fsrtl/FsRtlModWrite.c
    ntos_fsrtl/FsRtlTunnel.c
    ntos_io/FatDamagedVolume.c
    ntos_io/IoCreateFile.c
    ntos_io/IoDeviceInterface.c
    ntos_io/IoDeviceProperty.c
    ntos_io/IoEnumerateDevices.c
    ntos_io/IoMountLoadDriver.c
    ntos_io/NtfsDamagedRecord.c
    ntos_io/NtfsDamagedVolume.c
    ntos_io/IoEvent.c
    ntos_io/IoFilesystem.c
    ntos_io/IoInterrupt.c
    ntos_io/IoScsiTaggedInquiry.c
    ntos_io/IoIrp.c
    ntos_io/IoRemoveQuery.c
    ntos_io/IoResource.c
    ntos_io/IoMdl.c
    ntos_io/IoPciBridgeWindows.c
    ntos_io/IoPciDevicePresent.c
    ntos_io/IoUsbDiskStress.c
    ntos_io/IoVerifyRequired.c
    ntos_io/IoVolume.c
    ntos_io/FatPerf.c
    ntos_io/NtfsAllocation.c
    ntos_io/NtfsTimes.c
    ntos_io/NtfsRename.c
    ntos_io/NtfsDeletedView.c
    ntos_io/NtfsDirIndex.c
    ntos_io/NtfsCompression.c
    ntos_io/NtfsCreateSemantics.c
    ntos_io/NtfsDataPath.c
    ntos_io/NtfsDeletedMapped.c
    ntos_io/NtfsDeleteInUse.c
    ntos_io/NtfsEa.c
    ntos_io/NtfsFsctl.c
    ntos_io/NtfsInfoClasses.c
    ntos_io/NtfsKmt.c
    ntos_io/LazyWrite.c
    ntos_io/NtfsFlushLocked.c
    ntos_io/NtfsFlushOrder.c
    ntos_io/NtfsLocks.c
    ntos_io/NtfsMappedDirty.c
    ntos_io/NtfsModWrite.c
    ntos_io/NtfsPageOutGap.c
    ntos_io/NtfsMountRace.c
    ntos_io/NtfsNotify.c
    ntos_io/NtfsLogFile.c
    ntos_io/NtfsLogReplay.c
    ntos_io/NtfsFormat.c
    ntos_io/NtfsLinks.c
    ntos_io/NtfsObjectId.c
    ntos_io/NtfsQuota.c
    ntos_io/NtfsReparse.c
    ntos_io/NtfsSecurity.c
    ntos_io/NtfsPnp.c
    ntos_io/NtfsShutdown.c
    ntos_io/NtfsSparse.c
    ntos_io/NtfsStreams.c
    ntos_io/NtfsUsn.c
    ntos_io/NtfsVolume.c
    ntos_io/NtfsVolumeFree.c
    ntos_io/UsbAbortPipe.c
    ntos_io/UsbEhciResume.c
    ntos_io/UsbStorageRead.c
    ntos_io/UdfVolume.c
    ntos_kd/KdLoadSymbolsFrozen.c
    ntos_kd/KdSystemDebugControl.c
    ntos_kse/KseDeviceFlags.c
    ntos_ke/KeApc.c
    ntos_ke/KeApcAffinityStress.c
    ntos_ke/KeApcWaitRace.c
    ntos_ke/KeIdleDispatch.c
    ntos_ke/KeIdleStandby.c
    ntos_ke/KeStandbyBusy.c
    ntos_ke/KeDevQueue.c
    ntos_ke/KeDpc.c
    ntos_ke/KeEvent.c
    ntos_ke/KeFloatPointState.c
    ntos_ke/KeFreezeIrql.c
    ntos_ke/KeGuardedMutex.c
    ntos_ke/KeIpi.c
    ntos_ke/KeFlushDpcsAffinity.c
    ntos_ke/KeFlushRunningDpc.c
    ntos_ke/KeInterruptAffinity.c
    ntos_ke/KeNmi.c
    ntos_ke/KeIrql.c
    ntos_ke/KeMutex.c
    ntos_ke/KePriorityRace.c
    ntos_ke/KeProcessor.c
    ntos_ke/KeProcessorGroup.c
    ntos_ke/KeProcessorSwitch.c
    ntos_ke/KeRunTime.c
    ntos_ke/KeSpinLock.c
    ntos_ke/KeStallExecution.c
    ntos_ke/KeSystemAffinityCallers.c
    ntos_ke/KeTimer.c
    ntos_ke/KeTimerTableStress.c
    ntos_ke/KeUnexpectedInterrupt.c
    ntos_mm/MmForceSectionClosed.c
    ntos_mm/MmCygwinSectionStress.c
    ntos_mm/MmFaultHighIrql.c
    ntos_mm/MmFaultPreempt.c
    ntos_mm/MmCommitCharge.c
    ntos_mm/MmMdl.c
    ntos_mm/MmPageFileError.c
    ntos_mm/MmPageOutLocked.c
    ntos_mm/MmPagedPool.c
    ntos_mm/MmReservedMapping.c
    ntos_mm/MmSection.c
    ntos_mm/MmSystemViewUnmap.c
    ntos_mm/MmVadLock.c
    ntos_mm/ZwAllocateVirtualMemory.c
    ntos_mm/ZwCreateSection.c
    ntos_mm/ZwMapViewOfSection.c
    ntos_ob/ObHandle.c
    ntos_ob/ObQuery.c
    ntos_ob/ObReference.c
    ntos_ob/ObSecurity.c
    ntos_ob/ObSymbolicLink.c
    ntos_ob/ObType.cpp
    ntos_ob/ObTypes.cpp
    ntos_ob/ObWait.c
    ntos_po/PoFx.c
    ntos_po/PoFxCallbacks.c
    ntos_po/PoPowerSettingCallback.c
    ntos_po/PoSetPowerState.c
    ntos_po/PoShutdownReset.c
    ntos_po/PoShutdownResetUsb.c
    ntos_po/PoSysButtonEvent.c
    ntos_ps/PsNotify.c
    ntos_ps/PsPico.c
    ntos_ps/PsProcessQuantum.c
    ntos_ps/PsQuota.c
    ntos_ps/PsSystemAffinity.c
    ntos_se/SeHelpers.c
    ntos_se/SeInheritance.c
    ntos_se/SeLogonSession.c
    ntos_se/SeQueryInfoToken.c
    ntos_se/SeTokenFiltering.c
    ntos_wmi/EtwProvider.c
    rtl/RtlIsValidOemCharacter.c
    rtl/RtlRangeList.c
    win32ss/CddDisplay.c
    win32ss/InbvOwnership.c
    win32ss/VideoPortFilterRequirements.c
    ${COMMON_SOURCE}

    kmtest_drv/kmtest_drv.rc)

if(ARCH STREQUAL "arm64")
    list(REMOVE_ITEM KMTEST_DRV_SOURCE ntos_ex/ExSequencedList.c)
endif()

if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
    add_asm_files(KMTEST_DRV_ASM
        kmtest_drv/vm_detect.S)
    list(APPEND KMTEST_DRV_SOURCE
        ${KMTEST_DRV_ASM}
        hal/HalPortIo.c
        hal/HalPowerDown.c
        hal/HalRealTimeClock.c
        hal/HalAdapterChannel.c
        hal/HalAcpiInterrupts.c
        hal/HalInterruptRouting.c
        hal/HalKdPciData.c
        hal/HalPciExtendedConfig.c
        hal/HalScatterGather.c
        hal/HalScatterGatherChain.c
        hal/HalScatterGatherLong.c)
endif()

if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64" OR ARCH STREQUAL "arm64")
    list(APPEND KMTEST_DRV_SOURCE hal/HalScatterGatherReuse.c)
endif()

if(ARCH STREQUAL "i386")
    # The win32k x86 FLOATOBJ emulation, linked in to be tested directly
    add_asm_files(KMTEST_DRV_FLOATOBJ_ASM
        ${REACTOS_SOURCE_DIR}/win32ss/gdi/eng/i386/floatobj.S
        win32ss/i386/EngFloatObjCall.S)
    list(APPEND KMTEST_DRV_SOURCE
        ${KMTEST_DRV_FLOATOBJ_ASM}
        win32ss/EngFloatObj.c)
endif()

add_library(kmtest_drv MODULE ${KMTEST_DRV_SOURCE})
set_module_type(kmtest_drv kernelmodedriver)
target_link_libraries(kmtest_drv kmtest_printf chkstk memcmp ntoskrnl_vista ${PSEH_LIB})
add_importlibs(kmtest_drv ntoskrnl hal)
add_dependencies(kmtest_drv bugcodes xdk)
target_compile_definitions(kmtest_drv PRIVATE KMT_KERNEL_MODE NTDDI_VERSION=${REACTOS_TARGET_NTDDI})
#add_pch(kmtest_drv include/kmt_test.h)
add_rostests_file(TARGET kmtest_drv)
add_cd_file(TARGET kmtest_drv DESTINATION reactos/system32/drivers FOR kmtestcd)
add_cd_file(TARGET kmt_exit_drv DESTINATION reactos/system32/drivers FOR kmtestcd)

add_library(kmtest_printf
    kmtest_drv/printf_stubs.c
    ${REACTOS_SOURCE_DIR}/sdk/lib/crt/string/strnlen.c
    ${REACTOS_SOURCE_DIR}/sdk/lib/crt/string/wcsnlen.c
    ${REACTOS_SOURCE_DIR}/sdk/lib/crt/printf/streamout.c)
target_compile_definitions(kmtest_printf PRIVATE _LIBCNT_ _USER32_WSPRINTF wctomb=KmtWcToMb)
target_include_directories(kmtest_printf PRIVATE ${REACTOS_SOURCE_DIR}/sdk/lib/crt/include)

#
# kmtest.exe loader application
#

list(APPEND KMTEST_SOURCE
    kmtest/filter.c
    kmtest/fltsupport.c
    kmtest/kmtest.c
    kmtest/service.c
    kmtest/support.c
    kmtest/testlist.c

    cng/Cng_user.c
    example/Example_user.c

    fltmgr/fltmgr_load/fltmgr_user.c
    fltmgr/fltmgr_register/fltmgr_reg_user.c

    hidparse/HidP_user.c
    kernel32/FileAttributes_user.c
    kernel32/FindFile_user.c
    kernel32/SystemDllLayout_user.c
    ks/Ks_user.c
    ks/KsRequest_user.c
    rtl/RtlCriticalSection_user.c
    kmdf/Kmdf133_user.c
    kmdf/KmdfIdle_user.c
    kmdf/KmdfNetCx_user.c
    kmdf/KmdfRemove_user.c
    kmdf/KmdfUcx_user.c
    ndis/Ndis5Loop_user.c
    ndis/Ndis6Reset_user.c
    ndis/NdisDevice_user.c
    ndis/NdisUio_user.c
    netio/NetioWsk_user.c
    ntos_ex/ExTimerResolution_user.c
    ntos_cc/CcCopyRead_user.c
    ntos_cc/CcCopyWrite_user.c
    ntos_cc/CcFastWriteRace_user.c
    ntos_cc/CcFlushPinned_user.c
    ntos_cc/CcLazyWriteRace_user.c
    ntos_cc/CcLazyWriteRefuse_user.c
    ntos_cc/CcMapData_user.c
    ntos_cc/CcPinMappedData_user.c
    ntos_cc/CcPinnedDirty_user.c
    ntos_cc/CcPinRead_user.c
    ntos_cc/CcSetFileSizes_user.c
    ntos_cc/CcPurgeSparse_user.c
    ntos_cc/CcTrimPinned_user.c
    ntos_io/FatFormatLabel_user.c
    ntos_io/FatMirrorWindows_user.c
    ntos_io/IoCreateFile_user.c
    ntos_io/IoDeviceFailedAdd_user.c
    ntos_io/IoDeviceObject_user.c
    ntos_io/IoDeviceRestart_user.c
    ntos_io/IoPciBridgeWindows_user.c
    ntos_io/IoReadWrite_user.c
    ntos_io/IoRemovedChild_user.c
    ntos_io/IoRemoveQuery_user.c
    ntos_io/IoSecurity_user.c
    ntos_io/NtfsDirIndex_user.c
    ntos_io/NtfsFeatures_user.c
    ntos_io/NtfsFormat_user.c
    ntos_io/NtfsPagingFile_user.c
    ntos_io/NtfsChkdsk_user.c
    ntos_kd/NtSystemDebugControl.c
    ntos_mm/MmMapLockedPagesSpecifyCache_user.c
    ntos_mm/MmImportSearch_user.c
    ntos_mm/MmLockedExit_user.c
    ntos_mm/MmPageoutSysView_user.c
    ntos_mm/MmDeleteSection_user.c
    ntos_mm/MmPageOutSection_user.c
    ntos_mm/MmProcessChurnStress_user.c
    ntos_mm/NtCreateSection_user.c
    ntos_po/PoBattery_user.c
    ntos_po/PoIdle_user.c
    ntos_po/PoIrp_user.c
    ntos_po/PoShutdownPnp_user.c
    tcpip/TcpIp_user.c
    ${COMMON_SOURCE}

    kmtest/kmtest.rc)

add_executable(kmtest ${KMTEST_SOURCE})
set_module_type(kmtest win32cui)
target_link_libraries(kmtest ${PSEH_LIB})
add_importlibs(kmtest fltlib advapi32 setupapi ws2_32 iphlpapi psapi msvcrt kernel32 ntdll)
target_compile_definitions(kmtest PRIVATE KMT_USER_MODE NTDDI_VERSION=${REACTOS_TARGET_NTDDI})
target_include_directories(kmtest PRIVATE ${REACTOS_SOURCE_DIR}/sdk/include/reactos/drivers/ndisuio)
#add_pch(kmtest include/kmt_test.h)
add_rostests_file(TARGET kmtest)

#
# Group targets
#
add_custom_target(kmtest_drivers)
add_dependencies(kmtest_drivers
    kmtest_drv
    cng_drv
    kmt_exit_drv
    netiowsk_drv
    example_drv
    hidp_drv
    ks_drv
    iocreatefile_drv
    iodeviceobject_drv
    iohelper_drv
    ioreadwrite_drv
    iosecurity_drv
    kernel32_drv
    kmdf133_drv
    kmdfidle_drv
    kmdfremove_drv
    kmdfcx_drv
    kmdfucx_drv
    netcxloop20_drv
    netcxloop21_drv
    netcxtun21_drv
    netcxproto_drv
    mmmaplockedpagesspecifycache_drv
    mmimportsearch_drv
    mmimportlib
    mmlockedexit_drv
    mmpageoutsysview_drv
    ntcreatesection_drv
    poidle_drv
    poirp_drv
    tcpip_drv
    cccopyread_drv
    ccmapdata_drv
    ccpinneddirty_drv
    cclazywriterefuse_drv)

add_custom_target(kmtest_all)
add_dependencies(kmtest_all kmtest_drivers kmtest)
