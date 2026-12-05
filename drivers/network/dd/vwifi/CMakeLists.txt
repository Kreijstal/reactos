# Software-only virtual Native 802.11 (dot11) NDIS 6.20 miniport.

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNTDDI_VERSION=0x06010000)

list(APPEND SOURCE
    vwifi.c
    engine.c
    rxtx.c
    oid.c
    wpa3ap.c)

include_directories(${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)

add_library(vwifi MODULE
    ${SOURCE}
    vwifi.rc)

set_module_type(vwifi kernelmodedriver)
# The simulated WPA3 AP uses the same SAE engine and key schedule as nwifi.
target_link_libraries(vwifi ${PSEH_LIB} rsna_sae rsna_supplicant symcrypt symcrypt_kmenv memcmp chkstk)

add_importlibs(vwifi ndis cng ntoskrnl hal)
add_pch(vwifi vwifi.h "")
add_cd_file(TARGET vwifi DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(vwifi netvwifi.inf)
