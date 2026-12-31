
# Show a note about ccache build
if(ENABLE_CCACHE)
    message("-- Enabling ccache build - done")
    set(CMAKE_C_USE_RESPONSE_FILE_FOR_INCLUDES OFF)
    set(CMAKE_CXX_USE_RESPONSE_FILE_FOR_INCLUDES OFF)
endif()

# PDB style debug info
if(NOT DEFINED SEPARATE_DBG)
    set(SEPARATE_DBG FALSE)
endif()

# Dwarf based builds (no rsym)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(NO_ROSSYM TRUE)
elseif(NOT ARCH STREQUAL "i386")
    set(NO_ROSSYM TRUE)
elseif(NOT DEFINED NO_ROSSYM)
    set(NO_ROSSYM FALSE)
endif()

if(NOT DEFINED USE_PSEH3)
    set(USE_PSEH3 1)
endif()

if(USE_PSEH3)
    add_definitions(-D_USE_PSEH3=1)
endif()

if(NOT DEFINED USE_DUMMY_PSEH)
    set(USE_DUMMY_PSEH 0)
endif()

if(USE_DUMMY_PSEH)
    add_definitions(-D_USE_DUMMY_PSEH=1)
endif()

if(STACK_PROTECTOR)
    add_compile_options(-fstack-protector-strong)
endif()

# Compiler Core
# note: -fno-common is default since GCC 10
add_compile_options(-pipe -fms-extensions -fno-strict-aliasing -fno-common)

# A long double is 64 bits. Clang's aarch64 Windows target already uses this
# ABI and rejects the x86-specific command-line option.
if(NOT ARCH STREQUAL "arm64")
    add_compile_options(-mlong-double-64)
endif()

# Prevent GCC from searching any of the default directories.
# The case for C++ is handled through the reactos_c++ INTERFACE library
add_compile_options("$<$<NOT:$<COMPILE_LANGUAGE:CXX>>:-nostdinc>")


if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-fno-aggressive-loop-optimizations)
    # GCC 14+ made -Wincompatible-pointer-types and -Wint-conversion hard errors.
    # Demote them back to warnings for compatibility with older C code.
    if(CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 14)
        add_compile_options(-Wno-error=incompatible-pointer-types -Wno-error=int-conversion)
    endif()
    if (DBG)
        add_compile_options("$<$<COMPILE_LANGUAGE:C>:-Wold-style-declaration>")
    endif()

    # The built-in strdup must not get NULL, so GCC drops NULL checks of the
    # argument after the call. The function of Windows accepts NULL.
    add_compile_options(-fno-builtin-strdup)

    # Disable all math intrinsics. The reason is that these are implicitly declared
    # extern by GCC, which causes inline functions to generate global symbols.
    # And since GCC is retarded, these symbols are not marked as weak, so they
    # conflict with each other in multiple compilation units.
    add_compile_options(-fno-builtin-acosf)
    add_compile_options(-fno-builtin-acosl)
    add_compile_options(-fno-builtin-asinf)
    add_compile_options(-fno-builtin-asinl)
    add_compile_options(-fno-builtin-atan2f)
    add_compile_options(-fno-builtin-atan2l)
    add_compile_options(-fno-builtin-atanf)
    add_compile_options(-fno-builtin-atanl)
    add_compile_options(-fno-builtin-ceilf)
    add_compile_options(-fno-builtin-ceill)
    add_compile_options(-fno-builtin-coshf)
    add_compile_options(-fno-builtin-coshl)
    add_compile_options(-fno-builtin-cosf)
    add_compile_options(-fno-builtin-cosl)
    add_compile_options(-fno-builtin-expf)
    add_compile_options(-fno-builtin-expl)
    add_compile_options(-fno-builtin-fabsf)
    add_compile_options(-fno-builtin-fabsl)
    add_compile_options(-fno-builtin-floorf)
    add_compile_options(-fno-builtin-floorl)
    add_compile_options(-fno-builtin-fmodf)
    add_compile_options(-fno-builtin-fmodl)
    add_compile_options(-fno-builtin-frexpf)
    add_compile_options(-fno-builtin-frexpl)
    add_compile_options(-fno-builtin-hypotf)
    add_compile_options(-fno-builtin-hypotl)
    add_compile_options(-fno-builtin-ldexpf)
    add_compile_options(-fno-builtin-ldexpl)
    add_compile_options(-fno-builtin-logf)
    add_compile_options(-fno-builtin-logl)
    add_compile_options(-fno-builtin-log10f)
    add_compile_options(-fno-builtin-log10l)
    add_compile_options(-fno-builtin-modff)
    add_compile_options(-fno-builtin-modfl)
    add_compile_options(-fno-builtin-powf)
    add_compile_options(-fno-builtin-powl)
    add_compile_options(-fno-builtin-sinhf)
    add_compile_options(-fno-builtin-sinhl)
    add_compile_options(-fno-builtin-sinf)
    add_compile_options(-fno-builtin-sinl)
    add_compile_options(-fno-builtin-sqrtf)
    add_compile_options(-fno-builtin-sqrtl)
    add_compile_options(-fno-builtin-tanhf)
    add_compile_options(-fno-builtin-tanhl)
    add_compile_options(-fno-builtin-tanf)
    add_compile_options(-fno-builtin-tanl)
    add_compile_options(-fno-builtin-feraiseexcept)
    add_compile_options(-fno-builtin-feupdateenv)

    if(CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 11)
        add_compile_options(-fno-builtin-ceil)
        add_compile_options(-fno-builtin-ceilf)
        add_compile_options(-fno-builtin-cos)
        add_compile_options(-fno-builtin-floor)
        add_compile_options(-fno-builtin-floorf)
        add_compile_options(-fno-builtin-pow)
        add_compile_options(-fno-builtin-sin)
        add_compile_options(-fno-builtin-sincos)
        add_compile_options(-fno-builtin-sqrt)
        add_compile_options(-fno-builtin-sqrtf)
    endif()
    if(CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 13)
        add_compile_options(-fno-builtin-erf)
        add_compile_options(-fno-builtin-erff)
        add_compile_options(-fno-builtin-execv)
        add_compile_options(-fno-builtin-execve)
        add_compile_options(-fno-builtin-execvp)
    endif()

