/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Kernel-Mode Test Suite kernel-mode test list
 */

#include <kmt_test.h>

KMT_TESTFUNC Test_AfdEventSelect;
KMT_TESTFUNC Test_CddDisplay;
KMT_TESTFUNC Test_InbvOwnership;
KMT_TESTFUNC Test_CmKeyName;
KMT_TESTFUNC Test_CmNotify;
KMT_TESTFUNC Test_CmSecurity;
#if defined(_M_IX86)
KMT_TESTFUNC Test_EngFloatObj;
#endif
KMT_TESTFUNC Test_EtwProvider;
KMT_TESTFUNC Test_Example;
KMT_TESTFUNC Test_ExAllocatePool2;
KMT_TESTFUNC Test_ExCallback;
KMT_TESTFUNC Test_ExDoubleList;
KMT_TESTFUNC Test_ExFastMutex;
KMT_TESTFUNC Test_ExHardError;
KMT_TESTFUNC Test_ExHardErrorInteractive;
KMT_TESTFUNC Test_ExInterlocked;
KMT_TESTFUNC Test_ExPerformanceCounters;
KMT_TESTFUNC Test_ExPools;
KMT_TESTFUNC Test_ExPushLock;
KMT_TESTFUNC Test_ExPushLockStress;
KMT_TESTFUNC Test_ExResource;
#if !defined(_M_ARM64)
KMT_TESTFUNC Test_ExSequencedList;
#endif
KMT_TESTFUNC Test_ExSingleList;
KMT_TESTFUNC Test_ExSListFreed;
KMT_TESTFUNC Test_ExSpinLockRw;
KMT_TESTFUNC Test_ExTimer;
KMT_TESTFUNC Test_ExTimerResolution;
KMT_TESTFUNC Test_ExTimerResolutionRelease;
KMT_TESTFUNC Test_ExTimerResolutionRequest;
KMT_TESTFUNC Test_ExUuid;
KMT_TESTFUNC Test_ExWorkerOnDemand;
KMT_TESTFUNC Test_ExExtTimer;
KMT_TESTFUNC Test_ExFirmwareTable;
KMT_TESTFUNC Test_RtlRbTree;
KMT_TESTFUNC Test_FatDamagedVolume;
KMT_TESTFUNC Test_FsRtlDissect;
KMT_TESTFUNC Test_FsRtlExpression;
KMT_TESTFUNC Test_FsRtlFileLock;
KMT_TESTFUNC Test_FsRtlLegal;
KMT_TESTFUNC Test_FsRtlMcb;
KMT_TESTFUNC Test_FsRtlModWrite;
KMT_TESTFUNC Test_FsRtlRemoveDotsFromPath;
KMT_TESTFUNC Test_FsRtlTunnel;
KMT_TESTFUNC Test_FatPerf;
KMT_TESTFUNC Test_HalPerformanceCounter;
#if defined(_M_IX86) || defined(_M_AMD64) || defined(_M_ARM64)
KMT_TESTFUNC Test_HalScatterGatherReuse;
#endif
#if defined(_M_IX86) || defined(_M_AMD64)
KMT_TESTFUNC Test_HalPortIo;
KMT_TESTFUNC Test_HalPowerDown;
KMT_TESTFUNC Test_HalRealTimeClock;
KMT_TESTFUNC Test_HalAdapterChannel;
KMT_TESTFUNC Test_HalAcpiInterrupts;
KMT_TESTFUNC Test_HalInterruptRouting;
KMT_TESTFUNC Test_HalKdPciData;
KMT_TESTFUNC Test_HalPciExtendedConfig;
KMT_TESTFUNC Test_HalScatterGather;
KMT_TESTFUNC Test_HalScatterGatherChain;
KMT_TESTFUNC Test_HalScatterGatherLong;
#endif
KMT_TESTFUNC Test_HalSystemInfo;
KMT_TESTFUNC Test_IoCreateFile;
KMT_TESTFUNC Test_IoDeviceInterface;
KMT_TESTFUNC Test_IoDeviceProperty;
KMT_TESTFUNC Test_IoEnumerateDevices;
KMT_TESTFUNC Test_IoMountLoadDriver;
KMT_TESTFUNC Test_NtfsAttributeList;
KMT_TESTFUNC Test_NtfsDamagedIndex;
KMT_TESTFUNC Test_NtfsDamagedRecord;
KMT_TESTFUNC Test_NtfsDamagedVolume;
KMT_TESTFUNC Test_IoEvent;
KMT_TESTFUNC Test_IoFilesystem;
KMT_TESTFUNC Test_IoFilesystemStress;
KMT_TESTFUNC Test_IoInterrupt;
KMT_TESTFUNC Test_IoScsiTaggedInquiry;
KMT_TESTFUNC Test_IoIrp;
KMT_TESTFUNC Test_IoRemoveQueryHold;
KMT_TESTFUNC Test_IoRemoveQueryRelease;
KMT_TESTFUNC Test_IoResource;
KMT_TESTFUNC Test_IoMdl;
KMT_TESTFUNC Test_IoPciBridgeBarCheck;
KMT_TESTFUNC Test_IoPciBridgeBarClear;
KMT_TESTFUNC Test_IoPciBridgeClose;
KMT_TESTFUNC Test_IoPciBridgeReopened;
KMT_TESTFUNC Test_IoPciBridgeReserved;
KMT_TESTFUNC Test_IoPciDevicePresent;
KMT_TESTFUNC Test_IoUsbDiskStress;
KMT_TESTFUNC Test_IoVerifyRequired;
KMT_TESTFUNC Test_IoVolume;
KMT_TESTFUNC Test_KdLoadSymbolsFrozen;
KMT_TESTFUNC Test_KdSystemDebugControl;
KMT_TESTFUNC Test_KseDeviceFlags;
KMT_TESTFUNC Test_KeApc;
KMT_TESTFUNC Test_KeApcAffinityStress;
KMT_TESTFUNC Test_KeApcWaitRace;
KMT_TESTFUNC Test_KeIdleDispatch;
KMT_TESTFUNC Test_KeIdleStandby;
KMT_TESTFUNC Test_KeStandbyBusy;
KMT_TESTFUNC Test_KeDeviceQueue;
KMT_TESTFUNC Test_KeDpc;
KMT_TESTFUNC Test_KeEvent;
KMT_TESTFUNC Test_KmtRaise;
KMT_TESTFUNC Test_KeFloatPointState;
KMT_TESTFUNC Test_KeFreezeIrql;
KMT_TESTFUNC Test_KeGuardedMutex;
KMT_TESTFUNC Test_KeIrql;
KMT_TESTFUNC Test_KeFlushDpcsAffinity;
KMT_TESTFUNC Test_KeFlushRunningDpc;
KMT_TESTFUNC Test_KeInterruptAffinity;
KMT_TESTFUNC Test_KeNmi;
KMT_TESTFUNC Test_KeIpi;
KMT_TESTFUNC Test_KeMutex;
KMT_TESTFUNC Test_KePriorityRace;
KMT_TESTFUNC Test_KeProcessor;
KMT_TESTFUNC Test_KeProcessorGroup;
KMT_TESTFUNC Test_KeProcessorSwitch;
KMT_TESTFUNC Test_KeRunTime;
KMT_TESTFUNC Test_KeSpinLock;
KMT_TESTFUNC Test_KeStallExecution;
KMT_TESTFUNC Test_KeSystemAffinityCallers;
KMT_TESTFUNC Test_KeTimer;
KMT_TESTFUNC Test_KeTimerTableStress;
KMT_TESTFUNC Test_KeUnexpectedInterrupt;
KMT_TESTFUNC Test_KernelType;
KMT_TESTFUNC Test_MmForceSectionClosed;
KMT_TESTFUNC Test_MmCygwinSectionStress;
KMT_TESTFUNC Test_MmFaultAtDispatch;
KMT_TESTFUNC Test_MmFaultHoldingPfnLock;
KMT_TESTFUNC Test_MmFaultPreempt;
KMT_TESTFUNC Test_MmPageFileError;
KMT_TESTFUNC Test_MmPageOutLocked;
KMT_TESTFUNC Test_MmPagedPoolCommit;
KMT_TESTFUNC Test_MmPagedPoolPageOut;
KMT_TESTFUNC Test_MmCommitCharge;
KMT_TESTFUNC Test_MmMdl;
KMT_TESTFUNC Test_MmSection;
KMT_TESTFUNC Test_MmSystemViewUnmap;
KMT_TESTFUNC Test_MmReservedMapping;
KMT_TESTFUNC Test_MmVadLock;
KMT_TESTFUNC Test_NpfsConnect;
KMT_TESTFUNC Test_NpfsCreate;
KMT_TESTFUNC Test_NpfsFileInfo;
KMT_TESTFUNC Test_NpfsReadWrite;
KMT_TESTFUNC Test_NpfsVolumeInfo;
KMT_TESTFUNC Test_NtfsDeletedView;
KMT_TESTFUNC Test_NtfsDirIndex;
KMT_TESTFUNC Test_NtfsCompression;
KMT_TESTFUNC Test_NtfsCreateSemantics;
KMT_TESTFUNC Test_NtfsDataPath;
KMT_TESTFUNC Test_NtfsDeletedMapped;
KMT_TESTFUNC Test_NtfsDeleteInUse;
KMT_TESTFUNC Test_NtfsEa;
KMT_TESTFUNC Test_NtfsFsctl;
KMT_TESTFUNC Test_NtfsInfoClasses;
KMT_TESTFUNC Test_NtfsLockRemove;
KMT_TESTFUNC Test_NtfsLazyWrite;
KMT_TESTFUNC Test_FatLazyWrite;
KMT_TESTFUNC Test_FatLazyWriteChains;
KMT_TESTFUNC Test_NtfsFlushLocked;
KMT_TESTFUNC Test_NtfsFlushOrder;
KMT_TESTFUNC Test_NtfsLocks;
KMT_TESTFUNC Test_NtfsMappedDirty;
KMT_TESTFUNC Test_NtfsMftMirror;
KMT_TESTFUNC Test_NtfsModWrite;
KMT_TESTFUNC Test_NtfsPageOutGap;
KMT_TESTFUNC Test_NtfsMountRace;
KMT_TESTFUNC Test_NtfsVolumeFree;
KMT_TESTFUNC Test_NtfsAllocation;
KMT_TESTFUNC Test_NtfsTimes;
KMT_TESTFUNC Test_NtfsRename;
KMT_TESTFUNC Test_NtfsNotify;
KMT_TESTFUNC Test_NtfsChangeData;
KMT_TESTFUNC Test_NtfsWatchRemove;
KMT_TESTFUNC Test_NtfsLogFile;
KMT_TESTFUNC Test_NtfsLogReplay;
KMT_TESTFUNC Test_NtfsFormat;
KMT_TESTFUNC Test_NtfsChkdsk;
KMT_TESTFUNC Test_NtfsLinks;
KMT_TESTFUNC Test_NtfsObjectId;
KMT_TESTFUNC Test_NtfsQuota;
KMT_TESTFUNC Test_NtfsReparse;
KMT_TESTFUNC Test_NtfsSecurity;
KMT_TESTFUNC Test_NtfsEject;
KMT_TESTFUNC Test_NtfsRemove;
KMT_TESTFUNC Test_NtfsPnp;
KMT_TESTFUNC Test_NtfsSurpriseRemove;
KMT_TESTFUNC Test_NtfsZShutdown;
KMT_TESTFUNC Test_NtfsSparse;
KMT_TESTFUNC Test_NtfsStreams;
KMT_TESTFUNC Test_NtfsUsn;
KMT_TESTFUNC Test_NtfsVolumeControl;
KMT_TESTFUNC Test_NtfsVolumeDirty;
KMT_TESTFUNC Test_ObHandle;
KMT_TESTFUNC Test_ObQuery;
KMT_TESTFUNC Test_ObReference;
KMT_TESTFUNC Test_ObSecurity;
KMT_TESTFUNC Test_ObSymbolicLink;
KMT_TESTFUNC Test_ObType;
KMT_TESTFUNC Test_ObTypeClean;
KMT_TESTFUNC Test_ObTypeNoClean;
KMT_TESTFUNC Test_ObTypes;
KMT_TESTFUNC Test_PoFx;
KMT_TESTFUNC Test_PoFxCallbacks;
KMT_TESTFUNC Test_PoPowerSettingCallback;
KMT_TESTFUNC Test_PoSetPowerState;
KMT_TESTFUNC Test_PoShutdownReset;
KMT_TESTFUNC Test_PoShutdownResetUsb;
KMT_TESTFUNC Test_PoLidDisplayState;
KMT_TESTFUNC Test_PoSleepButtonDevice;
KMT_TESTFUNC Test_PoSysButtonEvent;
KMT_TESTFUNC Test_PsNotify;
KMT_TESTFUNC Test_PsPico;
KMT_TESTFUNC Test_PsProcessQuantum;
KMT_TESTFUNC Test_PsQuota;
KMT_TESTFUNC Test_PsSystemAffinity;
KMT_TESTFUNC Test_SeInheritance;
KMT_TESTFUNC Test_SeLogonSession;
KMT_TESTFUNC Test_SeQueryInfoToken;
KMT_TESTFUNC Test_SeTokenFiltering;
KMT_TESTFUNC Test_RtlAvlTree;
KMT_TESTFUNC Test_RtlCaptureContext;
KMT_TESTFUNC Test_RtlException;
KMT_TESTFUNC Test_RtlIntSafe;
KMT_TESTFUNC Test_RtlIsValidOemCharacter;
KMT_TESTFUNC Test_RtlMemory;
KMT_TESTFUNC Test_RtlRangeList;
KMT_TESTFUNC Test_RtlRegistry;
KMT_TESTFUNC Test_RtlSplayTree;
KMT_TESTFUNC Test_RtlStack;
KMT_TESTFUNC Test_RtlStrSafe;
KMT_TESTFUNC Test_RtlUnicodeString;
KMT_TESTFUNC Test_VideoPortFilterRequirements;
KMT_TESTFUNC Test_ZwAllocateVirtualMemory;
KMT_TESTFUNC Test_ZwCreateSection;
KMT_TESTFUNC Test_ZwMapViewOfSection;
KMT_TESTFUNC Test_ZwWaitForMultipleObjects;
KMT_TESTFUNC Test_UsbAbortPipe;
KMT_TESTFUNC Test_UsbEhciResume;
KMT_TESTFUNC Test_UdfVolume;
KMT_TESTFUNC Test_UsbStorageRead;

