
# The kernel routes pico system calls to a provider on amd64 only so far.
# TODO: port the arm64 pico trap path and build the subsystem there too.
if(ARCH STREQUAL "amd64")
    add_subdirectory(lxcore)
    add_subdirectory(lxlaunch)
    add_subdirectory(lxrun)
    add_subdirectory(lxterm)
    add_subdirectory(lxwinhost)

    # The Wayland agent is a Linux program: it needs clang and lld to target
    # Linux. Skip it when the host has no such toolchain.
    find_program(LXWAYLAND_CLANG NAMES clang HINTS "${REACTOS_CLANG_LLVM_MINGW_ROOT}/bin")
    find_program(LXWAYLAND_LLD NAMES ld.lld HINTS "${REACTOS_CLANG_LLVM_MINGW_ROOT}/bin")
    if(LXWAYLAND_CLANG AND LXWAYLAND_LLD)
        add_subdirectory(lxwayland)
    else()
        message(STATUS "lxwayland: clang and ld.lld not found, the Linux Wayland agent is not built")
    endif()
endif()
