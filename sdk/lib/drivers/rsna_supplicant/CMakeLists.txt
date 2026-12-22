
# ReactOS Native WiFi - RSNA (WPA2/WPA3-Personal) supplicant
#
# Self-contained static library: crypto primitives and the IEEE 802.11i
# 4-Way Handshake state machine, no NDIS/driver/socket dependency.
# test_rsna.c is a host-only test harness and is not part of this build.

list(APPEND SOURCE
    rsna_sha1.c
    rsna_md5.c
    rsna_hmac.c
    rsna_sha256.c
    rsna_cmac.c
    rsna_mfp.c
    rsna_kdf.c
    rsna_aes.c
    rsna_keywrap.c
    rsna_rc4.c
    rsna_supplicant.c)

add_library(rsna_supplicant ${SOURCE})

add_dependencies(rsna_supplicant xdk)

# WPA3 SAE engine: SymCrypt does the group arithmetic.  Users provide the
# SymCrypt environment and allocation/random callbacks.
add_library(rsna_sae rsna_sae.c)
target_link_libraries(rsna_sae symcrypt)
add_dependencies(rsna_sae xdk psdk)