elseif(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    add_compile_options(-fno-associative-math)

    if(CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 12.0)
        # disable "libcall optimization"
        # see https://mudongliang.github.io/2020/12/02/undefined-reference-to-stpcpy.html
        add_compile_options(-fno-builtin-stpcpy)
    endif()

    if(ARCH STREQUAL "arm64")
        # With native SEH, clang turns recognized mem* calls into LLVM
        # intrinsics whose late libcall expansion is not covered by the
        # __try scope tables, so a fault inside e.g.
        # __try { RtlCopyMemory(UserBuffer, ...) } bypasses the __except
        # and becomes an unhandled exception. Keep these as plain calls
        # so they get a proper SEH scope.
        add_compile_options(-fno-builtin-memcpy)
        add_compile_options(-fno-builtin-memmove)
        add_compile_options(-fno-builtin-memset)
        add_compile_options(-fno-builtin-memcmp)
    endif()

    set(CMAKE_LINK_DEF_FILE_FLAG "")
    set(CMAKE_STATIC_LIBRARY_SUFFIX ".a")
    set(CMAKE_LINK_LIBRARY_SUFFIX "")
    set(CMAKE_CREATE_WIN32_EXE "")
    set(CMAKE_C_COMPILE_OPTIONS_PIC "")
    set(CMAKE_CXX_COMPILE_OPTIONS_PIC "")
    set(CMAKE_C_COMPILE_OPTIONS_PIE "")
    set(CMAKE_CXX_COMPILE_OPTIONS_PIE "")
    set(CMAKE_ASM_FLAGS_DEBUG "")
    set(CMAKE_C_FLAGS_DEBUG "")
    set(CMAKE_CXX_FLAGS_DEBUG "")
endif()

# Debugging
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    if(SEPARATE_DBG)
        add_compile_options(-gdwarf-2 -ggdb)
    else()
        add_compile_options(-gdwarf-2 -gstrict-dwarf)
        if(NOT CMAKE_C_COMPILER_ID STREQUAL Clang)
            add_compile_options(-femit-struct-debug-detailed=none -feliminate-unused-debug-symbols)
        endif()
    endif()
endif()

# Tuning
add_compile_options(-march=${OARCH} -mtune=${TUNE})

# Warnings, errors
option(ENABLE_WERROR "Treat compilation warnings as errors" ON)
if(ENABLE_WERROR AND
   NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" AND
   NOT ARCH STREQUAL "amd64" AND
   NOT CMAKE_BUILD_TYPE STREQUAL "Release" AND
   NOT CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo" AND
   NOT CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
    add_compile_options(-Werror)
endif()

add_compile_options(-Wall -Wpointer-arith)

# Disable some overzealous warnings
add_compile_options(
    -Wno-char-subscripts
    -Wno-multichar
    -Wno-unused-value
    -Wno-unused-const-variable
    -Wno-unused-local-typedefs
    -Wno-deprecated
    -Wno-unused-result # FIXME To be removed when CORE-17637 is resolved
    -Wno-format
    -Wno-maybe-uninitialized
    -Wno-nonnull-compare
    # GCC 16 diagnoses many more set-but-unused variables; Release already
    # suppressed this globally, extend it to all build types so a fresh
    # -Werror Debug build survives current toolchains.
    -Wno-unused-but-set-variable
)

if(ARCH STREQUAL "arm")
    add_compile_options(-Wno-attributes)
endif()

if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(
        -Wno-unknown-pragmas
    )
elseif(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:-Wno-microsoft>")
    add_compile_options(
        -Wno-pragma-pack
        -Wno-unknown-warning-option
    )
endif()

# Optimizations
# FIXME: Revisit this to see if we even need these levels
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O2 -DNDEBUG=)
    add_compile_options(-Wno-unused-variable)
    add_compile_options(-Wno-unused-but-set-variable)
else()
    if(OPTIMIZE STREQUAL "1")
        add_compile_options(-Os)
        if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
            add_compile_options(-ftracer)
        endif()
    elseif(OPTIMIZE STREQUAL "2")
        add_compile_options(-Os)
    elseif(OPTIMIZE STREQUAL "3")
        add_compile_options(-Og)
    elseif(OPTIMIZE STREQUAL "4")
        add_compile_options(-O1)
    elseif(OPTIMIZE STREQUAL "5")
        add_compile_options(-O2)
    elseif(OPTIMIZE STREQUAL "6")
        add_compile_options(-O3)
    elseif(OPTIMIZE STREQUAL "7")
        add_compile_options(-Ofast)
    endif()
endif()

# Link-time code generation
if(LTCG)
    add_compile_options(-flto -fno-fat-lto-objects)
endif()

if(ARCH STREQUAL "i386")
    add_compile_options(-fno-optimize-sibling-calls -fno-omit-frame-pointer -mstackrealign)
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        add_compile_options(-mpreferred-stack-boundary=3 -fno-set-stack-executable)
    endif()
    # FIXME: this doesn't work. CMAKE_BUILD_TYPE is always "Debug"
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_compile_options(-momit-leaf-frame-pointer)
    endif()
elseif(ARCH STREQUAL "amd64")
    if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-mpreferred-stack-boundary=4)
    endif()
elseif(ARCH STREQUAL "arm64")
    # The Windows ARM64 ABI requires x29 to point at the {x29, x30} frame
    # record of every non-leaf function (fast stack walks, RtlWalkFrameChain).
    # Clang omits frame records by default for aarch64-windows.
    add_compile_options(-mstrict-align -fno-omit-frame-pointer)
endif()

# Other
if(ARCH STREQUAL "amd64")
    add_compile_options(-mcx16) # Generate CMPXCHG16
    add_definitions(-U_X86_ -UWIN32)
elseif(ARCH STREQUAL "arm")
    add_definitions(-U_UNICODE -UUNICODE)
    add_definitions(-D__MSVCRT__) # DUBIOUS
endif()

# ARM64 has no PSEH backend; Clang provides real __try/__except, so use it.
if(ARCH STREQUAL "arm64" AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
    add_definitions(-D_USE_NATIVE_SEH=1)
    # By default Clang only considers call instructions as potentially
    # throwing, so a plain memory access inside __try gets no scope-table
    # entry and a hardware fault there is never matched to its __except.
    # Async-exception semantics (MSVC /EHa) put every faulting instruction
    # in scope. The driver does not forward the flag for mingw targets, so
    # pass it at the cc1 level. C only: combining it with C++ exceptions
    # crashes the clang frontend (and C++ SEH users keep call coverage).
    # Byte-compressed jump tables are sized before the async-EH expansion
    # and their 8-bit offsets can overflow ("value evaluated as N is out of
    # range" at assembly time), so keep jump table entries word-sized.
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:-Xclang;-fasync-exceptions;-mllvm;-aarch64-enable-compress-jump-tables=false>")
endif()

# Fix build with GLIBCXX + our c++ headers
add_definitions(-D_GLIBCXX_HAVE_BROKEN_VSWPRINTF)

# Fix build with UCRT headers
add_definitions(-D_CRT_SUPPRESS_RESTRICT)

# Alternative arch name
if(ARCH STREQUAL "amd64")
    set(ARCH2 x86_64)
else()
    set(ARCH2 ${ARCH})
endif()

if(SEPARATE_DBG)
    # PDB style debug puts all dwarf debug info in a separate dbg file
    message(STATUS "Building separate debug symbols")
    file(MAKE_DIRECTORY ${REACTOS_BINARY_DIR}/symbols)
    if(CMAKE_GENERATOR STREQUAL "Ninja")
        # Those variables seems to be set but empty in newer CMake versions
        # and Ninja generator relies on them to generate PDB name, so unset them.
        unset(MSVC_C_ARCHITECTURE_ID)
        unset(MSVC_CXX_ARCHITECTURE_ID)
        set(CMAKE_DEBUG_SYMBOL_SUFFIX "")
        set(SYMBOL_FILE <TARGET_PDB>)
    else()
        set(SYMBOL_FILE <TARGET>)
    endif()

    if (NOT NO_ROSSYM)
        get_target_property(RSYM native-rsym IMPORTED_LOCATION)
        set(strip_debug "${RSYM} -s ${REACTOS_SOURCE_DIR} <TARGET> <TARGET>")
    else()
        set(strip_debug "${CMAKE_STRIP} --strip-debug <TARGET>")
    endif()

    set(CMAKE_C_LINK_EXECUTABLE
        "<CMAKE_C_COMPILER> -Wl,--start-group <CMAKE_C_LINK_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${CMAKE_STRIP} --only-keep-debug <TARGET> -o ${REACTOS_BINARY_DIR}/symbols/${SYMBOL_FILE}"
        ${strip_debug})
    set(CMAKE_CXX_LINK_EXECUTABLE
        "<CMAKE_CXX_COMPILER> -Wl,--start-group <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${CMAKE_STRIP} --only-keep-debug <TARGET> -o ${REACTOS_BINARY_DIR}/symbols/${SYMBOL_FILE}"
        ${strip_debug})
    set(CMAKE_C_CREATE_SHARED_LIBRARY
        "<CMAKE_C_COMPILER> -Wl,--start-group <CMAKE_SHARED_LIBRARY_C_FLAGS> <LINK_FLAGS> <CMAKE_SHARED_LIBRARY_CREATE_C_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${CMAKE_STRIP} --only-keep-debug <TARGET> -o ${REACTOS_BINARY_DIR}/symbols/${SYMBOL_FILE}"
        ${strip_debug})
    set(CMAKE_CXX_CREATE_SHARED_LIBRARY
        "<CMAKE_CXX_COMPILER> -Wl,--start-group <CMAKE_SHARED_LIBRARY_CXX_FLAGS> <LINK_FLAGS> <CMAKE_SHARED_LIBRARY_CREATE_CXX_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${CMAKE_STRIP} --only-keep-debug <TARGET> -o ${REACTOS_BINARY_DIR}/symbols/${SYMBOL_FILE}"
        ${strip_debug})
    set(CMAKE_RC_CREATE_SHARED_LIBRARY
        "<CMAKE_C_COMPILER> -shared -Wl,--start-group <CMAKE_SHARED_LIBRARY_C_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${CMAKE_STRIP} --only-keep-debug <TARGET> -o ${REACTOS_BINARY_DIR}/symbols/${SYMBOL_FILE}"
        ${strip_debug})
elseif(NO_ROSSYM)
    # Dwarf-based build
    message(STATUS "Generating a dwarf-based build (no rsym)")
    set(CMAKE_C_LINK_EXECUTABLE "<CMAKE_C_COMPILER> -Wl,--start-group ${CMAKE_C_FLAGS} <CMAKE_C_LINK_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group")
    set(CMAKE_CXX_LINK_EXECUTABLE "<CMAKE_CXX_COMPILER> -Wl,--start-group ${CMAKE_CXX_FLAGS} <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group")
    set(CMAKE_C_CREATE_SHARED_LIBRARY "<CMAKE_C_COMPILER> -Wl,--start-group ${CMAKE_C_FLAGS} <CMAKE_SHARED_LIBRARY_C_FLAGS> <LINK_FLAGS> <CMAKE_SHARED_LIBRARY_CREATE_C_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group")
    set(CMAKE_CXX_CREATE_SHARED_LIBRARY "<CMAKE_CXX_COMPILER> -Wl,--start-group ${CMAKE_CXX_FLAGS} <CMAKE_SHARED_LIBRARY_CXX_FLAGS> <LINK_FLAGS> <CMAKE_SHARED_LIBRARY_CREATE_CXX_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group")
    set(CMAKE_RC_CREATE_SHARED_LIBRARY "<CMAKE_C_COMPILER> -shared -Wl,--start-group ${CMAKE_C_FLAGS} <CMAKE_SHARED_LIBRARY_C_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group")
else()
    # Normal rsym build
    get_target_property(RSYM native-rsym IMPORTED_LOCATION)

    set(CMAKE_C_LINK_EXECUTABLE
        "<CMAKE_C_COMPILER> -Wl,--start-group ${CMAKE_C_FLAGS} <CMAKE_C_LINK_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${RSYM} -s ${REACTOS_SOURCE_DIR} <TARGET> <TARGET>")
    set(CMAKE_CXX_LINK_EXECUTABLE
        "<CMAKE_CXX_COMPILER> -Wl,--start-group ${CMAKE_CXX_FLAGS} <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${RSYM} -s ${REACTOS_SOURCE_DIR} <TARGET> <TARGET>")
    set(CMAKE_C_CREATE_SHARED_LIBRARY
        "<CMAKE_C_COMPILER> -Wl,--start-group ${CMAKE_C_FLAGS} <CMAKE_SHARED_LIBRARY_C_FLAGS> <LINK_FLAGS> <CMAKE_SHARED_LIBRARY_CREATE_C_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${RSYM} -s ${REACTOS_SOURCE_DIR} <TARGET> <TARGET>")
    set(CMAKE_CXX_CREATE_SHARED_LIBRARY
        "<CMAKE_CXX_COMPILER> -Wl,--start-group ${CMAKE_CXX_FLAGS} <CMAKE_SHARED_LIBRARY_CXX_FLAGS> <LINK_FLAGS> <CMAKE_SHARED_LIBRARY_CREATE_CXX_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group"
        "${RSYM} -s ${REACTOS_SOURCE_DIR} <TARGET> <TARGET>")
    set(CMAKE_RC_CREATE_SHARED_LIBRARY
        "<CMAKE_C_COMPILER> -shared -Wl,--start-group ${CMAKE_C_FLAGS} <CMAKE_SHARED_LIBRARY_C_FLAGS> <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> -Wl,--end-group")
endif()

set(CMAKE_C_CREATE_SHARED_MODULE ${CMAKE_C_CREATE_SHARED_LIBRARY})
set(CMAKE_CXX_CREATE_SHARED_MODULE ${CMAKE_CXX_CREATE_SHARED_LIBRARY})
set(CMAKE_RC_CREATE_SHARED_MODULE ${CMAKE_RC_CREATE_SHARED_LIBRARY})

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS_INIT} -Wl,--disable-stdcall-fixup,--gc-sections")
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS_INIT} -Wl,--disable-stdcall-fixup")
set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS_INIT} -Wl,--disable-stdcall-fixup")

