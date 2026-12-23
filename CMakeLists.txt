
cmake_minimum_required(VERSION 3.17.0)

if(NOT CMAKE_VERSION MATCHES "ReactOS")
    message(WARNING "Building with \"${CMAKE_COMMAND}\", which is not the custom CMake included in RosBE, might cause build issues...")
endif()

include(CMakeDependentOption)

# CMAKE_CROSSCOMPILING and MSVC_IDE are not set until project() is called, so let's test this instead
if ((DEFINED CMAKE_TOOLCHAIN_FILE) AND (CMAKE_GENERATOR MATCHES "Visual Studio.*"))
# Do not use MSVC_RUNTIME_LIBRARY target property. We use our own flags instead
message(WARNING "Setting policy CMP0091 to OLD behaviour")
cmake_policy(SET CMP0091 OLD)
endif()

# The RV64 supervisor bring-up uses OpenSBI and an ELF image. Keep the
# Windows toolchain and the normal NT image graph independent of this target.
if(ARCH STREQUAL "riscv64")
    if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
        set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/toolchain-riscv64.cmake")
    endif()
    project(REACTOS LANGUAGES C ASM)
    enable_testing()
    add_subdirectory(boot/riscv64)
    return()
endif()

project(REACTOS)

set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_INCLUDE_DIRECTORIES_PROJECT_BEFORE ON)
if(ARCH STREQUAL "arm64" AND DEFINED LLVM_MINGW_LIBCXX_INCLUDE)
    add_compile_definitions(
        "$<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_MSVCRT>"
        "$<$<COMPILE_LANGUAGE:CXX>:__STDC_CONSTANT_MACROS>")
    if(DEFINED LLVM_MINGW_CLANG_INCLUDE)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-isystem${LLVM_MINGW_CLANG_INCLUDE}>")
    endif()
endif()
set(CMAKE_SHARED_LIBRARY_PREFIX "")
set(CMAKE_SHARED_MODULE_PREFIX "")
set(CMAKE_SKIP_PREPROCESSED_SOURCE_RULES TRUE)
set(CMAKE_SKIP_ASSEMBLY_SOURCE_RULES TRUE)
set(CMAKE_COLOR_MAKEFILE OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 11)
#set_property(GLOBAL PROPERTY RULE_MESSAGES OFF)

# check that the ARCH (target architecture) variable is defined
if(NOT ARCH)
    message(FATAL_ERROR "Target architecture (ARCH) is not defined. Please, choose one of: i386, amd64, arm, arm64")
endif()
# Now the ARCH variable will be in lowercase.
# It is needed because STREQUAL comparison
# is case-sensitive.
# See http://cmake.3232098.n2.nabble.com/Case-insensitive-string-compare-td7580269.html
# for more information.
string(TOLOWER ${ARCH} ARCH)

# set possible values for cmake GUI
set_property(CACHE ARCH PROPERTY STRINGS "i386" "amd64" "arm" "arm64")

# Alternative WinNT-compatible architecture string
if(ARCH STREQUAL "i386")
    set(WINARCH "x86")
else()
    set(WINARCH ${ARCH})
endif()

# set CMAKE_BUILD_TYPE if not set
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "Setting build type to Debug as none was specified.")
    set(CMAKE_BUILD_TYPE "Debug" CACHE
        STRING "Choose the type of build." FORCE)
    # Set the possible values of build type for cmake-gui
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
                 "Debug" "Release" "MinSizeRel" "RelWithDebInfo")
endif()

# Versioning
include(sdk/include/reactos/version.cmake)

# Compile options
include(sdk/cmake/config.cmake)

# Derive the target NTDDI level from REACTOS_TARGET_NT for *both* the
# cross-compile (target) build and the host-tools build below — host tools like
# mkhive need the same NTDDI level the kernel will use so cmlib's hive-format
# feature gates stay in sync. (NTDDI = _WIN32_WINNT << 16, e.g. 0x601 → 0x06010000.)
# For NT 5.2 we default to SP4 (0x05020400) since the historical ntoskrnl
# baseline assumed it (PEB/TEB layouts, ApiSet, etc.); other NT versions get
# the plain RTM derivation. Override REACTOS_TARGET_NTDDI directly to pick a
# different service-pack level.
if (NOT DEFINED REACTOS_TARGET_NTDDI)
    if (REACTOS_TARGET_NT STREQUAL "0x502")
        set(REACTOS_TARGET_NTDDI 0x05020400)
    else()
        math(EXPR REACTOS_TARGET_NTDDI "${REACTOS_TARGET_NT} * 65536" OUTPUT_FORMAT HEXADECIMAL)
    endif()
