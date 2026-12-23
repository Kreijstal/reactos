#
# igc - Intel I225/I226 2.5 Gigabit Ethernet, NDIS 6.20 miniport
#
# igc_hw.c knows nothing of NDIS and is ported from the Linux igc driver.
# test_igc.c runs it on the host, on a real device that VFIO hands out.
#

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1
    -DNTDDI_VERSION=0x06010000)

list(APPEND SOURCE
    data.c
    igc_hw.c
    main.c
    oid.c)

add_library(igc MODULE ${SOURCE} igc.rc)
set_module_type(igc kernelmodedriver)
add_importlibs(igc ndis ntoskrnl hal)
add_cd_file(TARGET igc DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(igc netigc.inf)