set(CMAKE_C_COMPILE_OBJECT "<CMAKE_C_COMPILER> <DEFINES> ${_compress_debug_sections_flag} <INCLUDES> <FLAGS> -o <OBJECT> -c <SOURCE>")
# FIXME: Once the GCC toolchain bugs are fixed, add _compress_debug_sections_flag to CXX too
if(ARCH STREQUAL "arm64" AND DEFINED LLVM_MINGW_LIBCXX_INCLUDE)
    # libc++'s headers must be searched before ReactOS' own C headers, otherwise
    # <cstddef> & co. pick up sdk/include/crt/stddef.h instead of libc++'s
    # wrapper and abort. The <INCLUDES> slot (the project include directories)
    # comes before <FLAGS>, so neither add_compile_options nor CMAKE_CXX_FLAGS
    # can win the ordering; inject the libc++ -I into the compile rule itself,
    # ahead of <INCLUDES>. It only holds the C++ standard library and so does
    # not shadow any ReactOS header. -nostdinc++ keeps Clang from treating the
    # directory as its standard library path, which would demote it behind the
    # user includes; libc++'s C wrappers then include_next ReactOS' CRT headers.
    set(CMAKE_CXX_COMPILE_OBJECT "<CMAKE_CXX_COMPILER> -nostdinc++ -I${LLVM_MINGW_LIBCXX_INCLUDE} <DEFINES> <INCLUDES> <FLAGS> -o <OBJECT> -c <SOURCE>")