endif()

# Compiler flags handling
include(sdk/cmake/compilerflags.cmake)

# set_wine_module function
include(sdk/cmake/set_wine_module.cmake)

add_definitions(
    -D__REACTOS__
)

option(ENABLE_FEX_ARM64EC "Build ARM64 WoW64 and ARM64EC with FEX for NT 10" OFF)
if(ENABLE_FEX_ARM64EC)
    if(NOT ARCH STREQUAL "arm64" OR REACTOS_TARGET_NT LESS 0xA00)
        message(FATAL_ERROR "ENABLE_FEX_ARM64EC requires ARCH=arm64 and NT 10")
    endif()
    add_definitions(-DENABLE_FEX_ARM64EC)
endif()

if (ARCH STREQUAL "amd64" OR ENABLE_FEX_ARM64EC)
    add_definitions(-DBUILD_WOW64_ENABLED)
endif()

# There doesn't seem to be a standard for __FILE__ being relative or absolute, so detect it at runtime.
file(RELATIVE_PATH _PATH_PREFIX ${REACTOS_BINARY_DIR} ${REACTOS_SOURCE_DIR})
if (NOT MSVC AND ((CMAKE_C_COMPILER_ID STREQUAL "GNU") AND (CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL "8.0.0")
               OR (CMAKE_C_COMPILER_ID STREQUAL "Clang") AND (CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL "10.0.0")))
    # Thankfully, GCC has this
    add_compile_options(-ffile-prefix-map=${REACTOS_SOURCE_DIR}=)
    add_compile_options(-ffile-prefix-map=${_PATH_PREFIX}=)
else()
    string(LENGTH ${_PATH_PREFIX} _PATH_PREFIX_LENGTH)
    string(LENGTH ${REACTOS_SOURCE_DIR} REACTOS_SOURCE_DIR_LENGTH)
    math(EXPR REACTOS_SOURCE_DIR_LENGTH "${REACTOS_SOURCE_DIR_LENGTH} + 1")
    add_compile_definitions("$<$<COMPILE_LANGUAGE:C,CXX>:__RELFILE__=&__FILE__[__FILE__[0] == '.' ? ${_PATH_PREFIX_LENGTH} : ${REACTOS_SOURCE_DIR_LENGTH}]>")
endif()

if(MSVC_IDE)
    add_compile_options("/MP")
endif()

# Bison and Flex support
find_package(BISON REQUIRED)
find_package(FLEX REQUIRED)

if(MSVC_IDE)
    # Bison needs M4 and BISON_PKGDATADIR set at build time,
    # but visual studio is hardly ever opened from the configure-time environment.
    # Since cmake does not support setting env variables for a custom command,
    # we have to write a wrapper that sets the variables and then executes bison.
    # Idea taken from https://stackoverflow.com/a/35032051/4928207
    if(DEFINED ENV{M4})
        # Store this environment variable for configure re-runs from withing visual studio.
        SET(ROS_SAVED_M4 "$ENV{M4}" CACHE INTERNAL "")
    endif()
    if(DEFINED ENV{BISON_PKGDATADIR})
        SET(ROS_SAVED_BISON_PKGDATADIR "$ENV{BISON_PKGDATADIR}" CACHE INTERNAL "")
    endif()

    # Tell the user about a misconfigured environment
    if("x${ROS_SAVED_M4}x" STREQUAL "xx" OR "x${ROS_SAVED_BISON_PKGDATADIR}x" STREQUAL "xx")
        message(FATAL_ERROR "\nM4 or BISON_PKGDATADIR environment variables not set, cannot continue!\n"
            "See https://reactos.org/wiki/Visual_Studio for more information!")
    endif()

    file(WRITE "${CMAKE_BINARY_DIR}/bison_wrapper.cmd"
                "@ECHO OFF\n"
                "set M4=${ROS_SAVED_M4}\n"
                "set BISON_PKGDATADIR=${ROS_SAVED_BISON_PKGDATADIR}\n"
                "${BISON_EXECUTABLE} %*\n")
    set(BISON_EXECUTABLE "${CMAKE_BINARY_DIR}/bison_wrapper.cmd")
    # And the same hacks for FLEX
    file(WRITE "${CMAKE_BINARY_DIR}/flex_wrapper.cmd"
                "@ECHO OFF\n"
                "set M4=${ROS_SAVED_M4}\n"
                "set BISON_PKGDATADIR=${ROS_SAVED_BISON_PKGDATADIR}\n"
                "${FLEX_EXECUTABLE} %*\n")
    set(FLEX_EXECUTABLE "${CMAKE_BINARY_DIR}/flex_wrapper.cmd")
