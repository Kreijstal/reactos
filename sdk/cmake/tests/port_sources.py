#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the port source resolver without network access or a cross compiler."""
import hashlib
from pathlib import Path
import subprocess
import tarfile
import tempfile
import unittest


class PortSources(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        module = Path(__file__).resolve().parents[1] / "PortSources.cmake"
        (self.root / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.17)
project(PortSources NONE)
include("{module.as_posix()}")
if(ARCHIVE)
    port_fetch(first fixture "${{ARCHIVE}}" "${{DIGEST}}")
    port_fetch(second fixture "${{ARCHIVE}}" "${{DIGEST}}")
    if(NOT first STREQUAL second OR NOT EXISTS "${{first}}/CMakeLists.txt")
        message(FATAL_ERROR "Shared source missing")
    endif()
endif()
if(EXPECTED)
    set(prefix "${{CMAKE_SOURCE_DIR}}/sample")
    port_source(dependency sample lib.c "${{prefix}}" "unused" "unused")
    if(NOT dependency STREQUAL EXPECTED)
        message(FATAL_ERROR "Wrong library source")
    endif()
    port_patch("${{dependency}}" "${{CMAKE_BINARY_DIR}}/stage" "${{prefix}}")
endif()
if(LIBERNT_BT_SOURCE_DIR OR LIBERNT_FS_SOURCE_DIR)
    message(FATAL_ERROR "Drivers must not resolve an external LiberNT tree")
endif()
""")

    def configure(self, *args, failure=False):
        result = subprocess.run(["cmake", "-S", str(self.root), "-B", str(self.root / "build"),
                                 *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertEqual(result.returncode == 0, not failure, result.stdout)
        return result.stdout

    def test_disabled_installed_and_override(self):
        offline = "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"
        self.configure(offline, "-DLIBERNT_BLUETOOTH=ON", "-DLIBERNT_EXFAT=ON", "-DLIBERNT_EXT4=ON")
        prefix = self.root / "prefix"
        installed = prefix / "share/sample"
        installed.mkdir(parents=True)
        old, new = b"original\n", b"patched\n"
        (installed / "lib.c").write_bytes(old)
        (self.root / "sample.sha256").write_text(
            f"{hashlib.sha256(old).hexdigest()} {hashlib.sha256(new).hexdigest()}  lib.c\n")
        (self.root / "sample.patch").write_text(
            "--- a/lib.c\n+++ b/lib.c\n@@ -1 +1 @@\n-original\n+patched\n")
        self.configure(f"-DCMAKE_PREFIX_PATH={prefix.as_posix()}",
                       f"-DEXPECTED={installed.as_posix()}")
        self.assertEqual((installed / "lib.c").read_bytes(), old)
        self.assertEqual((self.root / "build/stage/lib.c").read_bytes(), new)
        (self.root / "lib.c").write_bytes(old)
        self.configure(f"-DSAMPLE_SOURCE_DIR={self.root.as_posix()}",
                       f"-DEXPECTED={self.root.as_posix()}")
        (self.root / "lib.c").write_text("wrong revision\n")
        self.assertIn("Unexpected", self.configure(failure=True))
        self.assertFalse((self.root / "build/_deps").exists())

    def archive(self):
        source = self.root / "fixture"
        source.mkdir()
        (source / "CMakeLists.txt").write_text('message(FATAL_ERROR "Unexpected project execution")')
        archive = self.root / "fixture.tar.gz"
        with tarfile.open(archive, "w:gz") as stream:
            stream.add(source, arcname="fixture")
        return archive

    def test_cached_source(self):
        archive = self.archive()
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.configure(f"-DARCHIVE={archive.as_posix()}", f"-DDIGEST={digest}")
        archive.unlink()
        self.configure("-DFETCHCONTENT_FULLY_DISCONNECTED=ON")

    def test_checksum(self):
        output = self.configure(f"-DARCHIVE={self.archive().as_posix()}", "-DDIGEST=" + "0" * 64,
                                failure=True)
        self.assertIn("hash", output.lower())


if __name__ == "__main__":
    unittest.main()
