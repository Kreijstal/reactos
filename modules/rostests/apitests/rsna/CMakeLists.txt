
include_directories(${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)

add_executable(rsna_apitest sae.c testlist.c)
target_link_libraries(rsna_apitest rsna_sae rsna_supplicant symcrypt)
set_module_type(rsna_apitest win32cui)
add_importlibs(rsna_apitest advapi32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET rsna_apitest)