endif()

if(NOT CMAKE_CROSSCOMPILING)
    set(TOOLS_FOLDER ${CMAKE_CURRENT_BINARY_DIR})
    add_definitions(-DTARGET_${ARCH})

    if(MSVC)
        if(ARCH STREQUAL "i386")
            add_definitions(/D_X86_ /D__i386__ /DWIN32 /D_WINDOWS)
        elseif(ARCH STREQUAL "amd64")
            add_definitions(-D_AMD64_ -D__x86_64__ /DWIN32 -D_WINDOWS)
        elseif(ARCH STREQUAL "arm")
            add_definitions(-D__arm__)
        elseif(ARCH STREQUAL "arm64")
            add_definitions(-D__aarch64__)
        endif()
        if(MSVC_VERSION GREATER 1699)
            add_definitions(/D_ALLOW_KEYWORD_MACROS)
        endif()
    endif()
    add_subdirectory(sdk/include/host)

    add_subdirectory(dll/win32/dbghelp)
    add_subdirectory(sdk/tools)
    add_subdirectory(sdk/lib)

    set(NATIVE_TARGETS asmpp bin2c widl gendib cabman fatten hpp isohybrid mkdiskimg mkhive mkisofs obj2bin spec2def geninc mkshelllink utf16le xml2sdb)
    if(NOT MSVC)
        list(APPEND NATIVE_TARGETS pefixup)
        if (ARCH STREQUAL "i386")
            list(APPEND NATIVE_TARGETS rsym)
        endif()
    endif()

    install(TARGETS ${NATIVE_TARGETS})
