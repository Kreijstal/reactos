set(SSHD_DIR ${REACTOS_SOURCE_DIR}/base/services/sshd)
include_directories(${SSHD_DIR})

add_executable(sshd_apitest
    Ed25519.c
    RsaVerify.c
    ${SSHD_DIR}/ed25519.c
    ${SSHD_DIR}/rsaverify.c
    testlist.c)
# The library of the server itself
target_link_libraries(sshd_apitest sshd_mbedtls)
set_module_type(sshd_apitest win32cui)
add_importlibs(sshd_apitest advapi32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET sshd_apitest)
