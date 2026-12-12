
PROJECT(NTOS)

if (CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID STREQUAL "Clang")
    # Enable this again. CORE-17637
    add_compile_options(-Wunused-result)
endif()

include(ntos.cmake)

set(NTOSKRNL_SOURCE ${SOURCE})
set(NTOSKRNL_ASM_SOURCE ${ASM_SOURCE})

set(NTKRNLMP_SOURCE ${SOURCE})
set(NTKRNLMP_ASM_SOURCE ${ASM_SOURCE})

# Downlevel WiFiCx images need a small subset of newer kernel exports.
# Generate the same spec for the kernel and its import library, leaving
# the normal target-version filters untouched in all other configurations.
if(ENABLE_WIFICX)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ntoskrnl.spec)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/ntoskrnl.spec" _wifi_spec)
    foreach(_api ExAllocatePool2 KeGetCurrentProcessorNumberEx KeGetProcessorIndexFromNumber
                 KeGetProcessorNumberFromIndex KeQueryActiveProcessorCountEx
                 KeQueryMaximumProcessorCountEx KeSetSystemGroupAffinityThread KeSetTargetProcessorDpcEx)
        string(REGEX REPLACE "-version=0x(601|A00)[+] ${_api}[(]" "${_api}(" _wifi_spec "${_wifi_spec}")
    endforeach()
    string(APPEND _wifi_spec "
@ stdcall KeQueryDpcWatchdogInformation(ptr)
@ stdcall MmIsDriverVerifyingByAddress(ptr)
@ stdcall RtlFindExportedRoutineByName(ptr str)
")
    set(_wifi_file "${CMAKE_CURRENT_BINARY_DIR}/ntoskrnl-wifi.spec")
    file(GENERATE OUTPUT "${_wifi_file}" CONTENT "${_wifi_spec}")
    file(RELATIVE_PATH _spec "${CMAKE_CURRENT_SOURCE_DIR}" "${_wifi_file}")
    spec2def(ntoskrnl.exe ${_spec} ADD_IMPORTLIB)
else()
    spec2def(ntoskrnl.exe ntoskrnl.spec ADD_IMPORTLIB)
endif()

# Link GCC stack protector lib
if (STACK_PROTECTOR)
    target_link_libraries(libntoskrnl INTERFACE gcc_ssp_nt)
endif()

add_asm_files(ntoskrnl_asm ${NTOSKRNL_ASM_SOURCE})

if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    # Clang optimises strcmp calls to memcmp.
    target_link_libraries(libntoskrnl INTERFACE memcmp)
endif()

if((CMAKE_C_COMPILER_ID STREQUAL "Clang") OR (CMAKE_C_COMPILER_ID STREQUAL "GNU"))
    if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
        add_compile_options(-mxsave -mxsaves -mxsaveopt)
    endif()
endif()

list(APPEND PCH_SKIP_SOURCE
    guid.c)

add_executable(ntoskrnl
    ${ntoskrnl_asm}
    ${NTOSKRNL_SOURCE}
    ${PCH_SKIP_SOURCE}
    ntoskrnl.rc
    ${CMAKE_CURRENT_BINARY_DIR}/ntoskrnl.def)
set_module_type(ntoskrnl kernel)

source_group(TREE ${REACTOS_SOURCE_DIR}/ntoskrnl PREFIX "Source Files" FILES ${NTOSKRNL_SOURCE})

target_link_libraries(ntoskrnl ntoskrnl_vista cportlib csq ${PSEH_LIB} arbiter cmlib ntlsalib rtl rtl_vista ${ROSSYM_LIB} libcntpr setjmp wdmguid poguid ioevent sdbread_km)

if(STACK_PROTECTOR)
    target_link_libraries(ntoskrnl gcc_ssp_nt)
endif()

add_importlibs(ntoskrnl hal kdcom bootvid)
if(NOT (CMAKE_C_COMPILER_ID STREQUAL "GNU" AND ARCH STREQUAL "i386"))
    add_pch(ntoskrnl ${REACTOS_SOURCE_DIR}/ntoskrnl/include/ntoskrnl.h "${PCH_SKIP_SOURCE}")
endif()
add_dependencies(ntoskrnl psdk asm)
add_cd_file(TARGET ntoskrnl DESTINATION reactos/system32 NO_CAB FOR all)

add_subdirectory(ntkrnlmp)

if(KDBG AND _WINKD_)
    add_subdirectory(ntkrnlk)
endif()

option(ENABLE_KERNEL_ASAN "Check selected kernel accesses to Special Pool in checked builds" OFF)
if(ENABLE_KERNEL_ASAN)
    include(ksan/special.cmake)
endif()

# Trap on undefined operations without a user-mode sanitizer runtime.
option(ENABLE_KERNEL_UBSAN "Trap invalid shifts, integer division and unreachable paths in checked kernels" OFF)
if(ENABLE_KERNEL_UBSAN)
    if(NOT DBG OR MSVC OR NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$")
        message(FATAL_ERROR "ENABLE_KERNEL_UBSAN requires a checked build with GCC or GNU-style Clang")
    endif()
    foreach(kernel_target ntoskrnl ntkrnlmp ntkrnlk)
        if(TARGET ${kernel_target})
            target_compile_options(${kernel_target} PRIVATE
                $<$<COMPILE_LANGUAGE:C>:-fsanitize=shift-exponent,integer-divide-by-zero,unreachable>
                $<$<COMPILE_LANGUAGE:C>:-fsanitize-undefined-trap-on-error>)
        endif()
    endforeach()
endif()

add_asm_files(ntdllsys_asm ntdll.S)
add_library(ntdllsys ${ntdllsys_asm})
set_target_properties(ntdllsys PROPERTIES LINKER_LANGUAGE "C")
add_dependencies(ntdllsys asm)

# NT6 syscalls for ntdll_vista
add_asm_files(ntdllsys_nt6_asm ntdll_nt6.S)
add_library(ntdllsys_nt6 ${ntdllsys_nt6_asm})
set_target_properties(ntdllsys_nt6 PROPERTIES LINKER_LANGUAGE "C")
add_dependencies(ntdllsys_nt6 asm)