const KMT_TEST TestList[] =
{
    { "AfdEventSelect",                     Test_AfdEventSelect },
    { "CddDisplay",                         Test_CddDisplay },
    { "InbvOwnership",                      Test_InbvOwnership },
    { "CmKeyName",                          Test_CmKeyName },
    { "CmNotify",                           Test_CmNotify },
    { "CmSecurity",                         Test_CmSecurity },
    { "ExAllocatePool2",                    Test_ExAllocatePool2 },
    { "ExCallback",                         Test_ExCallback },
    { "ExDoubleList",                       Test_ExDoubleList },
    { "ExFastMutex",                        Test_ExFastMutex },
    { "ExHardError",                        Test_ExHardError },
    { "-ExHardErrorInteractive",            Test_ExHardErrorInteractive },
    { "ExInterlocked",                      Test_ExInterlocked },
    { "ExPerformanceCounters",              Test_ExPerformanceCounters },
    { "ExPools",                            Test_ExPools },
    { "ExPushLock",                         Test_ExPushLock },
    { "ExPushLockStress",                   Test_ExPushLockStress },
    { "ExResource",                         Test_ExResource },
#if !defined(_M_ARM64)
    { "ExSequencedList",                    Test_ExSequencedList },
#endif
    { "ExSingleList",                       Test_ExSingleList },
    { "ExSListFreed",                       Test_ExSListFreed },
    { "ExSpinLockRw",                       Test_ExSpinLockRw },
    { "-ExTimer",                           Test_ExTimer },
    { "-ExTimerResolution",                 Test_ExTimerResolution },
    { "-ExTimerResolutionRelease",          Test_ExTimerResolutionRelease },
    { "-ExTimerResolutionRequest",          Test_ExTimerResolutionRequest },
    { "ExUuid",                             Test_ExUuid },
    { "-ExWorkerOnDemand",                  Test_ExWorkerOnDemand },
    { "ExExtTimer",                         Test_ExExtTimer },
    { "ExFirmwareTable",                    Test_ExFirmwareTable },
    { "RtlRbTree",                          Test_RtlRbTree },
#if defined(_M_IX86)
    { "EngFloatObj",                        Test_EngFloatObj },
#endif
    { "EtwProvider",                        Test_EtwProvider },
    { "Example",                            Test_Example },
    { "FatDamagedVolume",                   Test_FatDamagedVolume },
    { "FsRtlDissect",                       Test_FsRtlDissect },
    { "FsRtlExpression",                    Test_FsRtlExpression },
    { "FsRtlFileLock",                       Test_FsRtlFileLock },
    { "FsRtlLegal",                         Test_FsRtlLegal },
    { "FsRtlMcb",                           Test_FsRtlMcb },
    { "FsRtlModWrite",                      Test_FsRtlModWrite },
    { "FsRtlRemoveDotsFromPath",            Test_FsRtlRemoveDotsFromPath },
    { "FsRtlTunnel",                        Test_FsRtlTunnel },
    { "FatPerf",                            Test_FatPerf },
    { "HalPerformanceCounter",              Test_HalPerformanceCounter },
#if defined(_M_IX86) || defined(_M_AMD64) || defined(_M_ARM64)
    { "HalScatterGatherReuse",              Test_HalScatterGatherReuse },
#endif
#if defined(_M_IX86) || defined(_M_AMD64)
    { "HalPortIo",                          Test_HalPortIo },
    { "-HalPowerDown",                      Test_HalPowerDown }, // Powers the machine off by design
    { "HalRealTimeClock",                   Test_HalRealTimeClock },
    { "HalAdapterChannel",                  Test_HalAdapterChannel },
    { "HalAcpiInterrupts",                  Test_HalAcpiInterrupts },
    { "HalInterruptRouting",                Test_HalInterruptRouting },
    { "HalKdPciData",                       Test_HalKdPciData },
    { "HalPciExtendedConfig",               Test_HalPciExtendedConfig },
    { "HalScatterGather",                   Test_HalScatterGather },
    { "HalScatterGatherChain",              Test_HalScatterGatherChain },
    { "HalScatterGatherLong",               Test_HalScatterGatherLong },
#endif
    { "HalSystemInfo",                      Test_HalSystemInfo },
    { "IoCreateFile",                       Test_IoCreateFile },
    { "IoDeviceInterface",                  Test_IoDeviceInterface },
    { "IoDeviceProperty",                   Test_IoDeviceProperty },
    { "IoEnumerateDevices",                 Test_IoEnumerateDevices },
    { "IoMountLoadDriver",                  Test_IoMountLoadDriver },
    { "NtfsAttributeList",                  Test_NtfsAttributeList },
    { "NtfsDamagedIndex",                   Test_NtfsDamagedIndex },
    { "NtfsDamagedRecord",                  Test_NtfsDamagedRecord },
    { "NtfsDamagedVolume",                  Test_NtfsDamagedVolume },
    { "IoEvent",                            Test_IoEvent },
    { "IoFilesystem",                       Test_IoFilesystem },
    { "IoFilesystemStress",                 Test_IoFilesystemStress },
    { "IoInterrupt",                        Test_IoInterrupt },
    { "IoScsiTaggedInquiry",                Test_IoScsiTaggedInquiry },
    { "IoIrp",                              Test_IoIrp },
    { "-IoRemoveQueryHold",                 Test_IoRemoveQueryHold },
    { "-IoRemoveQueryRelease",              Test_IoRemoveQueryRelease },
    { "IoResource",                         Test_IoResource },
    { "IoMdl",                              Test_IoMdl },
    { "-IoPciBridgeBarCheck",               Test_IoPciBridgeBarCheck },
    { "-IoPciBridgeBarClear",               Test_IoPciBridgeBarClear },
    { "-IoPciBridgeClose",                  Test_IoPciBridgeClose },
    { "-IoPciBridgeReopened",               Test_IoPciBridgeReopened },
    { "-IoPciBridgeReserved",               Test_IoPciBridgeReserved },
    { "IoPciDevicePresent",                 Test_IoPciDevicePresent },
    { "IoUsbDiskStress",                    Test_IoUsbDiskStress },
    { "IoVerifyRequired",                   Test_IoVerifyRequired },
    { "IoVolume",                           Test_IoVolume },
    { "KdLoadSymbolsFrozen",                Test_KdLoadSymbolsFrozen },
    { "KdSystemDebugControl",               Test_KdSystemDebugControl },
    { "KseDeviceFlags",                     Test_KseDeviceFlags },
    { "KeApc",                              Test_KeApc },
    { "KeApcAffinityStress",                Test_KeApcAffinityStress },
    { "KeApcWaitRace",                      Test_KeApcWaitRace },
    { "KeIdleDispatch",                     Test_KeIdleDispatch },
    { "KeIdleStandby",                      Test_KeIdleStandby },
    { "KeStandbyBusy",                      Test_KeStandbyBusy },
    { "KeDeviceQueue",                      Test_KeDeviceQueue },
    { "KeDpc",                              Test_KeDpc },
    { "KeEvent",                            Test_KeEvent },
    { "KeFloatPointState",                  Test_KeFloatPointState },
    { "KeFreezeIrql",                       Test_KeFreezeIrql },
    { "KeGuardedMutex",                     Test_KeGuardedMutex },
    { "KeFlushDpcsAffinity",                Test_KeFlushDpcsAffinity },
    { "KeFlushRunningDpc",                  Test_KeFlushRunningDpc },
    { "KeInterruptAffinity",                Test_KeInterruptAffinity },
    { "KeNmi",                              Test_KeNmi },
    { "KeIpi",                              Test_KeIpi },
    { "KeIrql",                             Test_KeIrql },
    { "KeMutex",                            Test_KeMutex },
    { "KePriorityRace",                     Test_KePriorityRace },
    { "-KeProcessor",                       Test_KeProcessor },
    { "KeProcessorGroup",                   Test_KeProcessorGroup },
    { "KeProcessorSwitch",                  Test_KeProcessorSwitch },
    { "KeRunTime",                          Test_KeRunTime },
    { "KeSpinLock",                         Test_KeSpinLock },
    { "KeStallExecution",                   Test_KeStallExecution },
    { "KeSystemAffinityCallers",            Test_KeSystemAffinityCallers },
    { "KeTimer",                            Test_KeTimer },
    { "KeTimerTableStress",                 Test_KeTimerTableStress },
    { "KeUnexpectedInterrupt",              Test_KeUnexpectedInterrupt },
    { "-KmtRaise",                          Test_KmtRaise },
    { "-KernelType",                        Test_KernelType },
    { "MmForceSectionClosed",               Test_MmForceSectionClosed },
    { "MmCygwinSectionStress",              Test_MmCygwinSectionStress },
    { "-MmFaultAtDispatch",                 Test_MmFaultAtDispatch },     // Bugchecks 0xD1 by design
    { "-MmFaultHoldingPfnLock",             Test_MmFaultHoldingPfnLock }, // Bugchecks 0xD1 by design
    { "MmFaultPreempt",                     Test_MmFaultPreempt },
    { "MmPageFileError",                    Test_MmPageFileError },
    { "MmPageOutLocked",                    Test_MmPageOutLocked },
    { "MmPagedPoolCommit",                  Test_MmPagedPoolCommit },
    { "-MmPagedPoolPageOut",                Test_MmPagedPoolPageOut },   // Fills more paged pool than RAM
    { "MmCommitCharge",                     Test_MmCommitCharge },
    { "MmMdl",                              Test_MmMdl },
    { "MmSection",                          Test_MmSection },
    { "MmSystemViewUnmap",                  Test_MmSystemViewUnmap },
    { "MmReservedMapping",                  Test_MmReservedMapping },
    { "MmVadLock",                          Test_MmVadLock },
    { "NpfsConnect",                        Test_NpfsConnect },
    { "NpfsCreate",                         Test_NpfsCreate },
    { "NpfsFileInfo",                       Test_NpfsFileInfo },
    { "NpfsReadWrite",                      Test_NpfsReadWrite },
    { "NpfsVolumeInfo",                     Test_NpfsVolumeInfo },
    { "NtfsDeletedView",                    Test_NtfsDeletedView },
    { "NtfsDirIndex",                       Test_NtfsDirIndex },
    { "NtfsCompression",                     Test_NtfsCompression },
    { "NtfsCreateSemantics",                 Test_NtfsCreateSemantics },
    { "NtfsDataPath",                        Test_NtfsDataPath },
    { "NtfsDeletedMapped",                   Test_NtfsDeletedMapped },
    { "NtfsDeleteInUse",                     Test_NtfsDeleteInUse },
    { "NtfsEa",                              Test_NtfsEa },
    { "NtfsFsctl",                           Test_NtfsFsctl },
    { "NtfsInfoClasses",                     Test_NtfsInfoClasses },
    { "NtfsLockRemove",                      Test_NtfsLockRemove },
    { "NtfsLazyWrite",                       Test_NtfsLazyWrite },
    { "FatLazyWrite",                        Test_FatLazyWrite },
    { "FatLazyWriteChains",                  Test_FatLazyWriteChains },
    { "NtfsFlushLocked",                     Test_NtfsFlushLocked },
    { "NtfsFlushOrder",                      Test_NtfsFlushOrder },
    { "NtfsLocks",                           Test_NtfsLocks },
    { "NtfsMappedDirty",                     Test_NtfsMappedDirty },
    { "NtfsMftMirror",                     Test_NtfsMftMirror },
    { "NtfsModWrite",                        Test_NtfsModWrite },
    { "NtfsPageOutGap",                      Test_NtfsPageOutGap },
    { "NtfsMountRace",                       Test_NtfsMountRace },
    { "NtfsVolumeFree",                      Test_NtfsVolumeFree },
    { "NtfsAllocation",                      Test_NtfsAllocation },
    { "NtfsTimes",                           Test_NtfsTimes },
    { "NtfsRename",                          Test_NtfsRename },
    { "NtfsNotify",                          Test_NtfsNotify },
    { "NtfsChangeData",                      Test_NtfsChangeData },
    { "NtfsWatchRemove",                    Test_NtfsWatchRemove },
    { "NtfsLogFile",                         Test_NtfsLogFile },
    { "NtfsLogReplay",                       Test_NtfsLogReplay },
    { "NtfsFormat",                   Test_NtfsFormat },
    { "NtfsChkdsk",                   Test_NtfsChkdsk },
    { "NtfsLinks",                           Test_NtfsLinks },
    { "NtfsObjectId",                        Test_NtfsObjectId },
    { "NtfsQuota",                           Test_NtfsQuota },
    { "NtfsReparse",                         Test_NtfsReparse },
    { "NtfsSecurity",                        Test_NtfsSecurity },
    { "NtfsEject",                           Test_NtfsEject },
    { "NtfsRemove",                          Test_NtfsRemove },
    { "NtfsPnp",                             Test_NtfsPnp },
    { "NtfsSurpriseRemove",                  Test_NtfsSurpriseRemove },
    { "NtfsZShutdown",                       Test_NtfsZShutdown },
    { "NtfsSparse",                          Test_NtfsSparse },
    { "NtfsStreams",                         Test_NtfsStreams },
    { "NtfsUsn",                             Test_NtfsUsn },
    { "NtfsVolumeControl",                   Test_NtfsVolumeControl },
    { "NtfsVolumeDirty",                     Test_NtfsVolumeDirty },
    { "ObHandle",                           Test_ObHandle },
    { "ObQuery",                            Test_ObQuery },
    { "ObReference",                        Test_ObReference },
    { "ObSecurity",                         Test_ObSecurity },
    { "ObSymbolicLink",                     Test_ObSymbolicLink },
    { "ObType",                             Test_ObType },
    { "-ObTypeClean",                       Test_ObTypeClean },
    { "-ObTypeNoClean",                     Test_ObTypeNoClean },
    { "ObTypes",                            Test_ObTypes },
    { "PoFx",                               Test_PoFx },
    { "PoFxCallbacks",                      Test_PoFxCallbacks },
    { "PoPowerSettingCallback",             Test_PoPowerSettingCallback },
    { "PoSetPowerState",                    Test_PoSetPowerState },
    { "PoShutdownReset",                    Test_PoShutdownReset },
    { "PoShutdownResetUsb",                 Test_PoShutdownResetUsb },
    { "PoLidDisplayState",                  Test_PoLidDisplayState },
    { "PoSleepButtonDevice",                Test_PoSleepButtonDevice },
    { "PoSysButtonEvent",                   Test_PoSysButtonEvent },
    { "PsNotify",                           Test_PsNotify },
    { "PsPico",                             Test_PsPico },
    { "PsProcessQuantum",                   Test_PsProcessQuantum },
    { "PsQuota",                            Test_PsQuota },
    { "PsSystemAffinity",                   Test_PsSystemAffinity },
    { "RtlAvlTreeKM",                       Test_RtlAvlTree },
    { "RtlExceptionKM",                     Test_RtlException },
    { "RtlIntSafeKM",                       Test_RtlIntSafe },
    { "RtlIsValidOemCharacter",             Test_RtlIsValidOemCharacter },
    { "RtlMemoryKM",                        Test_RtlMemory },
    { "RtlRangeList",                       Test_RtlRangeList },
    { "RtlRegistryKM",                      Test_RtlRegistry },
    { "RtlSplayTreeKM",                     Test_RtlSplayTree },
    { "RtlStackKM",                         Test_RtlStack },
    { "RtlStrSafeKM",                       Test_RtlStrSafe },
    { "RtlUnicodeStringKM",                 Test_RtlUnicodeString },
    { "SeInheritance",                      Test_SeInheritance },
    { "SeLogonSession",                     Test_SeLogonSession },
    { "SeQueryInfoToken",                   Test_SeQueryInfoToken },
    { "SeTokenFiltering",                   Test_SeTokenFiltering },
    { "VideoPortFilterRequirements",        Test_VideoPortFilterRequirements },
    { "ZwAllocateVirtualMemory",            Test_ZwAllocateVirtualMemory },
    { "ZwCreateSection",                    Test_ZwCreateSection },
    { "ZwMapViewOfSection",                 Test_ZwMapViewOfSection },
    { "ZwWaitForMultipleObjects",           Test_ZwWaitForMultipleObjects},
    { "UsbAbortPipe",                       Test_UsbAbortPipe },
    { "UsbEhciResume",                      Test_UsbEhciResume },
    { "UdfVolume",                          Test_UdfVolume },
    { "UsbStorageRead",                     Test_UsbStorageRead },
#ifdef _M_AMD64
    { "RtlCaptureContextKM",                Test_RtlCaptureContext },
#endif
    { NULL,                                 NULL }
};
