#
# rtl8723be - Realtek RTL8723BE PCIe Wi-Fi, NDIS 6.20 native-802.11
#
# rtlwifi/ is Linux rtlwifi (drivers/net/wireless/realtek/rtlwifi: the core's
# efuse, CAM, stats, PS and tx/rx helpers, rtl8723be, rtl8723com, btcoexist;
# GPL-2.0) behind rtlwifi/rtl_compat.h (which builds on rtw88's
# rtw_compat.h), plus glue.c in place of mac80211, rtlwifi's core.c and its
# pci.c.  The miniport around it is the rtw88 driver's station (MLME, OIDs,
# SAE, 802.11w, linkmon) on a PCIe bus (pci.c).
#
# tool/host/build-and-run.sh runs everything under rtlwifi/ on the build
# host against a behavioural model of the chip (tool/host/rtl8723be_sim.c).
#

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1
    -DNTDDI_VERSION=0x06010000)

# The vendored Linux sources, compiled the way Linux compiles them:
# -funsigned-char (Linux has built with it since 6.2) and without the
# warnings upstream code is not written against.
list(APPEND RTLWIFI_SOURCE
    rtlwifi/base.c
    rtlwifi/btcoexist/halbtc8192e2ant.c
    rtlwifi/btcoexist/halbtc8723b1ant.c
    rtlwifi/btcoexist/halbtc8723b2ant.c
    rtlwifi/btcoexist/halbtc8821a1ant.c
    rtlwifi/btcoexist/halbtc8821a2ant.c
    rtlwifi/btcoexist/halbtc8822bwifionly.c
    rtlwifi/btcoexist/halbtcoutsrc.c
    rtlwifi/btcoexist/rtl_btc.c
    rtlwifi/cam.c
    rtlwifi/core.c
    rtlwifi/debug.c
    rtlwifi/efuse.c
    rtlwifi/glue.c
    rtlwifi/ps.c
    rtlwifi/rtl8723be/dm.c
    rtlwifi/rtl8723be/fw.c
    rtlwifi/rtl8723be/hw.c
    rtlwifi/rtl8723be/led.c
    rtlwifi/rtl8723be/phy.c
    rtlwifi/rtl8723be/pwrseq.c
    rtlwifi/rtl8723be/rf.c
    rtlwifi/rtl8723be/sw.c
    rtlwifi/rtl8723be/table.c
    rtlwifi/rtl8723be/trx.c
    rtlwifi/rtl8723com/dm_common.c
    rtlwifi/rtl8723com/fw_common.c
    rtlwifi/rtl8723com/phy_common.c
    rtlwifi/rtl_compat.c
    rtlwifi/stats.c)

list(APPEND SOURCE
    driver.c
    firmware.c
    init.c
    log.c
    mlme.c
    oid.c
    pci.c
    receive.c
    send.c
    rtl8723be.h
    rtlwifi/rtl8723be_hw.h)

add_library(rtl8723be MODULE ${SOURCE} ${RTLWIFI_SOURCE} rtl8723be.rc)
set_module_type(rtl8723be kernelmodedriver)

if(NOT MSVC)
    set_source_files_properties(${RTLWIFI_SOURCE} PROPERTIES COMPILE_OPTIONS
        "-funsigned-char;-Wno-pointer-sign;-Wno-address-of-packed-member;-Wno-unused-function;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-maybe-uninitialized;-Wno-missing-braces;-Wno-sign-compare;-Wno-missing-field-initializers;-Wno-unused-parameter;-Wno-format;-Wno-pointer-arith;-Wno-unused-value;-Wno-parentheses;-Wno-unused-label;-Wno-implicit-fallthrough;-Wno-array-bounds;-Wno-stringop-overflow;-Wno-int-in-bool-context")
endif()

target_include_directories(rtl8723be PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)
# 802.11w management frame protection (CCMP, BIP) in software;
# libcntpr: the vendored code calls memcmp, vsnprintf and friends, which
# ntoskrnl only partly exports.
target_link_libraries(rtl8723be rsna_supplicant libcntpr)
add_importlibs(rtl8723be ndis ntoskrnl hal)
add_cd_file(TARGET rtl8723be DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(rtl8723be netrtl8723be.inf)

# The firmware images, unmodified from linux-firmware (firmware/README.md).
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/rtl8723befw_36.bin
            DESTINATION reactos/system32/drivers FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/rtl8723befw.bin
            DESTINATION reactos/system32/drivers FOR all)
