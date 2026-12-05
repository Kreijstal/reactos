
# SymCrypt environment for ReactOS kernel-mode drivers (cng.sys, nwifi.sys).
# The drivers provide SymCryptCallbackAlloc/Free/Random themselves.

add_library(symcrypt_kmenv symcrypt_env.c)
target_link_libraries(symcrypt_kmenv symcrypt)
if(NOT MSVC)
    # SymCrypt's internal header declares static functions it does not define
    target_compile_options(symcrypt_kmenv PRIVATE -Wno-unused-function)
endif()
add_dependencies(symcrypt_kmenv xdk)
