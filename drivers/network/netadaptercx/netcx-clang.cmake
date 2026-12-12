# The upstream C++ uses Microsoft extensions and Windows header casing.
# Keep the rest of a MinGW build on its configured compiler, including the
# final PE link. Clang emits ordinary COFF objects for the static libraries.
if(NOT ARCH STREQUAL "amd64")
    message(FATAL_ERROR "The MinGW WiFiCx build currently requires AMD64")
endif()
find_program(NETCX_CLANGXX NAMES clang++ clang++-20 clang++-19 clang++-18 REQUIRED)
set(_overlay "${CMAKE_CURRENT_BINARY_DIR}/netcx-vfs.json")
set(_vfs "{\"version\":0,\"case-sensitive\":false,\"roots\":[")
file(GLOB_RECURSE _headers
    "${CMAKE_CURRENT_SOURCE_DIR}/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
    "${NETCX_TMH_DIR}/*.tmh" "${REACTOS_SOURCE_DIR}/sdk/include/*.h"
    "${REACTOS_SOURCE_DIR}/sdk/lib/drivers/wdf/*.h")
foreach(_header IN LISTS _headers)
    string(APPEND _vfs "{\"type\":\"file\",\"name\":\"${_header}\",\"external-contents\":\"${_header}\"},")
endforeach()
file(WRITE "${_overlay}" "${_vfs}]}\n")
set(CMAKE_CXX_COMPILE_OBJECT
    "\"${NETCX_CLANGXX}\" --target=x86_64-w64-mingw32 <DEFINES> <INCLUDES> -ivfsoverlay \"${_overlay}\" -include netcxreactos.h -std=c++17 -fms-extensions -mcx16 -mno-red-zone -ffreestanding -fno-exceptions -fno-rtti -nostdinc -O1 -Wno-ignored-attributes -Wno-nonportable-include-path -Wno-multichar -Wno-pragma-pack -Wno-extern-c-compat -Wno-enum-compare -fcheck-new -MD -MT <OBJECT> -MF <DEP_FILE> -o <OBJECT> -c <SOURCE>")
