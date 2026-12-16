# Selective DarkFire01 ports

This branch builds on [Kreijstal/reactos 7262dc1a](https://github.com/Kreijstal/reactos/commit/7262dc1a79f3c7359f725916ffa6ef8fe2e47293).
The source is [Justin Miller's wddm-arm64-rebased branch at 6f3e8e71](https://github.com/DarkFire01/reactos/tree/6f3e8e71faedea039a385666b7860c002dbefbf0).
The build checks below used AMD64 MinGW GCC 14. They cover compilation, linking and selected setup files. Boot and hardware behavior still need testing.

## Build the experimental drivers

Run from the repository root in a ReactOS cross-build environment. Use a fresh build directory per architecture and NT target.

```sh
cmake -S . -B ../build-darkfire -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-gcc.cmake \
    -DARCH=amd64 -DREACTOS_TARGET_NT=0x502 -DENABLE_ROSTESTS=ON \
    -DUSE_UACPI=ON -DENABLE_WDI=ON
cmake --build ../build-darkfire --target ntoskrnl ntdll win32k win32u user32 \
    acpi acpi_inf_files registry_inf wudfplatform wudfx02000 wudfhost wudfrd \
    services wdf01000 ndis netio wdiwifi netadaptercx ntdll_apitest wudf_apitest
```

UMDF is always built on amd64 and arm64. The switches below default to OFF. For boot testing, enable one change at a time and keep a known working image available.

| Switch | Effect | First checks |
| --- | --- | --- |
| USE_UACPI | Selects the uACPI bus instead of ACPICA. Uses this fork's FreeLoader RSDP field and the downlevel path when secondary interrupt services are unavailable. | Compare PCI and ACPI enumeration, interrupt routing, battery reporting and resume with the same machine running ACPICA. |
| (always) UMDF | The UMDF 2.33 framework, platform, host, reflector and driver manager in services.exe. | Run ntdll_apitest NtAlpcPort, then the wudfdm, wudflpc, wudfplatform, wudfhost, wudfpnp and wudfx02000 cases of wudf_apitest. Check shutdown and restart with a driver loaded. |
| ENABLE_WDI | Enables the WDI registration hook in NDIS and the demand-start WdiWifi driver. | Exercise an existing non-WDI miniport first. Then check registration, scans, association and teardown with a WDI miniport. |
| ENABLE_WIFICX | Selects NetAdapterCx 2.6, the matching NDIS implementation, WiFiCx 1.2 and per-adapter WLAN service routing. Also enables WDI. | Follow the Wi-Fi checks below. |
| KDUSB_PACKET | With _WINKD_=ON, selects the USB packet protocol with xHCI and EHCI fallback. | See [KDUSB](../drivers/base/kdusb/README.md). The ARM64 timer backend requires HAL PCI debugging support. Only AMD64 was cross-built. |

The uACPI driver advertises USB4 support during platform negotiation. The ACPI service's Parameters key accepts the DWORD USB4OSNativeCMPresent. Set it to zero to suppress the support bit. The port provides the firmware negotiation and host router request interface. A USB4 connection manager is still required to manage tunnels.

## Wi-Fi build and guest checks

With `ENABLE_WIFICX=OFF` the build uses this fork's NetAdapterCx 2.1, NDIS and nwifi service backend. `ENABLE_WDI=ON` alone adds the WDI driver to that configuration. With `ENABLE_WIFICX=ON` the build selects DarkFire's NDIS and NetAdapterCx together. Their private WDF registration and power callbacks have different signatures from those in the 2.1 stack. Only one version of each driver goes into an image. Install and test the matching kernel, drivers and service together.

The AMD64 MinGW build uses Clang++ for the upstream Microsoft NetAdapterCx C++17 libraries. The rest of the build uses the configured toolchain. The tested versions were GCC 14 and Clang 19. Set `NETCX_CLANGXX` to an absolute compiler path if CMake cannot find it.

```sh
cmake -S . -B ../build-wifi -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-gcc.cmake \
    -DARCH=amd64 -DREACTOS_TARGET_NT=0x600 -DENABLE_ROSTESTS=ON -DENABLE_WIFICX=ON
cmake --build ../build-wifi --target ntoskrnl wdfldr wdf01000 ndis netio ndisuio \
    netadaptercx wificx wdiwifi nwifi tcpip cng bcrypt wlansvc wlanapi wlanui wlanscan \
    wlanapi_apitest registry_inf rtl8723be e1000e usbrndis
```

With WiFiCx enabled, WlanSvc enumerates nwifi first. Native 802.11 adapters keep their MAC-derived profile GUID and use the fork's supplicant, including WPA3-Personal on drivers implementing the ReactOS SAE frame and result OIDs. DarkFire's NDIS handles Ethernet conversion, so nwifi binds for EAPOL without creating a second Ethernet miniport. The service matches the NDISUIO binding by MAC for radio control.

Adapters outside nwifi use DarkFire's NDISUIO path for scanning and connections. That path supports open networks and WPA2-Personal with AES-CCMP. WiFiCx registration alone does not provide SAE. Profiles saved under a previous NDISUIO-only binding GUID are not automatically migrated.

Selected targets linked on AMD64 at NT 5.2 and 6.0 with WiFiCx enabled, and at NT 5.2 with WiFiCx disabled. The Realtek, Intel and USB network driver checks used NT 6.0. Generated registry entries and selected imports were checked against the built binaries. The following guest tests remain outstanding.

1. Boot a test image. Check that the existing wired adapter transfers traffic and that WlanSvc starts. Run `wlanapi_apitest wlanapi` in the guest.
2. With a compatible WiFiCx client, check that WDFLDR loads netadaptercx.sys and wificx.sys. Verify that a scan populates both the BSS and available-network lists. Switch the radio off and on, then rescan.
3. Exercise open and WPA2-Personal test networks. Verify address acquisition and traffic, incorrect-passphrase failure, disconnect, saved-profile reconnection and adapter removal. Check that a missing EAPOL response times out.
4. For a virtual WPA3 test, add `-DENABLE_VWIFI_TEST_ADAPTER=ON` to the NT 6.0 configuration, build `vwifi` and install the test miniport explicitly with netvwifi.inf. Run `wlanapi_apitest wpa3` in the guest. Check for one vwifi entry, the original profile GUID, SAE with CCMP, reconnection and rejection of an incorrect password. A skipped case does not verify WPA3.
5. Repeat with the 2.1 image to check the original nwifi backend. ARM64, MSVC and physical radio behavior have not been verified.

## Changes shared by both configurations

* NETIO now pairs providers and clients through the network module registrar. The default configuration retains the existing NDIS 6 adapter and protocol paths.
* ALPC provides kernel ports, message attributes, section views and completion lists. The NT5 LPC layouts for WOW64 remain in place. CoreMessaging adds queue dispatch and completion handling to USER and appends the new system calls after the existing WDDM entries. The user32 ordinal exports are version gated to NT 10.
* VHF, XInput HID, DC1, Xbox GIP and XUSB22 build with the fork's KMDF. Verify device installation, reports and unplug with both wired and wireless receivers. The VHF client library builds as vhfkm.
* Run lspci --help and compare lspci output with the devices shown by Device Manager.
* At NT 6.0 and above, the dwmapi shared surface calls return DWM_E_COMPOSITIONDISABLED when the library has no compositor client.

## Comparison decisions

* The fork has dxgkrnl, dxgmms1, SoftGPU and its own presentation synchronization in drivers/directx. DarkFire uses a different win32k graphics interface. The local drivers remain in place. A separate milcore build failed in the DirectXLayer and software rendering headers with this toolchain. The renderer and DWM session port are outside this series.
* WiFiCx uses the 2.4 public headers and binds the complete 2.6 media extension table. The two build configurations isolate their private NDIS headers and class libraries.
* NTFS already handles FileLinkInformation in finfo.c and creates and rewrites extension records in attrib.c. Replacing the driver would discard the fork's log recovery, sparse file and other local work. No NTFS write code changed. Storage semantics have not been compared on disk.
