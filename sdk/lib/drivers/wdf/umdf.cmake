# User mode framework (UMDF 2.33)

list(APPEND SOURCE_UM
    shared/core/um/fxdeviceapium.cpp
    shared/core/um/fxdevicebaseum.cpp
    shared/core/um/fxdeviceinitapium.cpp
    shared/core/um/fxdeviceinitum.cpp
    shared/core/um/fxdeviceum.cpp
    shared/core/um/fxdriverapium.cpp
    shared/core/um/fxdriverum.cpp
    shared/core/um/fxfileobjectapium.cpp
    shared/core/um/fxfileobjectum.cpp
    shared/core/um/fxirpum.cpp
    shared/core/um/fxmessagedispatchum.cpp
    shared/core/um/fxnpagedlookasidelistum.cpp
    shared/core/um/fxrequestapium.cpp
    shared/core/um/fxrequestsystembufferum.cpp
    shared/core/um/fxrequestum.cpp
    shared/enhancedverif/verifier.cpp
    shared/enhancedverif/vfeventhooks.cpp
    shared/enhancedverif/um/vfwdfdynamics.cpp
    shared/irphandlers/pnp/um/eventqueueum.cpp
    shared/irphandlers/pnp/um/fxchildlistum.cpp
    shared/irphandlers/pnp/um/fxinterruptthreadpoolum.cpp
    shared/irphandlers/pnp/um/fxpkgfdoum.cpp
    shared/irphandlers/pnp/um/fxpkgpdoum.cpp
    shared/irphandlers/pnp/um/fxpkgpnpum.cpp
    shared/irphandlers/pnp/um/fxqueryinterfaceum.cpp
    shared/irphandlers/pnp/um/fxrelateddevicelistum.cpp
    shared/irphandlers/pnp/um/fxrelateddeviceum.cpp
    shared/irphandlers/pnp/um/fxsystemthreadum.cpp
    shared/irphandlers/pnp/um/fxwmiirphandlerum.cpp
    shared/irphandlers/pnp/um/fxwmiproviderum.cpp
    shared/irphandlers/pnp/um/interruptobjectum.cpp
    shared/irphandlers/pnp/um/pnpstatemachineum.cpp
    shared/irphandlers/pnp/um/powerpolicystatemachineum.cpp
    shared/irphandlers/pnp/um/powerstatemachineum.cpp
    shared/irphandlers/pnp/um/poxinterfaceum.cpp
    shared/irphandlers/pnp/um/supportum.cpp
    shared/object/um/fxobjectinfoum.cpp
    shared/object/um/fxobjectum.cpp
    shared/object/um/globalsum.cpp
    shared/primitives/um/errtostatus.cpp
    shared/primitives/um/mxdeviceobjectum.cpp
    shared/primitives/um/mxdriverobjectum.cpp
    shared/primitives/um/mxfileobjectum.cpp
    shared/primitives/um/mxgeneralum.cpp
    shared/primitives/um/mxworkitemum.cpp
    shared/support/um/fxdeviceinterfaceum.cpp
    shared/support/um/fxregkeyum.cpp
    shared/support/um/fxrequestbufferum.cpp
    shared/support/um/fxresourcecollectionum.cpp
    shared/support/um/fxtelemetryum.cpp
    shared/support/um/tracingum.cpp
    shared/targets/general/um/fxiotargetremoteum.cpp
    shared/targets/general/um/fxiotargetum.cpp
    shared/targets/usb/um/fxusbdeviceum.cpp
    shared/targets/usb/um/fxusbinterfaceum.cpp
    shared/targets/usb/um/fxusbpipeum.cpp
    shared/targets/usb/um/usbstubum.cpp
    umdf/fxlib/librarycommon/fxlibrarycommon.cpp
    umdf/fxlib/version/framework.cpp
    umdf/fxlib/version/version.cpp
    umdf/wudfcheck.cpp
    reactos_unpublished_um.cpp
    )

spec2def(wudfx02000.dll umdf/wudfx02000.spec)

add_library(wudfx02000 MODULE
    ${SOURCE_SHARED}
    ${SOURCE_UM}
    ${CMAKE_CURRENT_BINARY_DIR}/wudfx02000.def)

set_module_type(wudfx02000 win32dll UNICODE)

target_compile_definitions(wudfx02000
    PRIVATE _WIN32_WINNT=0xA00 WINVER=0xA00 NTDDI_VERSION=0x0A000008 WIN32_LEAN_AND_MEAN WIN32_NO_STATUS UMDF_INFRASTRUCTURE
    PRIVATE FX_CORE_MODE=2 FX_CORE_USER_MODE=2 FX_CORE_KERNEL_MODE=1
    PRIVATE WDF_EVERYTHING_ALWAYS_AVAILABLE WDF_PRODUCTION_RELEASE=1 WDF_DEVICE_NO_WDMSEC_H
    PRIVATE __WDF_MAJOR_VERSION=1 __WDF_MINOR_VERSION=33 __WDF_BUILD_NUMBER=22621
    PRIVATE __WDF_MAJOR_VERSION_STRING=01
    PRIVATE __WUDF_MAJOR_VERSION=2 __WUDF_MINOR_VERSION=33 __WUDF_SERVICE_VERSION=0)

target_include_directories(wudfx02000 BEFORE
    PRIVATE
        umdf/inc
        umdf/inc/stub
        ${REACTOS_SOURCE_DIR}/sdk/include/wdf/umdf/2.33
        ${REACTOS_SOURCE_DIR}/sdk/include/reactos/wudf
        umdf/fxlib/version
        umdf/fxlib/librarycommon
        shared/inc/primitives/common
        shared/inc/primitives/um
        shared/inc/private/common
        shared/inc/private/um
        shared/object
        shared/support
        shared/support/um
        shared/core
        shared/irphandlers
        shared/irphandlers/pnp
        shared/irphandlers/pnp/um
        shared/enhancedverif
        shared/enhancedverif/um
        shared/targets
        shared/targets/usb
        kmdf/inc/private)

target_link_libraries(wudfx02000 uuid cpprt)
add_importlibs(wudfx02000 advapi32 rpcrt4 msvcrt kernel32 ntdll)
# kernel32 exports the Vista thread pool, GetTickCount64 and CancelIoEx
# only from NT6; older export versions get them from kernel32_vista
if(DLL_EXPORT_VERSION LESS 0x600)
    add_importlibs(wudfx02000 kernel32_vista)
endif()
add_cd_file(TARGET wudfx02000 DESTINATION reactos/system32 FOR all)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(wudfx02000
        PRIVATE -Wno-write-strings -Wno-unknown-pragmas -Wno-switch
        PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wno-narrowing -Wno-reorder -Wno-invalid-offsetof -Wno-delete-non-virtual-dtor -Wno-class-memaccess>)
elseif(MSVC)
    # Locals only used by tracing that the um build compiles out
    target_compile_options(wudfx02000 PRIVATE /wd4189)
endif()
