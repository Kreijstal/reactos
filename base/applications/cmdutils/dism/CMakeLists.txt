if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$")
    message(FATAL_ERROR "DISM requires GCC or Clang to compile wimlib")
endif()

add_subdirectory(${REACTOS_SOURCE_DIR}/sdk/lib/3rdparty/wimlib
                 ${CMAKE_CURRENT_BINARY_DIR}/wimlib)

add_executable(dism dism.c dism.rc)
set_module_type(dism win32cui UNICODE)
target_link_libraries(dism conutils wimlib ${PSEH_LIB})
add_importlibs(dism msvcrt user32 advapi32 kernel32 ntdll)
add_cd_file(TARGET dism DESTINATION reactos/system32 FOR all)
