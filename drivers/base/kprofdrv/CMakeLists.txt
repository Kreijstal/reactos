
add_library(kprofdrv MODULE kprofdrv.c kprofdrv.rc)
target_link_libraries(kprofdrv ${PSEH_LIB})
set_module_type(kprofdrv kernelmodedriver)
add_importlibs(kprofdrv ntoskrnl hal)
add_cd_file(TARGET kprofdrv DESTINATION reactos/system32/drivers FOR all)
