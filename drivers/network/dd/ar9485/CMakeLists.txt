#
# AR9485 - Atheros ath9k-family Wi-Fi NDIS 6.20 miniport
#
# Drives the AR9485 (PCIe 168C:0032, AR9300 family) and the AR9287
# (PCI 168C:002D, PCIe 168C:002E, AR9002 family).  The MLME, OID and crypto
# layers are shared; ath9k/hw_ar9002.c and ath9k/eeprom_ar9287.c are the
# AR9002 hardware layer beside the AR9300 one, and send.c/receive.c switch
# descriptor formats per adapter.  tool/host/ath9k/build-and-run.sh runs
# the whole ath9k/ layer against a simulated AR9287 on the build host.
#
# Phase 1a delivers a loading skeleton that binds to PCI 168C:0032,
# maps BAR0, reads AR_SREV at offset 0x4020, and reports a small set
# of identification OIDs.  Subsequent phases drop the verbatim Linux
# ath9k_hw layer into an ath9k/ subdirectory and wire it from init.c.
#
# Phase 2a adds slice 3: the AR9300-family EEPROM/OTP restore
# (ath9k/hw_eeprom.c + ath9k/ar9003_eeprom_min.h) and the RTC power-on
# it needs, so the miniport reports the card's real permanent MAC.
#

#
# The bring-up lab (lab.c) exposes a control device that lets a user-mode tool
# drive the chip's registers and DMA buffers, so AR9485 experiments cost a
# push-and-run instead of a deploy and a reboot.  It is a development
# instrument: an arbitrary MMIO write primitive behind an admin-only DACL.
# On by default for Debug builds only, and never wanted in a release image.
#
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_AR9485_LAB_DEFAULT ON)
else()
    set(_AR9485_LAB_DEFAULT OFF)
endif()
option(AR9485_LAB "Build the AR9485 user-mode bring-up lab control device"
       ${_AR9485_LAB_DEFAULT})

#
# Boot 60 wedged ~90 s into the first build carrying the EEPROM board values and
# the TX I/Q calibration, and is still unexplained.  Two writes were suspected,
# because they touch the analog supply and the reference clock rather than the
# PHY: the PMU reprogram and the crystal tuning caps.  Both were retired
# without spending a boot -- one of them wrongly, as the next paragraph records:
#
#   - the tuning caps are gated on featureEnable & 0x40 and this card's
#     featureEnable is 0x3d, so that function is a no-op here and could never
#     have wedged anything (raw OTP dump, 2026-08-26);
#   - the PMU sequence was replayed write-by-write on the running box through
#     the bring-up lab, immediately after the driver's own bring-up, and the
#     chip took all four writes and stayed alive: AR_SREV constant, PMU1/PMU2
#     holding, PHY still answering.  See docs/asus.txt.
#
# BOOT 63 (2026-08-26) RAN THAT TEST AND THE PMU LOST.  With NO_PMU=OFF the box
# booted, answered luagent, logged its boot drivers and cpu=0/4 over KD, and
# then wedged hard at roughly 90-120 s: no ARP, no KD, physical power button.
# Boot 62 and boot 63 differ in this write sequence and nothing else, and boot
# 60 wedged the same way with it applied.  Two wedges with, clean boots without.
# The lab replay was not wrong, just short -- it watches ~4 s and the failure
# needs ~90, exactly the slow brownout it could not reach.
#
# BOOT 64 (2026-08-27) THEN TOOK IT BACK.  The box powered on with the PMU
# build still on disk and did not wedge -- still answering 13 minutes in, chip
# healthy, and AR_PHY_PMU1 reading back 0x131c827a, the exact constant the
# sequence writes.  Two wedges with the PMU and one clean boot with it: the
# boot-62-vs-63 inference was too strong, and boots 60 and 63 are unexplained
# again.
#
# BOOT 65 (2026-08-27) CLOSED THE LAST ALTERNATIVE.  On the NO_PMU binary,
# AR_PHY_PMU1 reads 0x13188278 -- differing from the programmed 0x131c827a in
# exactly bits 1 and 18 -- and AR_PHY_PMU2's PGM bit is clear.  0x131c827a is
# therefore written by the driver, not a reset default, so boot 64 genuinely
# ran the PMU sequence and genuinely did not wedge.  See hw_board.c.
#
# The default stays OFF so the source keeps doing what upstream does and the
# bug stays visible rather than papered over.  The binary deployed to the ASUS
# is still the NO_PMU one, now as the control for that read rather than as a
# known-good workaround.  It matches upstream's AR_SREV_9485 arm write for
# write, so the fault is not a transcription slip and is still open.
#
option(AR9485_NO_PMU
       "Bisect lever: omit the internal-regulator (PMU) reprogram" OFF)