else()
    set(CMAKE_CXX_COMPILE_OBJECT "<CMAKE_CXX_COMPILER> <DEFINES> <INCLUDES> <FLAGS> -o <OBJECT> -c <SOURCE>")
endif()
set(CMAKE_ASM_COMPILE_OBJECT "<CMAKE_ASM_COMPILER> ${_compress_debug_sections_flag} -x assembler-with-cpp -o <OBJECT> -I${REACTOS_SOURCE_DIR}/sdk/include/asm -I${REACTOS_BINARY_DIR}/sdk/include/asm <INCLUDES> <FLAGS> <DEFINES> -D__ASM__ -c <SOURCE>")

set(CMAKE_RC_COMPILE_OBJECT "<CMAKE_RC_COMPILER> -O coff <INCLUDES> <FLAGS> -DRC_INVOKED -D__WIN32__=1 -D__FLAT__=1 ${I18N_DEFS} <DEFINES> <SOURCE> <OBJECT>")

if (CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(RC_PREPROCESSOR_TARGET "--preprocessor-arg=--target=${CMAKE_C_COMPILER_TARGET}")
else()
    set(RC_PREPROCESSOR_TARGET "")
endif()

# We have to pass args to windres. one... by... one...
set(CMAKE_DEPFILE_FLAGS_RC "--preprocessor=\"${CMAKE_C_COMPILER}\" ${RC_PREPROCESSOR_TARGET} --preprocessor-arg=-E --preprocessor-arg=-nostdinc --preprocessor-arg=-xc-header --preprocessor-arg=-MMD --preprocessor-arg=-MF --preprocessor-arg=<DEPFILE> --preprocessor-arg=-MT --preprocessor-arg=<OBJECT>")

# Optional 3rd parameter: stdcall stack bytes
function(set_entrypoint MODULE ENTRYPOINT)
    if(${ENTRYPOINT} STREQUAL "0")
        if(ARCH STREQUAL "arm64")
            target_link_options(${MODULE} PRIVATE "-Wl,--entry=")
        else()
            target_link_options(${MODULE} PRIVATE "-Wl,-entry,0")
        endif()
    elseif(ARCH STREQUAL "i386")
        set(_entrysymbol _${ENTRYPOINT})
        if(${ARGC} GREATER 2)
            set(_entrysymbol ${_entrysymbol}@${ARGV2})
        endif()
        target_link_options(${MODULE} PRIVATE "-Wl,-entry,${_entrysymbol}")
    else()
        target_link_options(${MODULE} PRIVATE "-Wl,-entry,${ENTRYPOINT}")
    endif()
endfunction()

function(set_subsystem MODULE SUBSYSTEM)
    target_link_options(${MODULE} PRIVATE "-Wl,--subsystem,${SUBSYSTEM}:5.01")
endfunction()

function(set_image_base MODULE IMAGE_BASE)
    target_link_options(${MODULE} PRIVATE "-Wl,--image-base,${IMAGE_BASE}")
endfunction()

function(set_module_type_toolchain MODULE TYPE)
    # Set the PE image version numbers from the NT OS version ReactOS is based on
    target_link_options(${MODULE} PRIVATE
        -Wl,--major-image-version,${_NT_MAJOR} -Wl,--minor-image-version,0${_NT_MINOR} -Wl,--major-os-version,${_NT_MAJOR} -Wl,--minor-os-version,0${_NT_MINOR})

    if(TYPE IN_LIST KERNEL_MODULE_TYPES)
        # "kmdfdriver" is treated the same way as "wdmdriver" in toolchain-specific set_module_type
        if(${TYPE} STREQUAL "kmdfdriver")
            set(TYPE "wdmdriver")
        endif()

        target_link_options(${MODULE} PRIVATE -Wl,--exclude-all-symbols,-file-alignment=0x1000,-section-alignment=0x1000)

        if(${TYPE} STREQUAL "wdmdriver" AND NOT (ARCH STREQUAL "arm64" AND CMAKE_C_COMPILER_ID STREQUAL "Clang"))
            target_link_options(${MODULE} PRIVATE "-Wl,--wdmdriver")
        endif()

        # Place INIT &.rsrc section at the tail of the module, before .reloc.
        # lld-link's MinGW/COFF frontend used for ARM64 does not support GNU
        # linker scripts.
        if(NOT (ARCH STREQUAL "arm64" AND CMAKE_C_COMPILER_ID STREQUAL "Clang"))
            add_linker_script(${MODULE} ${REACTOS_SOURCE_DIR}/sdk/cmake/init-section.lds)
        endif()

        # Fixup section characteristics
        #  - Remove flags that LD overzealously puts (alignment flag, Initialized flags for code sections)
        #  - INIT section is made discardable
        #  - .rsrc is made read-only and discardable
        #  - PAGE sections and non-kernel-DLL .edata sections are made pageable.
        add_custom_command(TARGET ${MODULE} POST_BUILD
            COMMAND native-pefixup --${TYPE} $<TARGET_FILE:${MODULE}>)

        # Believe it or not, cmake doesn't do that
        set_property(TARGET ${MODULE} APPEND PROPERTY LINK_DEPENDS $<TARGET_PROPERTY:native-pefixup,IMPORTED_LOCATION>)
    endif()
endfunction()

function(add_delay_importlibs _module)
    get_target_property(_module_type ${_module} TYPE)
    if(_module_type STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR "Cannot add delay imports to a static library")
    endif()
    foreach(_lib ${ARGN})
        get_filename_component(_basename "${_lib}" NAME_WE)
        if(ARCH STREQUAL "arm64")
            # llvm-dlltool cannot create delay-load import libraries, so link
            # the regular import library and have LLD turn its imports into
            # delay-loads (resolved through delayimp's __delayLoadHelper2).
            get_filename_component(_ext "${_lib}" EXT)
            if(NOT _ext)
                set(_ext ".dll")
            endif()
            target_link_libraries(${_module} lib${_basename})
            target_link_options(${_module} PRIVATE "LINKER:--delayload=${_basename}${_ext}")
        else()
            target_link_libraries(${_module} lib${_basename}_delayed)
        endif()
    endforeach()
    target_link_libraries(${_module} delayimp)
endfunction()

if(NOT ARCH STREQUAL "i386")
    set(DECO_OPTION "-@")
endif()

function(fixup_load_config _target)
    add_custom_command(TARGET ${_target} POST_BUILD
        COMMAND native-pefixup --loadconfig "$<TARGET_FILE:${_target}>"
        COMMENT "Patching in LOAD_CONFIG"
        DEPENDS native-pefixup)
endfunction()

function(generate_import_lib _libname _dllname _spec_file __version_arg __dbg_arg)
    set(_def_file ${CMAKE_CURRENT_BINARY_DIR}/${_libname}_implib.def)

    # Generate the def for the import lib
    get_filename_component(_spec_file ${_spec_file} ABSOLUTE)
    add_custom_command(
        OUTPUT ${_def_file}
        COMMAND native-spec2def ${__version_arg} ${__dbg_arg} -n=${_dllname} -a=${ARCH2} ${ARGN} --implib -d=${_def_file} ${_spec_file}
        DEPENDS ${_spec_file} native-spec2def)

    # With this, we let DLLTOOL create an import library
    # Note: previously we re-archived the import library created by dlltool into
    # a thin archive ('ar crT'). This is broken with binutils 2.40+ (bug #31614)
    # and leads to a linker crash. The new method of using an IMPORTED library
    # avoids this. It does no longer allow to embed new object files into the
    # import libraries, but this is replaced by linking the additinal libraries
    # to the import library.
    set(LIBRARY_PRIVATE_DIR ${CMAKE_CURRENT_BINARY_DIR}${CMAKE_FILES_DIRECTORY}/${_libname}.dir)
    add_custom_command(
        OUTPUT ${LIBRARY_PRIVATE_DIR}/${_libname}.a
        # ar just puts stuff into the archive, without looking twice. Just delete the lib, we're going to rebuild it anyway
        COMMAND ${CMAKE_COMMAND} -E rm -f ${LIBRARY_PRIVATE_DIR}/${_libname}.a
        COMMAND ${CMAKE_DLLTOOL} -d ${_def_file} -k -l ${_libname}.a -t ${_libname}
        DEPENDS ${_def_file}
        WORKING_DIRECTORY ${LIBRARY_PRIVATE_DIR})

    # Create a custom target for the import library generation
    add_custom_target(${_libname}_implib_target DEPENDS ${LIBRARY_PRIVATE_DIR}/${_libname}.a)

    # Create an IMPORTED library that references the dlltool output
    _add_library(${_libname} STATIC IMPORTED GLOBAL)
    set_target_properties(${_libname} PROPERTIES IMPORTED_LOCATION ${LIBRARY_PRIVATE_DIR}/${_libname}.a)
    add_dependencies(${_libname} ${_libname}_implib_target)

    # Do the same with delay-import libs
    set(LIBRARY_PRIVATE_DIR ${CMAKE_CURRENT_BINARY_DIR}${CMAKE_FILES_DIRECTORY}/${_libname}_delayed.dir)
    add_custom_command(
        OUTPUT ${LIBRARY_PRIVATE_DIR}/${_libname}_delayed.a
        # ar just puts stuff into the archive, without looking twice. Just delete the lib, we're going to rebuild it anyway
        COMMAND ${CMAKE_COMMAND} -E rm -f ${LIBRARY_PRIVATE_DIR}/${_libname}_delayed.a
        COMMAND ${CMAKE_DLLTOOL} --def ${_def_file} --kill-at --output-delaylib=${_libname}_delayed.a -t ${_libname}_delayed
        DEPENDS ${_def_file}
        WORKING_DIRECTORY ${LIBRARY_PRIVATE_DIR})

    # Create a custom target for the delay-import library generation
    add_custom_target(${_libname}_delayed_implib_target DEPENDS ${LIBRARY_PRIVATE_DIR}/${_libname}_delayed.a)

    # Create an IMPORTED library for delay-import
    _add_library(${_libname}_delayed STATIC IMPORTED GLOBAL)
    set_target_properties(${_libname}_delayed PROPERTIES IMPORTED_LOCATION ${LIBRARY_PRIVATE_DIR}/${_libname}_delayed.a)
    add_dependencies(${_libname}_delayed ${_libname}_delayed_implib_target)
endfunction()

function(spec2def _dllname _spec_file)
    cmake_parse_arguments(__spec2def "ADD_IMPORTLIB;NO_PRIVATE_WARNINGS;WITH_RELAY;WITH_DBG;NO_DBG" "VERSION" "" ${ARGN})

    # Error out on anything else than spec
    if(NOT ${_spec_file} MATCHES ".*\\.spec")
        message(FATAL_ERROR "spec2def only takes spec files as input.")
    endif()

    if(__spec2def_WITH_RELAY)
        set(__with_relay_arg "--with-tracing")
    endif()

    if(__spec2def_VERSION)
        set(__version_arg "--version=0x${__spec2def_VERSION}")
    else()
        set(__version_arg "--version=${DLL_EXPORT_VERSION}")
    endif()

    if(__spec2def_WITH_DBG OR (DBG AND NOT __spec2def_NO_DBG))
        set(__dbg_arg "--dbg")
    endif()

    # Get the library basename and the spec file full path
    get_filename_component(_file ${_dllname} NAME_WLE)
    get_filename_component(_spec_file ${_spec_file} ABSOLUTE)

    # Generate exports def and C stubs file for the DLL
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${_file}.def ${CMAKE_CURRENT_BINARY_DIR}/${_file}_stubs.c
        COMMAND native-spec2def -n=${_dllname} -a=${ARCH2} -d=${CMAKE_CURRENT_BINARY_DIR}/${_file}.def -s=${CMAKE_CURRENT_BINARY_DIR}/${_file}_stubs.c ${__with_relay_arg} ${__version_arg} ${__dbg_arg} ${_spec_file}
        DEPENDS ${_spec_file} native-spec2def)

    # Do not use precompiled headers for the stub file
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/${_file}_stubs.c PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

    if(__spec2def_ADD_IMPORTLIB)
        set(_extraflags)
        if(__spec2def_NO_PRIVATE_WARNINGS)
            set(_extraflags --no-private-warnings)
        endif()

        generate_import_lib(lib${_file} ${_dllname} ${_spec_file} ${_extraflags} "${__version_arg}" "${__dbg_arg}")
        target_include_directories(lib${_file} INTERFACE $<TARGET_PROPERTY:${_file},INTERFACE_INCLUDE_DIRECTORIES>)
        target_include_directories(lib${_file}_delayed INTERFACE $<TARGET_PROPERTY:${_file},INTERFACE_INCLUDE_DIRECTORIES>)
    endif()
