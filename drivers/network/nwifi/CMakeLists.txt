#
# ReactOS Native WiFi (802.11) intermediate driver - nwifi.sys
# NDIS 6.20 IM driver: upper virtual 802.3 miniport + lower dot11 protocol.
#

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNTDDI_VERSION=0x06010000)

# WPA2/WPA3-Personal (RSNA, SAE) supplicant static libraries
include_directories(${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)

list(APPEND SOURCE
    nwifi.c
    protocol.c
    miniport.c
    datapath.c
    oid.c
    msm.c
    control.c
    supplicant.c
    sae.c
    nwifi.h)

if(ENABLE_WIFICX)
    include_directories(BEFORE ../netadaptercx/reactos/ddk)
    add_definitions(-DNWIFI_NDIS26 -DNDIS620 -DNDIS_LEGACY_PROTOCOL=1 -DNDIS_LEGACY_MINIPORT=1 -DNWIFI_HAVE_NDIS6_OPEN_ADAPTER_EX)
endif()

add_library(nwifi MODULE
    ${SOURCE}
    nwifi.rc)

set_module_type(nwifi kernelmodedriver)
# WPA3 (SAE): the group arithmetic is SymCrypt's; the kernel RNG is cng.sys.
target_link_libraries(nwifi ${PSEH_LIB} rsna_sae rsna_supplicant symcrypt symcrypt_kmenv memcmp chkstk)

add_importlibs(nwifi ndis cng ntoskrnl hal)
add_pch(nwifi nwifi.h "")
add_cd_file(TARGET nwifi DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(nwifi nwifi.inf)