if(AR9485_NO_PMU)
    add_definitions(-DAR9485_NO_PMU)
endif()
message(STATUS "AR9485: NO_PMU=${AR9485_NO_PMU}")

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1
    -DNTDDI_VERSION=0x06010000)

list(APPEND SOURCE
    driver.c
    p2p/radio.c
    init.c
    interrupt.c
    oid.c
    send.c
    receive.c
    mlme.c
    log.c
    ath9k/hw_chip.c
    ath9k/hw_eeprom.c
    ath9k/hw_reset.c
    ath9k/hw_board.c
    ath9k/hw_ani.c
    ath9k/hw_calib.c
    ath9k/hw_calib_tx.c
    ath9k/hw_txpower.c
    ath9k/hw_ar9002.c
    ath9k/eeprom_ar9287.c
    ar9485.h
    dot11frame.h
    linkmon.h
    nfcal.h
    ani.h
    linux-compat.h
    ath9k/ath_reg.h
    ath9k/reg.h
    ath9k/hw_min.h
    ath9k/mac_desc.h
    ath9k/ar9003_eeprom_min.h
    ath9k/ar9003_eeprom_templates.h
    ath9k/ar9003_phy.h
    ath9k/ar9485_initvals.h
    ath9k/hw_info.h
    ath9k/hw_ar9002.h
    ath9k/ar9002_phy.h
    ath9k/eeprom_ar9287.h
    ath9k/ar9287_initvals.h)

if(AR9485_LAB)
    add_definitions(-DAR9485_LAB)
    list(APPEND SOURCE lab.c lab_vm.c)
    message(STATUS "AR9485: bring-up lab control device enabled")
    add_subdirectory(tool)
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(ar9485 MODULE ${SOURCE} ar9485.rc)
set_module_type(ar9485 kernelmodedriver)
# 802.11w management frame protection (CCMP, BIP) in software
target_include_directories(ar9485 PRIVATE ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)
target_link_libraries(ar9485 rsna_supplicant memcmp)
add_importlibs(ar9485 ndis ntoskrnl hal)
add_cd_file(TARGET ar9485 DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(ar9485 netar9485.inf)

# Use a caller-supplied, pinned source archive. A standard offline build
# never downloads dependencies or starts an alternate WLAN manager.
set(AR9485_WPA_SOURCE "" CACHE FILEPATH "wpa_supplicant-2.12.2.tar.gz for AR9485 Wi-Fi Direct")
if(AR9485_WPA_SOURCE)
    if(NOT ARCH STREQUAL "amd64" OR NOT CMAKE_HOST_UNIX)
        message(FATAL_ERROR "AR9485_WPA_SOURCE needs an amd64 target and a Unix MinGW-w64 build host")
    endif()
    set(direct_dir "${CMAKE_CURRENT_BINARY_DIR}/direct")
    set(direct_files "${direct_dir}/ar9485wpa.exe" "${direct_dir}/ar9485wpa.txt" "${direct_dir}/ar9485.conf")
    add_custom_command(OUTPUT ${direct_files}
        COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/p2p/build-supplicant.sh" "${AR9485_WPA_SOURCE}" "${direct_dir}"
        DEPENDS "${AR9485_WPA_SOURCE}" p2p/build-supplicant.sh p2p/windows.patch p2p/supplicant.config
                p2p/ar9485.conf p2p/driver_ar9485.c p2p/transport.h p2p/frames.h p2p/address.h p2p/lease.h
        VERBATIM)
    add_custom_target(ar9485_wpa DEPENDS ${direct_files})
    add_cd_file(FILE ${direct_files} TARGET ar9485_wpa DESTINATION reactos/system32 FOR all)
endif()