endfunction()

macro(macro_mc FLAG FILE)
    set(COMMAND_MC ${CMAKE_MC_COMPILER} -u ${FLAG} -b -h ${CMAKE_CURRENT_BINARY_DIR}/ -r ${CMAKE_CURRENT_BINARY_DIR}/ ${FILE})
endmacro()

# PSEH lib, needed with mingw
set(PSEH_LIB "pseh")

function(CreateBootSectorTarget _target_name _asm_file _binary_file _base_address)
    set(_object_file ${_binary_file}.o)

    get_defines(_defines)
    get_includes(_includes)

    add_custom_command(
        OUTPUT ${_object_file}
        COMMAND ${CMAKE_ASM_COMPILER} -x assembler-with-cpp -o ${_object_file} -I${REACTOS_SOURCE_DIR}/sdk/include/asm -I${REACTOS_BINARY_DIR}/sdk/include/asm ${_includes} ${_defines} -D__ASM__ -c ${_asm_file}
        DEPENDS ${_asm_file})

    add_custom_command(
        OUTPUT ${_binary_file}
        COMMAND native-obj2bin ${_object_file} ${_binary_file} ${_base_address}
        # COMMAND objcopy --output-target binary --image-base 0x${_base_address} ${_object_file} ${_binary_file}
        DEPENDS ${_object_file} native-obj2bin)

    set_source_files_properties(${_object_file} ${_binary_file} PROPERTIES GENERATED TRUE)

    add_custom_target(${_target_name} ALL DEPENDS ${_binary_file})
