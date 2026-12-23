
add_subdirectory(dc21x4)
add_subdirectory(e1000)
# e1000e is the NDIS 6.20 PCIe variant; only built at NT 6.0 (Vista) or
# later because it depends on NET_BUFFER_LIST datapath and the NDIS 6 stub
# exports in drivers/network/ndis/ndis/60stubs.c. Below Vista the legacy
# e1000 (NDIS 5.0) driver covers the same hardware family.
math(EXPR _E1000E_NT_NUM "${REACTOS_TARGET_NT} + 0")
if(_E1000E_NT_NUM GREATER_EQUAL 1536)
    add_subdirectory(e1000e)
endif()
if(ENABLE_VMXNET3 AND _E1000E_NT_NUM GREATER_EQUAL 1537)
    add_subdirectory(vmxnet3)
endif()
add_subdirectory(ne2000)
add_subdirectory(netkvm)
if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
    add_subdirectory(nvnet)
endif()
add_subdirectory(pcnet)
add_subdirectory(rtl8139)
add_subdirectory(rtl8168)
# rp1gem is the Gigabit Ethernet miniport for the RP1 southbridge on the
# Raspberry Pi 5; ARM64-only silicon. hivesys_arm64.inf registers it as a
# boot-start service, so the binary must be present on every ARM64 image or
# the boot loader aborts with "Cannot load boot driver".
if(ARCH STREQUAL "arm64")
    add_subdirectory(rp1gem)
endif()
# igc is an NDIS 6.20 miniport for Intel's 2.5 Gigabit Ethernet (I225, I226).
if(_E1000E_NT_NUM GREATER_EQUAL 1536)
    add_subdirectory(igc)
endif()
# bnx2x is an NDIS 6.20 miniport for Broadcom's NetXtreme II 10 Gigabit
# Ethernet E3 chips (BCM57800, BCM57810, BCM57811, BCM57840), on Linux
# bnx2x's PHY code and headers. Same NT 6.0+ gating as e1000e, and GCC/Clang
# only, as the vendored Linux code is GNU C.
if(_E1000E_NT_NUM GREATER_EQUAL 1536 AND NOT MSVC)
    add_subdirectory(bnx2x)
endif()
# ar9485 is an NDIS 6.20 native-802.11 miniport - same NT 6.0+ gating as e1000e.
if(_E1000E_NT_NUM GREATER_EQUAL 1536)
    add_subdirectory(ar9485)
endif()
# rtw88 is an NDIS 6.20 native-802.11 miniport for the Realtek RTL8811CU/
# RTL8821CU USB adapters, on the Linux rtw88 hardware layer; same NT 6.0+
# gating as e1000e.  It shares ar9485's header-only station helpers.
# The Linux hardware layer is GNU C (statement expressions, __typeof__,
# __builtin_*) and rtw_compat.h keeps it that way rather than rewriting
# upstream code, so it is built by GCC and Clang only.
if(_E1000E_NT_NUM GREATER_EQUAL 1536 AND NOT MSVC)
    add_subdirectory(rtw88)
endif()
# usbnet is an NDIS 6.20 miniport for USB Ethernet adapters (CDC-ECM,
# CDC-NCM, ASIX AX88179, Realtek RTL8153); same NT 6.0+ gating as e1000e.
# Its RTL8153 part is GNU C like rtw88's hardware layer and is left out
# of MSVC builds (see usbnet/CMakeLists.txt).
if(_E1000E_NT_NUM GREATER_EQUAL 1536)
    add_subdirectory(usbnet)
endif()
# rtl8723be is an NDIS 6.20 native-802.11 miniport for the Realtek RTL8723BE
# PCIe adapter, on the Linux rtlwifi hardware layer; same NT 6.0+ gating as
# e1000e, and GCC/Clang only for the same reason as rtw88, whose Linux
# primitives (rtw_compat.h) and station it builds on.
if(_E1000E_NT_NUM GREATER_EQUAL 1536 AND NOT MSVC)
    add_subdirectory(rtl8723be)
endif()
# iwlwifi is an NDIS 6.20 native-802.11 miniport for Intel Wireless PCIe parts;
# same NT 6.0+ gating as e1000e.  Tested on an AX211.  Its firmware is
# downloaded by boot/bootdata/packages/CMakeLists.txt.
if(_E1000E_NT_NUM GREATER_EQUAL 1536)
    add_subdirectory(iwlwifi)
endif()
# vwifi fabricates scan results and must never appear as detected hardware.
# Keep it available for explicit WLAN-stack tests, but do not package it in
# normal hardware or LiveCD builds.
if(_E1000E_NT_NUM GREATER_EQUAL 1536 AND ENABLE_VWIFI_TEST_ADAPTER)
    add_subdirectory(vwifi)
endif()
# kdnetshare lets the OS use the NIC the kernel debugger owns, so a machine
# with a single adapter no longer has to choose between KDNET and a network.
# NDIS 6.20, same NT 6.0+ gate; inert unless /KDNETSHARE is passed at boot.
# It links the KdNetShare* exports of the WinKD kdcom/kdnet transports, which
# the KDBG-only kdrosdbg build of kdcom.dll does not provide.
if(_E1000E_NT_NUM GREATER_EQUAL 1536 AND _WINKD_)
    add_subdirectory(kdnetshare)
endif()
