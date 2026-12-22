
spec2def(kerberos.dll kerberos.spec)

list(APPEND SOURCE
    krb5_ap.c
    lsapkg.c
    unixlib.c
    kerberos.h)

add_library(kerberos MODULE
    ${SOURCE}
    kerberos.rc
    ${CMAKE_CURRENT_BINARY_DIR}/kerberos.def)

target_compile_definitions(kerberos PRIVATE
    KRB5_DEPRECATED=1
    _GSS_STATIC_LINK=1
    WIN32_LEAN_AND_MEAN)
set_module_type(kerberos win32dll UNICODE)
target_link_libraries(kerberos krb5 wine)
add_importlibs(kerberos advapi32 user32 dnsapi ws2_32 shell32 msvcrt kernel32 ntdll)
add_cd_file(TARGET kerberos DESTINATION reactos/system32 FOR all)