endfunction()

function(allow_warnings __module)
    # We don't allow warnings in trunk, this needs to be reworked. See CORE-6959.
    #target_compile_options(${__module} PRIVATE "-Wno-error")
endfunction()

function(convert_asm_file _source_file _target_file)
    get_filename_component(_source_file_base_name ${_source_file} NAME_WE)
    get_filename_component(_source_file_full_path ${_source_file} ABSOLUTE)
    set(_preprocessed_asm_file ${CMAKE_CURRENT_BINARY_DIR}/${_target_file})
    add_custom_command(
        OUTPUT ${_preprocessed_asm_file}
        COMMAND native-asmpp ${_source_file_full_path} > ${_preprocessed_asm_file}
        DEPENDS native-asmpp ${_source_file_full_path})

endfunction()

function(convert_asm_files)
    foreach(_source_file ${ARGN})
        convert_asm_file(${_source_file} ${_source_file}.s)
    endforeach()
endfunction()

macro(add_asm_files _target)
    foreach(_source_file ${ARGN})
        get_filename_component(_extension ${_source_file} EXT)
        get_filename_component(_source_file_base_name ${_source_file} NAME_WE)
        if (${_extension} STREQUAL ".asm")
            convert_asm_file(${_source_file} ${_source_file}.s)
            list(APPEND ${_target} ${CMAKE_CURRENT_BINARY_DIR}/${_source_file}.s)
        elseif (${_extension} STREQUAL ".inc")
            convert_asm_file(${_source_file} ${_source_file}.h)
            list(APPEND ${_target} ${CMAKE_CURRENT_BINARY_DIR}/${_source_file}.h)
        else()
            list(APPEND ${_target} ${_source_file})
        endif()
    endforeach()