else()
    # Add host tools target
    include(sdk/cmake/host-tools.cmake)
    setup_host_tools()

    # We don't need CMake importlib handling.
    unset(CMAKE_IMPORT_LIBRARY_SUFFIX)

    # Print build type(s)
    if(CMAKE_CONFIGURATION_TYPES)
        # Multi-config generators, like Visual Studio (MSBuild).
        message("-- Configuration types: ${CMAKE_CONFIGURATION_TYPES}")
    else()
        # Single-configuration generators, like Ninja.
        message("-- Build type: ${CMAKE_BUILD_TYPE}")
    endif()

    # Always add /MT in VS CMAKE_GENERATOR and define _SBCS otherwise VS thinks it's a multi-byte or whatever project
    if (MSVC_IDE)
        add_compile_options("/MT")
        add_compile_definitions(_SBCS)
    endif()


    # adjust the default behaviour of the FIND_XXX() commands:
    # search headers and libraries in the target environment, search
    # programs in the host environment
    set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
    set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY NEVER)
    set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE NEVER)

    # Add our own target properties
    # General module definitions
    define_property(TARGET PROPERTY REACTOS_MODULE_TYPE
        BRIEF_DOCS "The type of this module"
        FULL_DOCS [[
The type of this module.
One of "nativecui", "nativedll", "kernelmodedriver", "wdmdriver", "kerneldll", "win32cui", "win32gui", "win32dll", "win32ocx", "cpl" or "module"]])

    # C++
    define_property(TARGET PROPERTY WITH_CXX_EXCEPTIONS
        BRIEF_DOCS "Enable C++ exceptions on this target"
        FULL_DOCS [[
Enables C++ exception handling.
Enable this if the module uses try/catch or throw. You might also need this if you use a standard operator new (the one without nothrow).]])
    define_property(TARGET PROPERTY WITH_CXX_RTTI
        BRIEF_DOCS "Enable C++ RTTI on this target"
        FULL_DOCS [[
Enables run-time type information.
Enable this if the module uses typeid or dynamic_cast. You will probably need to link yith cpprt as well, if you are not already using STL.]])


    if(DBG)
        add_definitions(-DDBG=1 -D_SEH_ENABLE_TRACE)
    else()
        add_definitions(-DDBG=0)
    endif()

    if(ENABLE_CCACHE)
        find_program(CCACHE_PROGRAM ccache)
        if(NOT CCACHE_PROGRAM)
            message(FATAL_ERROR "ENABLE_CCACHE is set but 'ccache' was not found in PATH. "
                                "Install ccache or reconfigure without -DENABLE_CCACHE.")
        endif()
        message(STATUS "Using ccache: ${CCACHE_PROGRAM}")
        message(WARNING "-- Disabling precompiled headers support (ccache).")
        option(PCH "Whether to use precompiled headers" OFF)
        set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE "${CCACHE_PROGRAM}")
    elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        message(WARNING "-- Disabling precompiled headers on GCC by default CORE-17108.")
        option(PCH "Whether to use precompiled headers" OFF)
    else()
        option(PCH "Whether to use precompiled headers" ON)
    endif()

    # Version Options (REACTOS_TARGET_NTDDI is computed unconditionally above
    # so host-tools see the same value).
    math(EXPR _NT_MAJOR "${REACTOS_TARGET_NT} / 256")
    math(EXPR _NT_MINOR "${REACTOS_TARGET_NT} % 256")

    add_definitions(-DWINVER=${REACTOS_TARGET_NT}
                    -D_WIN32_IE=0x603
                    -D_WIN32_WINNT=${REACTOS_TARGET_NT}
                    -D_WIN32_WINDOWS=${REACTOS_TARGET_NT}
                    -D_SETUPAPI_VER=${REACTOS_TARGET_NT}
                    -DMINGW_HAS_SECURE_API=1
                    -DD3D_UMD_INTERFACE_VERSION=0x000C # Vista
                    -DDXGKDDI_INTERFACE_VERSION=0x1052 # Vista
                    -DDLL_EXPORT_VERSION=${DLL_EXPORT_VERSION}
                    -DVER_PRODUCTMAJORVERSION=${_NT_MAJOR}
                    -DVER_PRODUCTMINORVERSION=${_NT_MINOR})

    # Arch Options
    if(ARCH STREQUAL "i386")
        # clang-cl defines this one for itself
        if(NOT (MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang"))
            add_definitions(-D_M_IX86)
        endif()
        add_definitions(-D_X86_ -D__i386__ -Di386)
        if(SARCH STREQUAL "xbox")
            add_definitions(-DSARCH_XBOX)
        elseif(SARCH STREQUAL "pc98")
            add_definitions(-DSARCH_PC98)
        elseif(SARCH STREQUAL "wow64")
            add_definitions(-DBUILD_WOW6432)
            # WoW64 build intentionally stores 32-bit pointers in 64-bit LPC
            # fields. -Wpointer-to-int-cast only exists for C; passing its
            # -Wno- form to cc1plus makes every C++ compile warn about it.
            add_compile_options(-Wno-int-to-pointer-cast "$<$<COMPILE_LANGUAGE:C>:-Wno-pointer-to-int-cast>")
        endif()
    elseif(ARCH STREQUAL "amd64")
        # clang-cl defines this one for itself
        if (NOT (MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang"))
            add_compile_definitions(_M_AMD64 _M_X64)
        endif()
        add_definitions(-D_AMD64_ -D__x86_64__ -D_WIN64)
    elseif(ARCH STREQUAL "arm")
        # _M_ARM is already defined by toolchain
        add_definitions(-D_ARM_ -D__arm__ -DWIN32)
        if(SARCH STREQUAL "omap3-zoom2")
            add_definitions(-D_ZOOM2_)
        endif()
    elseif(ARCH STREQUAL "arm64")
        # GNU tools refer to arm64 as aarch64
        add_definitions(-D_ARM64_ -D_M_ARM64 -D__arm64__ -D__aarch64__ -D_WIN64)
    endif()

    # Other
    add_definitions(-D_NEW_DELETE_OPERATORS_)
    if(ARCH STREQUAL "i386")
        add_definitions(-DUSE_COMPILER_EXCEPTIONS -D_USE_32BIT_TIME_T)
    elseif(ARCH STREQUAL "amd64")
        add_compile_definitions(USE_COMPILER_EXCEPTIONS)
    elseif(ARCH STREQUAL "arm")
        add_compile_definitions(USE_COMPILER_EXCEPTIONS)
    elseif(ARCH STREQUAL "arm64")
        add_compile_definitions(USE_COMPILER_EXCEPTIONS)
    endif()

    # Activate support for assembly source files
    if (MSVC)
        enable_language(ASM_MASM)
    else()
        enable_language(ASM)
    endif()

    # Activate language support for resource files
    enable_language(RC)

    # Localization definitions
    include(sdk/cmake/localization.cmake)
    set(I18N_DEFS "")
    # This will set I18N_DEFS for later use
    set_i18n_language(${I18N_LANG})

    # Compiler specific definitions and macros
    if(MSVC)
        include(sdk/cmake/msvc.cmake)
    else()
        include(sdk/cmake/gcc.cmake)
    endif()

    # Generic macros
    include(sdk/cmake/CMakeMacros.cmake)

    # Image composition: which component groups go onto the media
    # (REACTOS_IMAGE_CONFIG, boot/bootdata/images/*.ini)
    include(sdk/cmake/image_config.cmake)
    reactos_load_image_config()

    # IDL macros for widl/midl
    # We're using widl now for both MSVC and GCC builds
    include(sdk/cmake/widl-support.cmake)

    include_directories(
        sdk/include
        sdk/include/crt
        sdk/include/ddk
        sdk/include/ndk
        sdk/include/psdk
        sdk/include/reactos
        sdk/include/reactos/libs
        sdk/include/vcruntime
        sdk/include/winrt
        ${REACTOS_BINARY_DIR}/sdk/include
        ${REACTOS_BINARY_DIR}/sdk/include/psdk
        ${REACTOS_BINARY_DIR}/sdk/include/ddk
        ${REACTOS_BINARY_DIR}/sdk/include/dxsdk
        ${REACTOS_BINARY_DIR}/sdk/include/reactos
        ${REACTOS_BINARY_DIR}/sdk/include/reactos/mc
        sdk/include/dxsdk
        sdk/lib/pseh/include
    )

    if(ARCH STREQUAL "arm")
        include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/arm)
    endif()

    add_dependency_header()

    add_subdirectory(sdk/include)

    if(ARCH MATCHES "64$")
        include(sdk/cmake/baseaddress64.cmake)
    elseif(NO_ROSSYM)
        include(sdk/cmake/baseaddress_dwarf.cmake)
    elseif(MSVC)
        include(sdk/cmake/baseaddress_msvc.cmake)
    else()
        include(sdk/cmake/baseaddress.cmake)
    endif()

    # For MSVC builds, this puts all debug symbols file in the same directory.
    if(MSVC)
        set(CMAKE_PDB_OUTPUT_DIRECTORY "${REACTOS_BINARY_DIR}/msvc_pdb")
    elseif(SEPARATE_DBG)
        set(CMAKE_PDB_OUTPUT_DIRECTORY "${REACTOS_BINARY_DIR}/symbols")
    endif()

    # WoW64 in one command: -DREACTOS_WOW64_GUEST=ON on an amd64 configure
    # provisions the 32-bit guest world itself. The guest inherently needs a
    # second ARCH=i386 SARCH=wow64 build tree; instead of requiring the user to
    # configure and build it by hand and pass REACTOS_WOW64_GUEST_DIR, this
    # configures it under <build>/wow64-guest right here, at configure time,
    # because the wow64 file lists below (boot/CMakeLists.txt) are derived at
    # configure time from the guest's generated LiveCD list. The guest
    # *binaries* are only needed at build time and are built then, by the
    # wow64_guest target the ISO/cab targets depend on.
    option(REACTOS_WOW64_GUEST "Configure and build the 32-bit WoW64 guest tree automatically" OFF)
    if(REACTOS_WOW64_GUEST)
        if(NOT ARCH STREQUAL "amd64" AND NOT ENABLE_FEX_ARM64EC)
            message(FATAL_ERROR "REACTOS_WOW64_GUEST requires amd64 or ARM64 with FEX")
        endif()
        if(MSVC)
            message(FATAL_ERROR "REACTOS_WOW64_GUEST is only wired for the GCC toolchain (toolchain-gcc.cmake)")
        endif()
        if(NOT REACTOS_WOW64_GUEST_DIR)
            set(REACTOS_WOW64_GUEST_DIR "${REACTOS_BINARY_DIR}/wow64-guest")
        endif()
        # CMake exports CC/CXX/ASM into its own environment once the languages
        # are enabled, so a bare execute_process here would poison the guest's
        # native host-tools compiler detection with the cross compiler. Scrub
        # them for everything that runs the guest build.
        set(_wow64_env ${CMAKE_COMMAND} -E env --unset=CC --unset=CXX --unset=ASM)
        get_filename_component(_wow64_toolchain "${CMAKE_TOOLCHAIN_FILE}"
                               ABSOLUTE BASE_DIR "${REACTOS_SOURCE_DIR}")
        if(ENABLE_FEX_ARM64EC)
            set(_wow64_toolchain "${REACTOS_SOURCE_DIR}/toolchain-gcc.cmake")
        endif()
        if(CMAKE_HOST_WIN32 AND _wow64_toolchain MATCHES "msys64")
            # On MSYS2 the i686 compilers and binutils live in the mingw32
            # environment (<msys root>/mingw32/bin, unprefixed), which is not
            # in the ucrt64/mingw64 shell's PATH. Derive it from the host
            # compiler location and put it in front of the guest's PATH so
            # the unprefixed lookups in toolchain-msys64.cmake resolve to the
            # 32-bit tools.
            get_filename_component(_wow64_host_bin "${CMAKE_C_COMPILER}" DIRECTORY)
            get_filename_component(_wow64_msys_root "${_wow64_host_bin}/.." ABSOLUTE)
            set(_wow64_mingw32_bin "${_wow64_msys_root}/../mingw32/bin")
            get_filename_component(_wow64_mingw32_bin "${_wow64_mingw32_bin}" ABSOLUTE)
            if(NOT EXISTS "${_wow64_mingw32_bin}/gcc.exe")
                message(FATAL_ERROR "The 32-bit WoW64 guest needs the i686 "
                    "toolchain, but ${_wow64_mingw32_bin}/gcc.exe does not "
                    "exist. Install it with: pacman -S mingw-w64-i686-toolchain")
            endif()
            list(APPEND _wow64_env --modify "PATH=path_list_prepend:${_wow64_mingw32_bin}")
        endif()
        # The guest MUST be configured with this build's REACTOS_TARGET_NT: its
        # ntdll's syscall numbers come from ntoskrnl/include/sysfuncs.h, whose
        # NTDDI-gated entries (NtOpenKeyEx, ...) shift every later number, and
        # wow64.dll dispatches by the host's numbering (see ntoskrnl/ntdll.S).
        # A 0x502 guest on a 0x0A00 host sends NtQueryVirtualMemory to
        # NtQueryValueKey and no 32-bit process gets past LdrpInit.
        # The rostests follow the host build too: with ENABLE_ROSTESTS the
        # guest's 32-bit test binaries are part of the payload, so the same
        # tests can be run as WoW64 processes.
        if(ENABLE_ROSTESTS)
            set(_wow64_host_rostests ON)
        else()
            set(_wow64_host_rostests OFF)
        endif()
        set(_wow64_guest_nt "")
        set(_wow64_guest_rostests "")
        if(EXISTS "${REACTOS_WOW64_GUEST_DIR}/CMakeCache.txt")
            file(STRINGS "${REACTOS_WOW64_GUEST_DIR}/CMakeCache.txt" _wow64_guest_nt
                 REGEX "^REACTOS_TARGET_NT:")
            string(REGEX REPLACE "^[^=]*=" "" _wow64_guest_nt "${_wow64_guest_nt}")
            file(STRINGS "${REACTOS_WOW64_GUEST_DIR}/CMakeCache.txt" _wow64_guest_rostests
                 REGEX "^ENABLE_ROSTESTS:")
            string(REGEX REPLACE "^[^=]*=" "" _wow64_guest_rostests "${_wow64_guest_rostests}")
        endif()
        if(NOT _wow64_guest_nt STREQUAL REACTOS_TARGET_NT OR
           NOT _wow64_guest_rostests STREQUAL _wow64_host_rostests)
            message(STATUS "WoW64: configuring guest tree in ${REACTOS_WOW64_GUEST_DIR} "
                           "(REACTOS_TARGET_NT ${REACTOS_TARGET_NT}, ENABLE_ROSTESTS ${_wow64_host_rostests})")
            # Configure the guest with the same toolchain file as this build.
            execute_process(
                COMMAND ${_wow64_env} ${CMAKE_COMMAND}
                        -S ${REACTOS_SOURCE_DIR} -B ${REACTOS_WOW64_GUEST_DIR}
                        -G ${CMAKE_GENERATOR}
                        -DCMAKE_TOOLCHAIN_FILE=${_wow64_toolchain}
                        -DARCH=i386 -DSARCH=wow64
                        -DREACTOS_TARGET_NT=${REACTOS_TARGET_NT}
                        -DENABLE_ROSTESTS=${_wow64_host_rostests}
                        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
                RESULT_VARIABLE _wow64_guest_status)
            if(NOT _wow64_guest_status EQUAL 0)
                # Don't leave a half-written cache behind: it would make the
                # next run skip this configure step and fail more confusingly.
                file(REMOVE "${REACTOS_WOW64_GUEST_DIR}/CMakeCache.txt")
                message(FATAL_ERROR "WoW64 guest configure failed")
            endif()
        endif()
        # Build only the user-mode payload that the packing in
        # boot/CMakeLists.txt consumes (SysWOW64 + x86 winsxs, and with
        # ENABLE_ROSTESTS the 32-bit tests). The guest's
        # kernel-side modules are filtered out of the payload anyway and do
        # not have to build under the WoW64-widened user-mode layouts.
        file(GLOB _wow64_guest_lsts "${REACTOS_WOW64_GUEST_DIR}/boot/livecd.*.lst")
        list(FILTER _wow64_guest_lsts EXCLUDE REGEX "\\.cmake\\.lst$")
        if(NOT _wow64_guest_lsts)
            message(FATAL_ERROR "WoW64 guest configure produced no resolved LiveCD file list")
        endif()
        list(GET _wow64_guest_lsts 0 _wow64_guest_lst)
        file(STRINGS "${_wow64_guest_lst}" _wow64_guest_lines)
        set(_wow64_payload "")
        foreach(_wow64_line ${_wow64_guest_lines})
            string(FIND "${_wow64_line}" "=" _wow64_eq)
            if(_wow64_eq LESS 1)
                continue()
            endif()
            string(SUBSTRING "${_wow64_line}" 0 ${_wow64_eq} _wow64_dest)
            math(EXPR _wow64_srcpos "${_wow64_eq} + 1")
            string(SUBSTRING "${_wow64_line}" ${_wow64_srcpos} -1 _wow64_src)
            # Same payload selection as the packing: direct system32 children
            # minus kernel/boot modules, plus the x86 winsxs assemblies.
            if(_wow64_dest MATCHES "^reactos/system32/([^/]+)$")
                string(TOLOWER "${CMAKE_MATCH_1}" _wow64_name)
                if(_wow64_name MATCHES "\\.sys$" OR
                   _wow64_name MATCHES "^ntoskrnl\\.exe$" OR
                   _wow64_name MATCHES "^ntkrnl.*\\.exe$" OR
                   _wow64_name MATCHES "^hal.*\\.dll$" OR
                   _wow64_name MATCHES "^kd.*\\.dll$" OR
                   _wow64_name STREQUAL "bootvid.dll" OR
                   _wow64_name STREQUAL "drvmain.sdb")
                    continue()
                endif()
            elseif(_wow64_dest MATCHES "^reactos/bin/")
                # 32-bit rostests; kernel-mode test drivers stay native-only.
                if(_wow64_dest MATCHES "\\.sys$")
                    continue()
                endif()
            elseif(NOT _wow64_dest MATCHES "^reactos/winsxs/")
                continue()
            endif()
            # Only outputs of the guest build need (and can) be built; files
            # taken straight from the source tree are used as-is.
            string(FIND "${_wow64_src}" "${REACTOS_WOW64_GUEST_DIR}/" _wow64_inbuild)
            if(NOT _wow64_inbuild EQUAL 0)
                continue()
            endif()
            file(RELATIVE_PATH _wow64_rel "${REACTOS_WOW64_GUEST_DIR}" "${_wow64_src}")
            list(APPEND _wow64_payload "${_wow64_rel}")
        endforeach()
        list(REMOVE_DUPLICATES _wow64_payload)
        list(LENGTH _wow64_payload _wow64_count)
        if(_wow64_count EQUAL 0)
            message(FATAL_ERROR "WoW64 guest LiveCD list contains no payload outputs")
        endif()
        message(STATUS "WoW64: guest tree ready, ${_wow64_count} payload files build with the wow64_guest target")
        # Batched to keep each command line comfortably under the Windows 32k
        # limit; Ninja accepts output paths as build goals. Declaring the
        # payload as BYPRODUCTS gives the host Ninja a producing rule for
        # them, so wow64.cab can list them as file-level dependencies before
        # the first guest build has run.
        set(_wow64_refresh_cmds "")
        set(_wow64_byproducts "")
        set(_wow64_ofs 0)
        while(_wow64_ofs LESS _wow64_count)
            list(SUBLIST _wow64_payload ${_wow64_ofs} 100 _wow64_batch)
            list(APPEND _wow64_refresh_cmds
                 COMMAND ${_wow64_env} ${CMAKE_COMMAND} --build ${REACTOS_WOW64_GUEST_DIR} --target ${_wow64_batch})
            math(EXPR _wow64_ofs "${_wow64_ofs} + 100")
        endwhile()
        foreach(_wow64_rel ${_wow64_payload})
            list(APPEND _wow64_byproducts "${REACTOS_WOW64_GUEST_DIR}/${_wow64_rel}")
        endforeach()
        add_custom_target(wow64_guest
            ${_wow64_refresh_cmds}
            BYPRODUCTS ${_wow64_byproducts}
            COMMENT "Building WoW64 guest payload (the first build takes a while)"
            USES_TERMINAL)
    endif()

    # dll/directx/wine/* is configured long before sdk/lib/vkd3d, so it cannot
    # wait for that directory to publish VKD3D_INCLUDE_DIRS.  The value is a
    # pair of fixed source-tree paths, so define it here, once, where every
    # consumer can see it.  (It used to be set only in sdk/lib/vkd3d as a cache
    # variable, which made a *re*configure of an existing build tree work while
    # a fresh one silently dropped the include path -- so the failure only ever
    # showed up on CI.)
    set(VKD3D_INCLUDE_DIRS
        ${REACTOS_SOURCE_DIR}/sdk/lib/vkd3d/include
        ${REACTOS_SOURCE_DIR}/sdk/lib/vkd3d/include/private)

    include(sdk/cmake/PortSources.cmake)

    # Migrate old caches before configuring the Bluetooth firmware, DLLs and drivers.
    set(_bluetooth_default ON)
    if(DEFINED LIBERNT_BLUETOOTH)
        set(_bluetooth_default "${LIBERNT_BLUETOOTH}")
        unset(LIBERNT_BLUETOOTH CACHE)
    endif()
    option(BLUETOOTH "Build the Bluetooth USB, radio, Classic and LE profiles (OFF selects FreeBT)" "${_bluetooth_default}")
    unset(_bluetooth_default)

    #begin with boot so reactos_cab target is defined before all other modules
    add_subdirectory(boot)
    # UMDF follows the x64 26100 binaries and has no 32-bit layouts yet
    if(ARCH STREQUAL "amd64" OR ARCH STREQUAL "arm64")
        set(REACTOS_UMDF TRUE)
    endif()
    option(ENABLE_WIFICX "Build WiFiCx with NetAdapterCx 2.6" OFF)
    if(ENABLE_WIFICX AND NOT (ARCH STREQUAL "amd64" OR ARCH STREQUAL "arm64"))
        message(FATAL_ERROR "NetAdapterCx 2.6 requires AMD64 or ARM64")
    endif()

    add_subdirectory(base)
    add_subdirectory(dll)
    if(ENABLE_FEX_ARM64EC)
        include(submodules/fex.cmake)
    endif()
    add_subdirectory(drivers)
    add_subdirectory(hal)
    add_subdirectory(sdk/lib)
    add_subdirectory(media)
    add_subdirectory(modules)
    add_subdirectory(ntoskrnl)
    add_subdirectory(subsystems)
    add_subdirectory(sdk/tools/wpp)
    add_subdirectory(win32ss)

    # Optional: CTest entries that run kmtest/rostests in a VM (rostest.py).
    # Off by default; the emulator is a runtime, not a build, dependency.
    option(ENABLE_ROSTEST_CTEST "Register CTest entries that run kmtest/rostests in a VM" OFF)
    if(ENABLE_ROSTEST_CTEST)
        enable_testing()
        add_subdirectory(sdk/tools/rostest)
    endif()

    # Write the per-image INF copies, now that every file of the image is known
    reactos_image_finalize()

    # Create the registry hives
    create_registry_hives()

    # Create {bootcd, bootcdregtest, livecd}.lst
    create_iso_lists()

    file(MAKE_DIRECTORY ${REACTOS_BINARY_DIR}/sdk/include/reactos)

    add_dependency_footer()
endif()
