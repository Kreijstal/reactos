# SPDX-License-Identifier: GPL-2.0-or-later
# Populate data only. Never run the fetched project's top-level CMakeLists.
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD) # Support the CMake 3.17 minimum.
endif()

function(port_fetch out name url digest)
    FetchContent_Declare(${name} URL "${url}" URL_HASH "SHA256=${digest}" TLS_VERIFY ON)
    FetchContent_GetProperties(${name})
    if(NOT ${name}_POPULATED)
        FetchContent_Populate(${name})
    endif()
    if(NOT IS_DIRECTORY "${${name}_SOURCE_DIR}")
        message(FATAL_ERROR "Missing ${name} sources. Populate the cache once online or supply a local source directory.")
    endif()
    set(${out} "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

function(port_libernt out)
    if(${out})
        set(root "${${out}}")
    elseif(LIBERNT_SOURCE_DIR)
        set(root "${LIBERNT_SOURCE_DIR}")
    else()
        find_path(LIBERNT_INSTALLED_SOURCE sdk/lib/3rdparty/wimlib/config.h
            PATHS /usr/src/libernt PATH_SUFFIXES src/libernt share/libernt
            NO_CMAKE_FIND_ROOT_PATH)
        if(LIBERNT_INSTALLED_SOURCE)
            set(root "${LIBERNT_INSTALLED_SOURCE}")
        else()
            port_fetch(root libernt
                https://codeload.github.com/LiberNT/LiberNT/tar.gz/8f778c83a9ff253ac52645663a17a32b2dfe91cc
                b8131091de307c4af8fed844881f3d1ad1beaccd0407ea1508f4b130f5aad221)
        endif()
    endif()
    set(${out} "${root}" PARENT_SCOPE)
endfunction()

# Resolve these before dll/win32, which consumes Bluetooth headers before
# the corresponding driver directory is configured.
set(LIBERNT_SOURCE_DIR "" CACHE PATH "Local LiberNT sources for the selective ports")
if(LIBERNT_BLUETOOTH)
    port_libernt(LIBERNT_BT_SOURCE_DIR)
endif()
if(LIBERNT_EXFAT OR LIBERNT_EXT4)
    port_libernt(LIBERNT_FS_SOURCE_DIR)
endif()
