spec2def(vulkan-1.dll vulkan-1.spec)

if(NOT EXISTS "${VULKAN_HEADERS_DIR}/vulkan/vk_icd.h")
    message(FATAL_ERROR "Set VULKAN_HEADERS_DIR to the Vulkan-Headers include directory")
endif()
# Keep host libc headers out of the Windows include path when the package
# is installed under a shared prefix such as /usr/include.
foreach(dir vulkan vk_video)
    file(GLOB headers "${VULKAN_HEADERS_DIR}/${dir}/*.h")
    foreach(header IN LISTS headers)
        get_filename_component(filename "${header}" NAME)
        configure_file("${header}" "include/${dir}/${filename}" COPYONLY)
    endforeach()
endforeach()
include_directories("${CMAKE_CURRENT_BINARY_DIR}/include")

list(APPEND SOURCE
    loader.c
    loader_gen.c
    ${CMAKE_CURRENT_BINARY_DIR}/vulkan-1_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/vulkan-1.def)

add_library(vulkan-1 MODULE ${SOURCE})
set_module_type(vulkan-1 win32dll)
if(DLL_EXPORT_VERSION GREATER_EQUAL 0xA00)
    target_compile_definitions(vulkan-1 PRIVATE VK_WDDM_DISCOVERY)
    add_importlibs(vulkan-1 gdi32)
endif()
add_importlibs(vulkan-1 advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET vulkan-1 DESTINATION reactos/system32 FOR all)
