/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Kernel-Mode Test Suite user-mode test list
 */

#include <kmt_test.h>

KMT_TESTFUNC Test_CcCopyRead;
KMT_TESTFUNC Test_CcCopyWrite;
KMT_TESTFUNC Test_CcFastWriteRace;
KMT_TESTFUNC Test_CcFlushPinned;
KMT_TESTFUNC Test_CcLazyWriteRace;
KMT_TESTFUNC Test_CcLazyWriteRefuse;
KMT_TESTFUNC Test_CcMapData;
KMT_TESTFUNC Test_CcPinMappedData;
KMT_TESTFUNC Test_CcPinnedDirty;
KMT_TESTFUNC Test_CcPinRead;
KMT_TESTFUNC Test_CcSetFileSizes;
KMT_TESTFUNC Test_CcPurgeSparse;
KMT_TESTFUNC Test_CcTrimPinned;
KMT_TESTFUNC Test_Cng;
KMT_TESTFUNC Test_Example;
KMT_TESTFUNC Test_ExTimerResolution;
KMT_TESTFUNC Test_FatFormatLabel;
KMT_TESTFUNC Test_FatMirrorWindows;
KMT_TESTFUNC Test_FileAttributes;
KMT_TESTFUNC Test_FindFile;
KMT_TESTFUNC Test_FltMgrLoad;
KMT_TESTFUNC Test_FltMgrReg;
KMT_TESTFUNC Test_HidPDescription;
KMT_TESTFUNC Test_KsCancelableQueue;
KMT_TESTFUNC Test_KsClockRequest;
KMT_TESTFUNC Test_KsDeviceHeader;
KMT_TESTFUNC Test_KsEventRequest;
KMT_TESTFUNC Test_KsFilterRequest;
KMT_TESTFUNC Test_KsMethodRequest;
KMT_TESTFUNC Test_KsObjectRequest;
KMT_TESTFUNC Test_KsPinClose;
KMT_TESTFUNC Test_KsPinCreate;
KMT_TESTFUNC Test_KsPinNoDispatch;
KMT_TESTFUNC Test_KsPinObjects;
KMT_TESTFUNC Test_KsPinRemoval;
KMT_TESTFUNC Test_KsPinRequest;
KMT_TESTFUNC Test_KsPropertyRequest;
KMT_TESTFUNC Test_KsPropertySize;
KMT_TESTFUNC Test_KsStreamPointers;
KMT_TESTFUNC Test_KsSecurityRequest;
KMT_TESTFUNC Test_KsStreamRequest;
KMT_TESTFUNC Test_IoCreateFile;
KMT_TESTFUNC Test_IoDeviceFailedAdd;
KMT_TESTFUNC Test_IoDeviceObject;
KMT_TESTFUNC Test_IoDeviceRestart;
KMT_TESTFUNC Test_IoPciBridgeWindows;
KMT_TESTFUNC Test_IoPciHotplug;
KMT_TESTFUNC Test_IoReadWrite;
KMT_TESTFUNC Test_IoRemovedChild;
KMT_TESTFUNC Test_IoRemoveQuery;
KMT_TESTFUNC Test_IoSecurity;
KMT_TESTFUNC Test_Kmdf133;
KMT_TESTFUNC Test_KmdfIdle;
KMT_TESTFUNC Test_KmdfNetCx;
KMT_TESTFUNC Test_KmdfNetCxOvpnDco;
KMT_TESTFUNC Test_KmdfNetCxRawIp;
KMT_TESTFUNC Test_KmdfRemove;
KMT_TESTFUNC Test_KmdfUcx;
KMT_TESTFUNC Test_MmMapLockedPagesSpecifyCache;
KMT_TESTFUNC Test_MmImportSearch;
KMT_TESTFUNC Test_MmLockedExit;
KMT_TESTFUNC Test_MmPageoutSysView;
KMT_TESTFUNC Test_MmDeleteSection;
KMT_TESTFUNC Test_MmPageOutSection;
KMT_TESTFUNC Test_MmProcessChurnStress;
KMT_TESTFUNC Test_Ndis5Loop;
KMT_TESTFUNC Test_Ndis6Reset;
KMT_TESTFUNC Test_NdisUio;
KMT_TESTFUNC Test_NetioWsk;
KMT_TESTFUNC Test_NtCreateSection;
KMT_TESTFUNC Test_NtfsDirIndex;
KMT_TESTFUNC Test_NtfsFormat;
KMT_TESTFUNC Test_NtfsChkdsk;
KMT_TESTFUNC Test_NtfsCompression;
KMT_TESTFUNC Test_NtfsCreateSemantics;
KMT_TESTFUNC Test_NtfsDataPath;
KMT_TESTFUNC Test_NtfsEa;
KMT_TESTFUNC Test_NtfsFsctl;
KMT_TESTFUNC Test_NtfsInfoClasses;
KMT_TESTFUNC Test_NtfsLinks;
KMT_TESTFUNC Test_NtfsObjectId;
KMT_TESTFUNC Test_NtfsPagingFile;
KMT_TESTFUNC Test_NtfsQuota;
KMT_TESTFUNC Test_NtfsReparse;
KMT_TESTFUNC Test_NtfsSecurity;
KMT_TESTFUNC Test_NtfsSparse;
KMT_TESTFUNC Test_NtfsStreams;
KMT_TESTFUNC Test_NtfsUsn;
KMT_TESTFUNC Test_NtfsVolumeControl;
KMT_TESTFUNC Test_NtfsVolumeDirty;
KMT_TESTFUNC Test_NtSystemDebugControl;
KMT_TESTFUNC Test_PoBattery;
KMT_TESTFUNC Test_PoIdle;
KMT_TESTFUNC Test_PoIrp;
KMT_TESTFUNC Test_PoShutdownPnp;
KMT_TESTFUNC Test_RtlAvlTree;
KMT_TESTFUNC Test_RtlCaptureContext;
KMT_TESTFUNC Test_RtlCriticalSection;
KMT_TESTFUNC Test_RtlException;
KMT_TESTFUNC Test_RtlIntSafe;
KMT_TESTFUNC Test_RtlMemory;
KMT_TESTFUNC Test_RtlRegistry;
KMT_TESTFUNC Test_RtlSplayTree;
KMT_TESTFUNC Test_RtlStack;
KMT_TESTFUNC Test_RtlStrSafe;
KMT_TESTFUNC Test_RtlUnicodeString;
KMT_TESTFUNC Test_SystemDllLayout;
KMT_TESTFUNC Test_TcpIpIoctl;
KMT_TESTFUNC Test_TcpIpTdi;
KMT_TESTFUNC Test_TcpIpConnect;
KMT_TESTFUNC Test_TcpIpMdlChain;
KMT_TESTFUNC Test_TcpIpSetInfo;

