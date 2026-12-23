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
filesystem library patches and the i386 PSEH review.

## Package and source dependencies

The Bluetooth, exFAT and ext4 drivers live in this fork. Enabling them
does not fetch or require a LiberNT checkout. Only enabled features request
sources. CMake prefers compatible installed packages. If unavailable,
FetchContent downloads source archives with SHA-256 checks. The default cache
is `<build>/_deps`. Use `-DFETCHCONTENT_BASE_DIR=/absolute/cache/path` to
choose another directory. Avoid concurrent configuration against one cache.
After the first successful configure, add
`-DFETCHCONTENT_FULLY_DISCONNECTED=ON` to reuse it offline. A fresh offline
build needs installed packages, populated sources or local overrides.
Run `python3 sdk/cmake/tests/port_sources.py` for local resolver tests without network access.

| Feature | Installed package or source | Fallback |
| --- | --- | --- |
| DISM and XAudio2 | Target static libraries and headers under `CMAKE_PREFIX_PATH`. The port checks the object architecture and the `wimlib_ftruncate64` or `FAudio_PlatformStart` marker. NT 5.2 also rejects condition-variable imports. | [wimlib 1.14.5](https://wimlib.net/downloads/wimlib-1.14.5.tar.gz) and [FNA-XNA/FAudio 24.10](https://github.com/FNA-XNA/FAudio/tree/54bff0446152a9646965e4892c0c00d45b94076f) with local NT compatibility patches and the WinMM backend |
| Bluetooth | In-tree USB transport, radio, audio, HID, PAN, Classic and GATT APIs | No external source dependency. Intel firmware is downloaded at configure time. Other vendor firmware must be provided separately. |
| exFAT | FatFs R0.16 sources | Upstream FatFs R0.16 and [driver patches](../drivers/filesystems/libernt/README.md) |
| ext4 | lwext4 sources at `58bcf89a` | Pinned upstream lwext4 and driver patches |
| Vulkan | Vulkan-Headers with the 1.4 declarations, including `VULKAN_SDK/include` | Khronos Vulkan-Headers `27673755`. The target still needs an ICD. |
| ICU on NT 10 | Target MinGW ICU development and runtime packages | ICU4C 76.1 common and internationalization sources, built separately with MinGW C++17 and Ninja |
| ARM64 FEX | FEX-Emu/FEX source tree and initialized or installed source dependencies | [FEX `9618b5ad`](https://github.com/FEX-Emu/FEX/tree/9618b5adef54fb5c585d6aceb1f6a070d2faccf6) and seven individually pinned source archives. See [FEX setup](arm64-fex.md). |

Install GNU patch for source builds of FAudio, wimlib, FatFs, lwext4 and FEX.
CMake applies patches in the build tree. No dependency fetch uses a
LiberNT repository. The local compatibility patches retain port changes
from the revision credited above and the former FEX integration.

Use `FAUDIO_SOURCE_DIR`, `WIMLIB_SOURCE_DIR` and `FEX_SOURCE_DIR` for pristine
upstream sources matching the versions above. Remove old fork overrides
from existing build directories with `-ULIBERNT_SOURCE_DIR -UFEX_SOURCE_DIR`.
For automatic discovery, install sources under `src/<name>` or
`share/<name>` in a CMake search prefix, using lowercase names.
Other overrides are `FATFS_SOURCE_DIR`, `LWEXT4_SOURCE_DIR`,
`VULKAN_HEADERS_DIR` (include directory) and `ICU_SOURCE_DIR` (root
containing `source/common`). Local overrides are trusted. For FAudio,
wimlib, FEX and rpmalloc, the SHA-256 manifests check normalized file
contents before and after each patch.

The source pins are in [FAudio](../sdk/lib/3rdparty/faudio/CMakeLists.txt),
[wimlib](../sdk/lib/3rdparty/wimlib/CMakeLists.txt),
[filesystem drivers](../drivers/filesystems/libernt/CMakeLists.txt),
[dll/win32](../dll/win32/CMakeLists.txt), [ICU](../dll/win32/icu/system.cmake)
and [FEX](../submodules/fex-sources.cmake).

### ICU selection and verification

Enable `-DENABLE_ICU=ON` for NT 10. The older `USE_SYSTEM_ICU` switch is
an alias. Clear an obsolete ZIP setting with `-UICU_PAYLOAD`. The NT 5.2
converter option is separate and mutually exclusive. For package discovery
install host pkg-config and llvm-readobj and set `PKG_CONFIG_LIBDIR` to
the target prefix's `lib/pkgconfig`. The probe checks the architecture
and versioned exports under `bin`. When selected, the target needs the
matching libicuuc, libicuin, libicudt and runtime dependencies on its DLL
search path. Rebuild the forwarders after a major ICU upgrade.

The source fallback assembles ICU's little-endian Unicode data into the DLL
and includes the ICU license. No compiled ICU DLL is downloaded. The i386
source build exported all 958 requested functions and imported only advapi32,
kernel32 and msvcrt. The amd64 package build used ICU 78.3. These were PE
checks. Guest ICU execution and Vulkan rendering remain untested.

## Components and limits

| Feature | Build and scope |
| --- | --- |
| Command tools | `start`, `powercfgexe` and `bcdedit` build by default. Offline BCD hives need backup and restore privileges. FreeLoader is unchanged. |
| WIM imaging | `ENABLE_DISM` builds `dism` with wimlib under GCC or Clang. NT 5.2 uses serial compression. Capture, apply, list, append, export and delete are present. No mounting, FFU or online servicing. |
| NVMe | The existing `stornvme` gains READ/WRITE(6) and (12), SYNCHRONIZE CACHE(16) and transfer validation. |
| exFAT and ext4 | Select `LIBERNT_EXFAT` or `LIBERNT_EXT4`. Build the selected drivers and `fs_rec`. The latter option replaces Ext2Fsd for all ext volumes. The default recognizer also gains sector-aligned ext probing. |
| AF_UNIX | `ENABLE_AFUNIX` adds a stream transport, Winsock helper and catalog entries. Named sockets require reparse point support. |
| VMware networking | `ENABLE_VMXNET3` builds `vmx3` for NT 6.1 and later. |
| Hyper-V | Standalone amd64 `vmbus`, `hyperkbd`, `hypermou` and `vmic`. No virtual storage or network client added. |
| Hardware monitoring | Standalone x86 `it8613sensor` and `it8613test` for IT8613E voltage monitoring. |
| HID over I²C | `LIBERNT_HIDI2C` packages `inteli2c`, `hidi2c` and INFs for x86. Requires a supported Intel LPSS controller, ACPI connection resources and the HID descriptor method. Input polling runs every 10 ms. Controller start order, resume and real devices need testing. |
| Bluetooth | [`BLUETOOTH`](../drivers/bluetooth/libernt/README.md), on by default, selects the in-tree radio stack, A2DP source, SBC encoder, AVRCP, HID, HOGP, PAN user, Classic and GATT APIs, pairing notifications and `btprofile`. It replaces FreeBT in that configuration. See the profile table for role and transport limits, and for what was tested on real hardware. |
| USB cameras | `LIBERNT_UVC` adds `lntuvc` and its INF. Includes kernel streaming processing and stream pointer changes in `ks`. Validate format selection, capture and unplug on a test system. |
| XAudio2 | `ENABLE_XAUDIO2` builds 23 XAudio2, XAPOFX and X3DAudio DLLs with FAudio and WinMM mono/stereo PCM16 output. No WMA or XMA decoding. |
| Media Foundation | `ENABLE_MEDIA_FOUNDATION` on NT 6.3+ builds `mfplat`, `mf`, `mfplay`, `mfreadwrite`, `mfsrcsnk`, `evr`, `rtworkq` and `mfwave`. Includes source reading, sessions and playback code. Some APIs remain stubs. Test PCM with `mfwave sample.wav /play` on a guest. |
| C/C++ runtime | `ENABLE_VCRUNTIME140` adds the VC14 runtime backed by ucrtbase. `ENABLE_MSVCP140` includes it and six C++ libraries for GNU NT 10 builds. Some exports are stubs. |
| Unicode | `ENABLE_ICU_CONVERTERS` builds the code page subset from source. `ENABLE_ICU` provides 958 APIs on NT 10. |
| Vulkan | `ENABLE_VULKAN_LOADER` builds the loader against Vulkan-Headers. The loader discovers a single ICD via environment manifests or the Khronos registry. NT 10 also supports WDDM adapter discovery. Supply a compatible graphics driver separately. |
| Kernel | SystemPerformanceInformation now reports eight more counters. `ENABLE_KERNEL_UBSAN` enables trap checks for invalid shift counts, integer division by zero and unreachable code in checked GCC or GNU-style Clang kernels. [ENABLE_KERNEL_ASAN](../ntoskrnl/ksan/README.md) checks selected x86 kernel accesses to Special Pool in debug builds. General pool, stack and race detection remain outside its coverage. |
| Linux | The amd64 NT 10 `lxcore` supports route dump completion, PTY packet mode, terminal controls, canonical input and devpts limits. |
| ARM64 and FEX | [Build instructions](arm64-fex.md) for NT 10, WoW64, CHPE, FEX and the i386 guest. QEMU booted the ARM64 kernel and ran native-subsystem probes for ARM64, i386 and x64. Full Win32 programs still need testing. |
| RISC-V | [ARCH=riscv64](../boot/riscv64/README.md) builds a standalone OpenSBI supervisor and native PE32+ loader with supervisor and user-mode handoffs. QEMU passed all 18 tests in both Debug and Release. Full NT executive startup, imports and TLS remain unsupported. |

## Validation

With the upstream pins above, GCC 14 linked DISM and all 23 audio DLLs on
i386 NT 5.2. The amd64 NT 10 build linked DISM and XAudio2 2.9 using local
upstream sources. The FAudio patch supplies GCC vector built-ins for four
SSE operations that the target headers only declare. These link tests do
not establish WIM round-trip integrity or audio playback.

MinGW GCC 14 linked the selected i386 NT 5.2 targets, the NT 6.1 network
and media targets, the amd64 NT 5.2 Hyper-V targets and amd64 NT 10 lxcore.
The changed kernel objects compiled with traps enabled. The checked i386 NT
5.2 kernel also linked with Special Pool address checks enabled. The NT 5.2 i386
HID, camera and Bluetooth drivers linked. Mock pairing and notification
tests passed. The NT 6.3 i386 media libraries linked and the host WAV parser
tests passed. The NT 10 builds resolved 1,323 C++ forwarders on both x86
architectures and 958 i386 ICU forwarders. These checks do not establish
device operation, COM registration, playback or full image boot.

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
  and run it inside the subsystem. Repeat with
  `subsystems/linux/tests/pty_packet.c`. Both passed on the Linux reference
  host. Guest behavior remains unverified.