endmacro()

function(add_linker_script _target _linker_script_file)
    get_filename_component(_file_full_path ${_linker_script_file} ABSOLUTE)
    target_link_options(${_target} PRIVATE "-Wl,-T,${_file_full_path}")
    set_property(TARGET ${_target} APPEND PROPERTY LINK_DEPENDS ${_file_full_path})
endfunction()

# Manage our C++ options
# we disable standard includes if we don't use the STL
add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<NOT:$<IN_LIST:cppstl,$<TARGET_PROPERTY:LINK_LIBRARIES>>>>:-nostdinc>")
# we disable RTTI, unless said so
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:$<IF:$<BOOL:$<TARGET_PROPERTY:WITH_CXX_RTTI>>,-frtti,-fno-rtti>>")
# We disable exceptions, unless said so
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:$<IF:$<BOOL:$<TARGET_PROPERTY:WITH_CXX_EXCEPTIONS>>,-fexceptions,-fno-exceptions>>")

# G++ shipped with ROSBE uses sjlj exceptions on i386. Tell Clang it is so
if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND ARCH STREQUAL "i386")
    add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<BOOL:$<TARGET_PROPERTY:WITH_CXX_EXCEPTIONS>>>:-fsjlj-exceptions>")
endif()

# Find default G++ libraries
if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(GXX_EXECUTABLE ${CMAKE_CXX_COMPILER_TARGET}-g++)
else()
    set(GXX_EXECUTABLE ${CMAKE_CXX_COMPILER})
endif()

execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libwinpthread.a OUTPUT_VARIABLE LIBWINPTHREAD_LOCATION)
if(LIBWINPTHREAD_LOCATION MATCHES "mingw32")
    add_library(libwinpthread STATIC IMPORTED)
    string(STRIP ${LIBWINPTHREAD_LOCATION} LIBWINPTHREAD_LOCATION)
    message(STATUS "Using libwinpthread from ${LIBWINPTHREAD_LOCATION}")
    set_target_properties(libwinpthread PROPERTIES IMPORTED_LOCATION ${LIBWINPTHREAD_LOCATION})
    # Some MinGW runtimes call Vista-era kernel32 exports such as GetTickCount64.
    # An appropriate CRT must be linked manually by the final target.
    target_link_libraries(libwinpthread INTERFACE libkernel32_vista libkernel32)
else()
    add_library(libwinpthread INTERFACE)
endif()

add_library(libgcc STATIC IMPORTED)
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libgcc.a OUTPUT_VARIABLE LIBGCC_LOCATION)
string(STRIP ${LIBGCC_LOCATION} LIBGCC_LOCATION)
if(NOT EXISTS "${LIBGCC_LOCATION}" OR LIBGCC_LOCATION STREQUAL "libgcc.a")
    execute_process(COMMAND ${GXX_EXECUTABLE} -print-libgcc-file-name OUTPUT_VARIABLE LIBGCC_LOCATION)
    string(STRIP ${LIBGCC_LOCATION} LIBGCC_LOCATION)
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND ARCH STREQUAL "arm64" AND
   (NOT EXISTS "${LIBGCC_LOCATION}" OR LIBGCC_LOCATION STREQUAL "libgcc.a"))
    execute_process(COMMAND ${CMAKE_C_COMPILER} -print-libgcc-file-name OUTPUT_VARIABLE LIBGCC_LOCATION)
    string(STRIP ${LIBGCC_LOCATION} LIBGCC_LOCATION)
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND ARCH STREQUAL "arm64")
    execute_process(
        COMMAND ${CMAKE_C_COMPILER} --print-resource-dir
        OUTPUT_VARIABLE CLANG_RESOURCE_DIR
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(CLANG_ARM64_BUILTINS "${CLANG_RESOURCE_DIR}/lib/windows/libclang_rt.builtins-aarch64.a")
    if(EXISTS "${CLANG_ARM64_BUILTINS}")
        set(LIBGCC_LOCATION "${CLANG_ARM64_BUILTINS}")
    endif()
endif()
set_target_properties(libgcc PROPERTIES IMPORTED_LOCATION ${LIBGCC_LOCATION})
# libgcc needs kernel32 and winpthread (an appropriate CRT must be linked manually)
target_link_libraries(libgcc INTERFACE libwinpthread libkernel32)

add_library(libgcc_eh INTERFACE)
target_link_libraries(libgcc_eh INTERFACE libgcc)
# only add libgcc_eh.a if it exists (SEH toolchains have it, SJLJ/DWARF do not)
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libgcc_eh.a OUTPUT_VARIABLE _LIBGCC_EH_PATH OUTPUT_STRIP_TRAILING_WHITESPACE)
if(EXISTS "${_LIBGCC_EH_PATH}")
    target_link_libraries(libgcc_eh INTERFACE "${_LIBGCC_EH_PATH}")
endif()

add_library(libsupc++ STATIC IMPORTED GLOBAL)
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libsupc++.a OUTPUT_VARIABLE LIBSUPCXX_LOCATION)
string(STRIP ${LIBSUPCXX_LOCATION} LIBSUPCXX_LOCATION)
if(NOT EXISTS "${LIBSUPCXX_LOCATION}" OR LIBSUPCXX_LOCATION STREQUAL "libsupc++.a")
    execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libc++abi.a OUTPUT_VARIABLE LIBSUPCXX_LOCATION)
    string(STRIP ${LIBSUPCXX_LOCATION} LIBSUPCXX_LOCATION)
    set(USE_LLVM_CXXABI TRUE)
