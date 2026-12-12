
include_directories(${REACTOS_SOURCE_DIR}/drivers/bus/vmbus)

add_library(vmic MODULE vmic.c vmic.rc)
set_module_type(vmic kernelmodedriver)
add_importlibs(vmic vmbus ntoskrnl hal)
