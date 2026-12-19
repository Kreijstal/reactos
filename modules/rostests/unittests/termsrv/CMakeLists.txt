include_directories(
    ${REACTOS_SOURCE_DIR}/base/services/termsrv
    ${REACTOS_SOURCE_DIR}/modules/rostests/apitests/include)

list(APPEND SOURCE
    rdpauth.c
    rdppeer.c
    rdpproto.c
    rdptls.c
    testlist.c)

add_executable(termsrv_rdp_unittest ${SOURCE})
set_module_type(termsrv_rdp_unittest win32cui)
target_link_libraries(termsrv_rdp_unittest termsrv_rdp)
add_importlibs(termsrv_rdp_unittest advapi32 crypt32 secur32 user32 ws2_32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET termsrv_rdp_unittest)
