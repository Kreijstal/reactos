# SPDX-License-Identifier: GPL-2.0-or-later
"""Package the cross-linked RV64 test entry as PE32+ for LLVM without RV64 COFF."""
from pathlib import Path
from struct import pack_into, unpack_from
import sys

binary = Path(sys.argv[1]).read_bytes()
base = 0x140000000
if len(binary) != 0x1008 or unpack_from("<Q", binary, 0x1000)[0] != base + 0x2200:
    raise ValueError("unexpected test section layout")

image = bytearray(2048)
image[:2] = b"MZ"
pack_into("<I", image, 0x3C, 0x80)
image[0x80:0x84] = b"PE\0\0"
pack_into("<HHIIIHH", image, 0x84, 0x5064, 3, 0, 0, 0, 240, 0x22)
opt = 0x98
pack_into("<HBBIIIIIQII", image, opt, 0x20B, 1, 0, 512, 1024, 8,
          0x1000, 0x1000, base, 4096, 512)
pack_into("<HHHHHHIIIIHH", image, opt + 40, 5, 2, 1, 0, 5, 2, 0,
          0x4000, 512, 0, 1, 0x140)
pack_into("<QQQQII", image, opt + 72, 0x4000, 4096, 0x4000, 4096, 0, 16)
directory = opt + 112
pack_into("<II", image, directory + 5 * 8, 0x3000, 12)

sections = opt + 240
for index, (name, size, flags) in enumerate([
    (b".text", 512, 0x60000020), (b".data", 520, 0xC0000040), (b".reloc", 12, 0x42000040)
]):
    pack_into("<8sIIIIIIHHI", image, sections + 40 * index,
              name, size, (index + 1) * 4096, 512, (index + 1) * 512, 0, 0, 0, 0, flags)

image[512:1024] = binary[:512]
image[1024:1032] = binary[0x1000:]
pack_into("<IIHH", image, 1536, 0x2000, 12, 0xA000, 0)
Path("native.exe").write_bytes(image)

# Each malformed variant exercises one specific diagnostic in the boot loader.
for name, offset, fmt, value in [
    ("machine", 0x84, "H", 0x8664),
    ("entry", opt + 16, "I", 0x2000),
    ("range", sections + 20, "I", 0xFFFFFE00),
    ("overlap", sections + 40 + 12, "I", 0x1000),
    ("rwx", sections + 36, "I", 0xE0000020),
    ("fixup", 1544, "H", 0x3000),
    ("block", 1540, "I", 0xFFFFFFFC),
    ("imports", directory + 8, "I", 0x2000),
    ("missing", directory + 5 * 8, "Q", 0),
    ("self", 1536, "I", 0x3000),
    ("readonly", 512, "I", 0x00053023),  # sd zero, 0(a0)
    ("badpointer", 1024, "Q", base + 0x2208),
]:
    malformed = bytearray(image)
    pack_into("<" + fmt, malformed, offset, value)
    Path(name + ".exe").write_bytes(malformed)
Path("truncated.exe").write_bytes(image[:256])
