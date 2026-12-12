# The runtime and allocator must never instrument themselves. Restrict
# instrumentation to C sources of the I/O, object and process managers.
if(NOT DBG OR MSVC OR NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$"
   OR NOT ARCH MATCHES "^(i386|amd64)$")
    message(FATAL_ERROR "ENABLE_KERNEL_ASAN needs checked x86 GCC or GNU-style Clang")
endif()

set(_asan_options -fsanitize=kernel-address)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    list(APPEND _asan_options --param=asan-instrumentation-with-call-threshold=0
        --param=asan-stack=0 --param=asan-globals=0)
else()
    list(APPEND _asan_options -mllvm -asan-instrumentation-with-call-threshold=0
        -mllvm -asan-stack=0 -mllvm -asan-globals=0)
endif()

set(_asan_units ${NTOSKRNL_SOURCE})
list(FILTER _asan_units INCLUDE REGEX "/ntoskrnl/(io|ob|ps)/.*[.]c$")
foreach(_kernel ntoskrnl ntkrnlmp ntkrnlk)
    if(TARGET ${_kernel})
        target_sources(${_kernel} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/special.c")
        target_compile_definitions(${_kernel} PRIVATE KERNEL_ASAN)
        set_property(SOURCE ${_asan_units} TARGET_DIRECTORY ${_kernel}
            APPEND PROPERTY COMPILE_OPTIONS ${_asan_options})
    endif()
endforeach()
