
# The parts of mbedTLS that SSH needs, linked in statically: mbedtls.dll
# exports only what schannel uses.
set(MBEDTLS_DIR ${REACTOS_SOURCE_DIR}/dll/3rdparty/mbedtls)
list(APPEND MBEDTLS_SOURCE
    ${MBEDTLS_DIR}/_reactos_strsafe_wrapper.c
    ${MBEDTLS_DIR}/aes.c
    ${MBEDTLS_DIR}/aesni.c
    ${MBEDTLS_DIR}/asn1parse.c
    ${MBEDTLS_DIR}/asn1write.c
    ${MBEDTLS_DIR}/bignum.c
    ${MBEDTLS_DIR}/ecdh.c
    ${MBEDTLS_DIR}/ecdsa.c
    ${MBEDTLS_DIR}/ecp.c
    ${MBEDTLS_DIR}/ecp_curves.c
    ${MBEDTLS_DIR}/hmac_drbg.c
    ${MBEDTLS_DIR}/md.c
    ${MBEDTLS_DIR}/md2.c
    ${MBEDTLS_DIR}/md4.c
    ${MBEDTLS_DIR}/md5.c
    ${MBEDTLS_DIR}/md_wrap.c
    ${MBEDTLS_DIR}/padlock.c
    ${MBEDTLS_DIR}/platform.c
    ${MBEDTLS_DIR}/platform_util.c
    ${MBEDTLS_DIR}/ripemd160.c
    ${MBEDTLS_DIR}/sha1.c
    ${MBEDTLS_DIR}/sha256.c
    ${MBEDTLS_DIR}/sha512.c)

add_library(sshd_mbedtls ${MBEDTLS_SOURCE})
target_compile_definitions(sshd_mbedtls PRIVATE MINGW_HAS_SECURE_API CRTDLL)
target_include_directories(sshd_mbedtls PUBLIC ${REACTOS_SOURCE_DIR}/sdk/include/reactos/libs/mbedtls)
if(NOT MSVC)
    target_compile_options(sshd_mbedtls PRIVATE -Wno-pointer-sign -Wno-unused-function)
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(sshd_mbedtls PRIVATE -Wno-tautological-constant-compare)
endif()
add_dependencies(sshd_mbedtls psdk)

add_executable(sshd sshd.c ed25519.c rsaverify.c sshd.rc)
target_link_libraries(sshd sshd_mbedtls)
set_module_type(sshd win32cui UNICODE)
add_importlibs(sshd advapi32 secur32 userenv ws2_32 msvcrt kernel32 ntdll)
add_cd_file(TARGET sshd DESTINATION reactos/system32 FOR all)

add_executable(sercon sercon.c sercon.rc)
set_module_type(sercon win32cui UNICODE)
add_importlibs(sercon advapi32 userenv msvcrt kernel32 ntdll)
add_cd_file(TARGET sercon DESTINATION reactos/system32 FOR all)
