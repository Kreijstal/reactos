# Selective DarkFire01 ports

This branch builds on [Kreijstal/reactos 7262dc1a](https://github.com/Kreijstal/reactos/commit/7262dc1a79f3c7359f725916ffa6ef8fe2e47293).
The source is [Justin Miller's wddm-arm64-rebased branch at 6f3e8e71](https://github.com/DarkFire01/reactos/tree/6f3e8e71faedea039a385666b7860c002dbefbf0).
The build checks below used AMD64 MinGW GCC 14. They cover compilation, linking and selected setup files. Boot and hardware behavior still need testing.

## Build the experimental drivers

Run from the repository root in a ReactOS cross-build environment. Use a fresh build directory per architecture and NT target.

```sh
cmake -S . -B ../build-darkfire -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-gcc.cmake \
    -DARCH=amd64 -DREACTOS_TARGET_NT=0x502 -DENABLE_ROSTESTS=ON \
    -DUSE_UACPI=ON -DENABLE_UMDF=ON -DENABLE_WDI=ON
cmake --build ../build-darkfire --target ntoskrnl ntdll win32k win32u user32 \
    acpi acpi_inf_files registry_inf wudfplatform wudfx02000 wudfhost wudfrd \
    services wdf01000 ndis netio wdiwifi netadaptercx ntdll_apitest wudf_apitest
```

All four switches below default to OFF. For boot testing, enable one change at a time and keep a known working image available.

| Switch | Effect | First checks |
| --- | --- | --- |
| USE_UACPI | Selects the uACPI bus instead of ACPICA. Uses this fork's FreeLoader RSDP field and the downlevel path when secondary interrupt services are unavailable. | Compare PCI and ACPI enumeration, interrupt routing, battery reporting and resume with the same machine running ACPICA. |
| ENABLE_UMDF | Builds the UMDF 2.33 framework, platform, host, reflector and driver manager in services.exe. | Run ntdll_apitest NtAlpcPort, then the wudfdm, wudflpc, wudfplatform, wudfhost, wudfpnp and wudfx02000 cases of wudf_apitest. Check shutdown and restart with a driver loaded. |
| ENABLE_WDI | Enables the WDI registration hook in NDIS and the demand-start WdiWifi driver. | Exercise an existing non-WDI miniport first. Then check registration, scans, association and teardown with a WDI miniport. |
| KDUSB_PACKET | With _WINKD_=ON, selects the USB packet protocol with xHCI and EHCI fallback. | See [KDUSB](../drivers/base/kdusb/README.md). The ARM64 timer backend requires HAL PCI debugging support. Only AMD64 was cross-built. |

The uACPI driver advertises USB4 support during platform negotiation. The ACPI service's Parameters key accepts the DWORD USB4OSNativeCMPresent. Set it to zero to suppress the support bit. The port provides the firmware negotiation and host router request interface. A USB4 connection manager is still required to manage tunnels.

## Changes shared by both configurations

* NETIO now pairs providers and clients through the network module registrar. The existing NDIS 6 adapter and protocol paths handle ordinary miniports.
* ALPC provides kernel ports, message attributes, section views and completion lists. The NT5 LPC layouts for WOW64 remain in place. CoreMessaging adds queue dispatch and completion handling to USER and appends the new system calls after the existing WDDM entries. The user32 ordinal exports are version gated to NT 10.
* VHF, XInput HID, DC1, Xbox GIP and XUSB22 build with the fork's KMDF. Verify device installation, reports and unplug with both wired and wireless receivers. The VHF client library builds as vhfkm.
* Run lspci --help and compare lspci output with the devices shown by Device Manager.
* At NT 6.0 and above, the dwmapi shared surface calls return DWM_E_COMPOSITIONDISABLED when the library has no compositor client.

## Comparison decisions

* The fork has dxgkrnl, dxgmms1, SoftGPU and its own presentation synchronization in drivers/directx. DarkFire uses a different win32k graphics interface. The local drivers remain in place. A separate milcore build failed in the DirectXLayer and software rendering headers with this toolchain. The renderer and DWM session port are outside this series.
* WiFiCx's netcxbind.c requires NetAdapterCx 2.6 media extension entries. The local class extension implements 2.1. The existing WLAN service, profiles, native Wi-Fi drivers and class extension remain in place.
* NTFS already handles FileLinkInformation in finfo.c and creates and rewrites extension records in attrib.c. Replacing the driver would discard the fork's log recovery, sparse file and other local work. No NTFS write code changed. Storage semantics have not been compared on disk.
