# Selective LiberNT ports

These changes start at Kreijstal/reactos `363465b4` and draw on
[LiberNT 8f778c83](https://github.com/LiberNT/LiberNT/tree/8f778c83a9ff253ac52645663a17a32b2dfe91cc).
The default target remains NT 5.2. The table describes cross-build results.
Boot, real hardware, storage integrity and application compatibility still
require guest testing. Use disposable disks for storage and BCD tests.

## Build a test configuration

From the repository root in a GCC cross-build environment with CMake and Ninja,
use a new build directory for each architecture and NT target. For example,
the following commands select the i386 NT 5.2 utilities, networking and audio.

```sh
cmake -S . -B ../build-52 -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-gcc.cmake \
    -DARCH=i386 -DREACTOS_TARGET_NT=0x502 -DENABLE_ROSTESTS=ON \
    -DENABLE_DISM=ON -DENABLE_XAUDIO2=ON -DENABLE_AFUNIX=ON \
    -DENABLE_ICU_CONVERTERS=ON -DENABLE_VCRUNTIME140=ON
cmake --build ../build-52 --target start bcdedit powercfgexe dism stornvme fs_rec \
    afunix wshunix msafd afd xaudio2_7 xaudio2_9 icu vcruntime140 kmtest_drv
```

All new ENABLE options below default to OFF. Standalone targets require an
explicit build and do not install themselves on the image. Optional drivers
and DLLs have individual licenses. In particular, several drivers and the
Vulkan loader are GPL-3.0-or-later and the ICU converters are GPL-3.0-only.
Review linked objects and distribution terms before shipping a combined image.
The [filesystem notes](../drivers/filesystems/libernt/README.md) cover the
external checkout and the i386 PSEH review.

## Components and limits

| Feature | Build and scope |
| --- | --- |
| Command tools | `start`, `powercfgexe` and `bcdedit` build by default. Offline BCD hives need backup and restore privileges. FreeLoader is unchanged. |
| WIM imaging | `ENABLE_DISM` builds `dism` with wimlib under GCC or Clang. NT 5.2 uses serial compression. Capture, apply, list, append, export and delete are present. No mounting, FFU or online servicing. |
| NVMe | The existing `stornvme` gains READ/WRITE(6) and (12), SYNCHRONIZE CACHE(16) and transfer validation. |
| exFAT and ext4 | Set `LIBERNT_FS_SOURCE_DIR` to the pinned checkout and select `LIBERNT_EXFAT` or `LIBERNT_EXT4`. Build the selected drivers and `fs_rec`. The latter option replaces Ext2Fsd for all ext volumes. The default recognizer also gains sector-aligned ext probing. |
| AF_UNIX | `ENABLE_AFUNIX` adds a stream transport, Winsock helper and catalog entries. Named sockets require reparse point support. |
| VMware networking | `ENABLE_VMXNET3` builds `vmx3` for NT 6.1 and later. |
| Hyper-V | Standalone amd64 `vmbus`, `hyperkbd`, `hypermou` and `vmic`. No virtual storage or network client added. |
| Hardware monitoring | Standalone x86 `it8613sensor` and `it8613test` for IT8613E voltage monitoring. |
| HID over I²C | `hidi2c_protocol` and `hidi2c_test` cover descriptors and reports. ACPI connection resources, Resource Hub, SPB and interrupt handling remain. |
| Bluetooth audio | `btha2dp_sbc` encodes SBC frames. A2DP transport needs Bluetooth BRB and L2CAP support. |
| USB cameras | `uvc_payload` and `uvc_payload_test` assemble UVC frames. Camera streaming still needs USB and kernel streaming integration, including KsPinAttemptProcessing and KsStreamPointerAdvanceOffsetsAndUnlock. |
| XAudio2 | `ENABLE_XAUDIO2` builds 23 XAudio2, XAPOFX and X3DAudio DLLs with FAudio and WinMM mono/stereo PCM16 output. No WMA or XMA decoding. |
| Media Foundation | NT 6+ `mfplat` gains system time and two frame-rate conversion functions. Media sessions and playback remain incomplete. |
| C/C++ runtime | `ENABLE_VCRUNTIME140` adds the VC14 runtime backed by ucrtbase. Some exports are stubs. The MSVCP standard library suite remains outside this port. |
| Unicode | `ENABLE_ICU_CONVERTERS` builds the code-page converter subset of icu.dll. It does not include full ICU data or internationalization services. |
| Vulkan | `ENABLE_VULKAN_LOADER` needs `VULKAN_HEADERS_DIR` set to the include directory of [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers/tree/27673755cc88467e5d201001df7152475275a97f). The loader discovers a single ICD via environment manifests or the Khronos registry. Supply a compatible graphics driver separately. |
| Kernel | SystemPerformanceInformation now reports eight more counters. `ENABLE_KERNEL_UBSAN` enables trap checks for invalid shift counts, integer division by zero and unreachable code in checked GCC or GNU-style Clang kernels. KASan and KCSAN remain outside this port. |
| Linux | The existing amd64 NT 10 `lxcore` now sends route dump completion separately. |
| FEX | Blocked. ARM64 needs CHPE process initialization, WoW64 thread and CPU-area APIs, ARM64EC SDK tooling and a separate FEX build. No emulation target was added. |

## Validation

MinGW GCC 14 linked the selected i386 NT 5.2 targets, the NT 6.1 network
and media targets, the amd64 NT 5.2 Hyper-V targets and amd64 NT 10 lxcore.
The changed kernel objects compiled with traps enabled. The full kernel and
installation media have not been validated.

* Run [smoke.cmd](../base/applications/cmdutils/dism/smoke.cmd) with the path to
  the built dism.exe on a scratch guest. It compares a captured and restored
  file and exercises additional WIM operations.
* Run `kmtest ExPerformanceCounters` and explicitly select
  `kmtest ExWorkerOnDemand` in a disposable guest. The latter deliberately
  occupies the delayed work queue. Run `ws2_32_apitest afunix` with AF_UNIX
  installed on a reparse-capable volume.
* Run the HID and UVC test targets with their supplied fixtures. Native Linux
  builds of those tests passed. A host encoder test produced SBC frames
  decoded by FFmpeg. These checks cover protocol data only.
* Compile `subsystems/linux/tests/netlink_route_dump.c` with a Linux compiler
  and run it inside the subsystem. The test passed on the Linux reference
  host. Guest behavior remains unverified.