/* tests with a leading '-' will not be listed */
const KMT_TEST TestList[] =
{
    { "-CcCopyRead",                   Test_CcCopyRead },   // TODO: Crashes on TestWHS
    { "-CcCopyWrite",                  Test_CcCopyWrite },  // TODO: Crashes on TestWHS
    { "CcFastWriteRace",               Test_CcFastWriteRace },
    { "CcFlushPinned",                 Test_CcFlushPinned },
    { "-CcLazyWriteRace",              Test_CcLazyWriteRace }, // Reproduces ASSERT(Vacb->Dirty) lazy-writer/CcFlushCache race; bugchecks on a buggy kernel
    { "CcLazyWriteRefuse",             Test_CcLazyWriteRefuse },
    { "-CcMapData",                    Test_CcMapData },
    { "-CcPinMappedData",              Test_CcPinMappedData },
    { "CcPinnedDirty",                 Test_CcPinnedDirty },
    { "-CcPinRead",                    Test_CcPinRead },
    { "-CcSetFileSizes",               Test_CcSetFileSizes },
    { "CcPurgeSparse",                 Test_CcPurgeSparse },
    { "CcTrimPinned",                  Test_CcTrimPinned },
    { "Cng",                          Test_Cng },
    { "-Example",                     Test_Example },
    { "ExTimerResolution",            Test_ExTimerResolution },
    { "FatFormatLabel",               Test_FatFormatLabel },
    { "FatMirrorWindows",             Test_FatMirrorWindows },
    { "FileAttributes",               Test_FileAttributes },
    { "FindFile",                     Test_FindFile },
    { "-FltMgrLoad",                  Test_FltMgrLoad }, // TODO: WIP/untested/crashes.
    { "-FltMgrReg",                   Test_FltMgrReg }, // TODO: WIP/untested/crashes.
    { "Ndis5Loop",                    Test_Ndis5Loop },
    { "Ndis6Reset",                   Test_Ndis6Reset },
    { "NdisUio",                      Test_NdisUio },
    { "NetioWsk",                     Test_NetioWsk },
    { "HidPDescription",              Test_HidPDescription },
    { "KsCancelableQueue",            Test_KsCancelableQueue },
    { "KsClockRequest",               Test_KsClockRequest },
    { "KsDeviceHeader",               Test_KsDeviceHeader },
    { "KsEventRequest",               Test_KsEventRequest },
    { "KsFilterRequest",              Test_KsFilterRequest },
    { "KsMethodRequest",              Test_KsMethodRequest },
    { "KsObjectRequest",              Test_KsObjectRequest },
    { "KsPinClose",                   Test_KsPinClose },
    { "KsPinCreate",                  Test_KsPinCreate },
    { "KsPinNoDispatch",              Test_KsPinNoDispatch },
    { "KsPinObjects",                 Test_KsPinObjects },
    { "KsPinRemoval",                 Test_KsPinRemoval },
    { "KsPinRequest",                 Test_KsPinRequest },
    { "KsPropertyRequest",            Test_KsPropertyRequest },
    { "KsPropertySize",               Test_KsPropertySize },
    { "KsStreamPointers",             Test_KsStreamPointers },
    { "KsSecurityRequest",            Test_KsSecurityRequest },
    { "KsStreamRequest",              Test_KsStreamRequest },
    { "IoCreateFile",                 Test_IoCreateFile },
    { "IoDeviceFailedAdd",            Test_IoDeviceFailedAdd },
    { "IoDeviceObject",               Test_IoDeviceObject },
    { "IoDeviceRestart",              Test_IoDeviceRestart },
    { "IoPciBridgeWindows",           Test_IoPciBridgeWindows },
    { "IoPciHotplug",                 Test_IoPciHotplug },
    { "IoReadWrite",                  Test_IoReadWrite },
    { "IoRemovedChild",               Test_IoRemovedChild },
    { "IoRemoveQuery",                Test_IoRemoveQuery },
    { "IoSecurity",                   Test_IoSecurity },
    { "Kmdf133",                      Test_Kmdf133 },
    { "KmdfIdle",                     Test_KmdfIdle },
    { "KmdfNetCx",                    Test_KmdfNetCx },
    { "KmdfNetCxOvpnDco",             Test_KmdfNetCxOvpnDco },
    { "KmdfNetCxRawIp",               Test_KmdfNetCxRawIp },
    { "KmdfRemove",                   Test_KmdfRemove },
    { "KmdfUcx",                      Test_KmdfUcx },
    { "MmMapLockedPagesSpecifyCache", Test_MmMapLockedPagesSpecifyCache },
    { "MmImportSearch",               Test_MmImportSearch },
    { "MmLockedExit",                 Test_MmLockedExit },
    { "MmPageoutSysView",             Test_MmPageoutSysView },
    { "MmDeleteSection",              Test_MmDeleteSection },
    { "MmPageOutSection",             Test_MmPageOutSection },
    { "MmProcessChurnStress",         Test_MmProcessChurnStress },
    { "NtCreateSection",              Test_NtCreateSection },
    { "NtfsDirIndex",                 Test_NtfsDirIndex },
    { "NtfsFormat",                   Test_NtfsFormat },
    { "NtfsChkdsk",                   Test_NtfsChkdsk },
    { "NtfsCompression",               Test_NtfsCompression },
    { "NtfsCreateSemantics",           Test_NtfsCreateSemantics },
    { "NtfsDataPath",                  Test_NtfsDataPath },
    { "NtfsEa",                        Test_NtfsEa },
    { "NtfsFsctl",                     Test_NtfsFsctl },
    { "NtfsInfoClasses",               Test_NtfsInfoClasses },
    { "NtfsLinks",                     Test_NtfsLinks },
    { "NtfsObjectId",                  Test_NtfsObjectId },
    { "NtfsPagingFile",                Test_NtfsPagingFile },
    { "NtfsQuota",                     Test_NtfsQuota },
    { "NtfsReparse",                   Test_NtfsReparse },
    { "NtfsSecurity",                  Test_NtfsSecurity },
    { "NtfsSparse",                    Test_NtfsSparse },
    { "NtfsStreams",                   Test_NtfsStreams },
    { "NtfsUsn",                       Test_NtfsUsn },
    { "NtfsVolumeControl",             Test_NtfsVolumeControl },
    { "NtfsVolumeDirty",               Test_NtfsVolumeDirty },
    { "NtSystemDebugControl",         Test_NtSystemDebugControl },
    { "PoBattery",                    Test_PoBattery },
    { "PoIdle",                       Test_PoIdle },
    { "PoIrp",                        Test_PoIrp },
    { "PoShutdownPnp",                Test_PoShutdownPnp },
    { "RtlAvlTree",                   Test_RtlAvlTree },
    { "RtlCriticalSection",           Test_RtlCriticalSection },
    { "RtlException",                 Test_RtlException },
    { "RtlIntSafe",                   Test_RtlIntSafe },
    { "RtlMemory",                    Test_RtlMemory },
    { "RtlRegistry",                  Test_RtlRegistry },
    { "RtlSplayTree",                 Test_RtlSplayTree },
    { "RtlStack",                     Test_RtlStack },
    { "RtlStrSafe",                   Test_RtlStrSafe },
    { "RtlUnicodeString",             Test_RtlUnicodeString },
    { "SystemDllLayout",              Test_SystemDllLayout },
    { "TcpIpTdi",                     Test_TcpIpTdi },
    { "TcpIpConnect",                 Test_TcpIpConnect },
    { "TcpIpMdlChain",                Test_TcpIpMdlChain },
    { "TcpIpSetInfo",                 Test_TcpIpSetInfo },
#ifdef _M_AMD64
    { "RtlCaptureContextUM",          Test_RtlCaptureContext },
#endif
    { NULL,                           NULL },
};