endif()
set_target_properties(libsupc++ PROPERTIES IMPORTED_LOCATION ${LIBSUPCXX_LOCATION})
target_link_libraries(libsupc++ INTERFACE libgcc_eh libgcc stdc++compat)

add_library(libmingwex STATIC IMPORTED)
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libmingwex.a OUTPUT_VARIABLE LIBMINGWEX_LOCATION)
string(STRIP ${LIBMINGWEX_LOCATION} LIBMINGWEX_LOCATION)
set_target_properties(libmingwex PROPERTIES IMPORTED_LOCATION ${LIBMINGWEX_LOCATION})
# libmingwex requires a CRT and imports from kernel32
target_link_libraries(libmingwex INTERFACE libmsvcrt libkernel32)

if(USE_LLVM_CXXABI)
    execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libc++.a OUTPUT_VARIABLE LIBCXX_LOCATION)
    string(STRIP ${LIBCXX_LOCATION} LIBCXX_LOCATION)
    execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libunwind.a OUTPUT_VARIABLE LIBUNWIND_LOCATION)
    string(STRIP ${LIBUNWIND_LOCATION} LIBUNWIND_LOCATION)
    target_link_libraries(libsupc++ INTERFACE ${LIBCXX_LOCATION} ${LIBUNWIND_LOCATION} libmingwex oldnames)
endif()

# MSYS2/ucrt64's libsupc++ and libwinpthread are compiled with stack protector
# and __mingw_snprintf, pulling in symbols not available in ReactOS's msvcrt.
# Detect this and link a small compat shim instead of the full libmingwex
# (which itself depends on ucrt-specific symbols).
find_program(_nm_executable NAMES nm)
if(_nm_executable)
    execute_process(
        COMMAND ${_nm_executable} ${LIBSUPCXX_LOCATION}
        OUTPUT_VARIABLE _supcxx_syms
        ERROR_QUIET)
    if(_supcxx_syms MATCHES "__stack_chk_fail")
        message(STATUS "libsupc++ needs stack protector shim (MSYS2/ucrt64 toolchain)")
        target_link_libraries(libsupc++ INTERFACE gcc_ssp_compat)
        target_link_libraries(libwinpthread INTERFACE gcc_ssp_compat)
    endif()

    # UCRT64's libwinpthread 14.0.0.r598+ copies the floating point
    # environment to new threads with fegetenv/fesetenv, which only ucrtbase
    # exports in that environment.
    if(LIBWINPTHREAD_LOCATION MATCHES "mingw32")
        execute_process(
            COMMAND ${_nm_executable} ${LIBWINPTHREAD_LOCATION}
            OUTPUT_VARIABLE _winpthread_syms
            ERROR_QUIET)
        if(_winpthread_syms MATCHES " U _?fegetenv")
            if(ARCH STREQUAL "i386")
                # MSVCRT-based MinGW supplies the C99 fenv routines statically.
                message(STATUS "libwinpthread needs MinGW32 C99 floating-point routines")
                target_link_libraries(libwinpthread INTERFACE libmingwex)
            else()
                message(STATUS "libwinpthread needs fegetenv/fesetenv shim (MSYS2/ucrt64 toolchain)")
                target_link_libraries(libwinpthread INTERFACE fenv_compat)
            endif()
        endif()
    endif()
endif()

add_library(libstdc++ STATIC IMPORTED GLOBAL)
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libstdc++.a OUTPUT_VARIABLE LIBSTDCCXX_LOCATION)
string(STRIP ${LIBSTDCCXX_LOCATION} LIBSTDCCXX_LOCATION)
if(NOT EXISTS "${LIBSTDCCXX_LOCATION}" OR LIBSTDCCXX_LOCATION STREQUAL "libstdc++.a")
    execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=libc++.a OUTPUT_VARIABLE LIBSTDCCXX_LOCATION)
    string(STRIP ${LIBSTDCCXX_LOCATION} LIBSTDCCXX_LOCATION)
endif()
set_target_properties(libstdc++ PROPERTIES IMPORTED_LOCATION ${LIBSTDCCXX_LOCATION})
# libstdc++ requires libsupc++ and mingwex provided by GCC
target_link_libraries(libstdc++ INTERFACE libsupc++ libmingwex oldnames)
if(ARCH STREQUAL "arm64" AND LIBSTDCCXX_LOCATION MATCHES "libc\\+\\+\\.a$")
    target_link_libraries(libstdc++ INTERFACE libucrtbase)
endif()
# this is for our SAL annotations
target_compile_definitions(libstdc++ INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:PAL_STDCPP_COMPAT>")

# Re-add C++ standard library include paths for targets that use the STL.
# We use -nostdinc globally for C++, so we need to explicitly add back the
# C++ headers and the system MinGW C headers (for #include_next from C++ headers).
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=include OUTPUT_VARIABLE _gcc_include)
string(STRIP "${_gcc_include}" _gcc_include)
execute_process(COMMAND ${GXX_EXECUTABLE} -print-file-name=include-fixed OUTPUT_VARIABLE _gcc_include_fixed)
string(STRIP "${_gcc_include_fixed}" _gcc_include_fixed)
execute_process(COMMAND ${CMAKE_C_COMPILER} -dumpmachine OUTPUT_VARIABLE _gcc_target)
string(STRIP "${_gcc_target}" _gcc_target)
get_filename_component(_gcc_libdir "${_gcc_include}" DIRECTORY)
get_filename_component(_gcc_sysroot "${_gcc_libdir}/../../../../${_gcc_target}" ABSOLUTE)
set(_cxx_ver "${CMAKE_CXX_COMPILER_VERSION}")
# Provide an interface library for the system C++ include paths
# For C++ targets using the STL, we need to ensure that system C headers
# (used internally by libstdc++) are not shadowed by ReactOS CRT headers.
# We use -nostdinc to clear default paths, then re-add system C++ and C
# paths via -isystem, and demote ReactOS CRT/vcruntime to -idirafter.
add_library(cxx_system_includes INTERFACE)
target_link_libraries(libstdc++ INTERFACE cxx_system_includes)

# Create our alias libraries
add_library(cppstl ALIAS libstdc++)
