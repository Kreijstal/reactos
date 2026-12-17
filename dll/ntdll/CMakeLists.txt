
add_subdirectory(nt_0600)

if(SARCH STREQUAL "wow64")
    # The WoW64 ntdll exports everything the native one does, plus the
    # NtWow64* services; an export def/ntdllwow.spec names replaces the
    # native one.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS def/ntdll.spec def/ntdllwow.spec)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/def/ntdll.spec" _native)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/def/ntdllwow.spec" _wow64)
    string(REGEX MATCHALL "\n@ [^\n]*" _wow64_lines "\n${_wow64}")
    foreach(_line ${_wow64_lines})
        string(REGEX REPLACE "^\n@ .* ([A-Za-z0-9_]+)\\(.*$" "\\1" _name "${_line}")
        string(REGEX REPLACE "\n@ [^\n]* ${_name}\\([^\n]*" "" _native "${_native}")
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ntdll-wow64.spec"
         CONTENT "${_native}\n${_wow64}" @ONLY)
    file(RELATIVE_PATH _spec "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/ntdll-wow64.spec")
    spec2def(ntdll.dll ${_spec} ADD_IMPORTLIB)
elseif(ARCH STREQUAL "arm64" AND DLL_EXPORT_VERSION GREATER_EQUAL 0xA00 AND ENABLE_FEX_ARM64EC)
    # Keep the optional emulator ABI out of standard NTDLL builds.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS def/ntdll.spec def/fex.spec)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/def/ntdll.spec" _native)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/def/fex.spec" _guest)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ntdll-fex.spec"
         CONTENT "${_native}\n${_guest}" @ONLY)
    file(RELATIVE_PATH _spec "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/ntdll-fex.spec")
    spec2def(ntdll.dll ${_spec} ADD_IMPORTLIB)
    list(APPEND SOURCE arm64/wow64.c)
else()
    spec2def(ntdll.dll def/ntdll.spec ADD_IMPORTLIB)
endif()

# Link GCC stack protector lib
if (STACK_PROTECTOR)
    target_link_libraries(libntdll INTERFACE gcc_ssp_nt)
endif()

add_definitions(
    -D__NTDLL__
    -D_NTOSKRNL_
    -DCRTDLL)

include_directories(
    BEFORE include
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/subsys)

add_library(rtl_um OBJECT
    rtl/alpclist.c
    rtl/license.c
    rtl/libsupp.c
    rtl/uilist.c
    rtl/version.c)
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    target_sources(rtl_um PRIVATE rtl/boundary.c)
endif()
if(ARCH STREQUAL "i386")
    # libsupp.c reaches the 64-bit TEB through gs on WoW64; keep the helpers
    # with it so every user of rtl_um (ntdll, rtl_unittest) links.
    add_asm_files(rtl_um_asm wow64/gsfuncs.S)
    target_sources(rtl_um PRIVATE ${rtl_um_asm})
endif()
target_link_libraries(rtl_um apisets ${PSEH_LIB})
add_dependencies(rtl_um psdk)

# On NT6+ this is used by advapi32
add_library(etwtrace etw/trace.c)
target_link_libraries(etwtrace ${PSEH_LIB})
add_dependencies(etwtrace psdk)

list(APPEND SOURCE
    dbg/dbgui.c
    ldr/ldrapi.c
    ldr/ldrinit.c
    ldr/ldrpe.c
    ldr/ldrutils.c
    ldr/verifier.c
    etw/event.c)

# rtl/thread.c is the implementation of NtCreateThreadEx, which ntdll.spec
# exports as -version=0x600+; below that the PS_ATTRIBUTE_LIST and
# THREAD_CREATE_FLAGS_* it is written against do not exist either.
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    list(APPEND SOURCE
        rtl/thread.c)
endif()

if(ARCH STREQUAL "i386")
    list(APPEND ASM_SOURCE dispatch/i386/dispatch.S)
elseif(ARCH STREQUAL "amd64")
    list(APPEND ASM_SOURCE
        dispatch/amd64/dispatch.S
        compat/amd64/msys2.S)
elseif(ARCH STREQUAL "arm")
    list(APPEND ASM_SOURCE dispatch/arm/stubs_asm.s)
elseif(ARCH STREQUAL "arm64")
    list(APPEND ASM_SOURCE dispatch/arm64/dispatch.S)
    list(APPEND SOURCE dispatch/dispatch.c)
else()
    list(APPEND SOURCE dispatch/dispatch.c)
endif()

if(ARCH STREQUAL "i386")
    list(APPEND SOURCE wow64/memory.c)
endif()

add_asm_files(ntdll_asm ${ASM_SOURCE})

list(APPEND PCH_SKIP_SOURCE
    ${CMAKE_CURRENT_BINARY_DIR}/ntdll_stubs.c)

if(ARCH STREQUAL "arm64")
    list(APPEND SOURCE
        arm64/ehandler.c
        arm64/stubs.c
        chpe.c)
endif()

add_library(ntdll MODULE
    ${SOURCE}
    ${ntdll_asm}
    ${PCH_SKIP_SOURCE}
    def/ntdll.rc
    ${CMAKE_CURRENT_BINARY_DIR}/ntdll.def)

set_module_type(ntdll win32dll ENTRYPOINT 0)
#############################################
## HACK FOR MSVC COMPILATION WITH win32dll ##
set_subsystem(ntdll console)
################# END  HACK #################

target_link_libraries(ntdll ntdll_vista_static etwtrace csrlib rtl rtl_um rtl_vista ntdllsys ntdllsys_nt6 libcntpr setjmp uuid ${PSEH_LIB})
if(ENABLE_FEX_ARM64EC)
    target_link_libraries(ntdll atan2)
endif()
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    target_link_libraries(ntdll cryptlib ntdllsys_nt6)
endif()

if (STACK_PROTECTOR)
    target_link_libraries(ntdll gcc_ssp_nt)
endif()

add_pch(ntdll include/ntdll.h "${PCH_SKIP_SOURCE}")
add_dependencies(ntdll ntstatus asm)
add_cd_file(TARGET ntdll DESTINATION reactos/system32 NO_CAB FOR all)

# Newer VS versions link to _ftol2 / _ftoul2_legacy
if(MSVC AND ARCH STREQUAL "i386")
    target_link_libraries(libntdll ftol2)
endif()
