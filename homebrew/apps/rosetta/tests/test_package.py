#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check Rosetta's generated JAR/JAD metadata without an S40 toolchain.

This exercises the real packer with placeholder payload bytes; it does not
validate Java bytecode, device installation, or actual JAR size.
"""
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[3]
APP = PROJECT / "apps/rosetta"
PACKER = PROJECT / "tools/package_midlet.py"


def fields(data):
    result = {}
    for line in data.decode("utf-8").splitlines():
        if line.startswith(" "):
            raise AssertionError("unexpected folded test manifest")
        if not line:
            continue
        key, value = line.split(": ", 1)
        if key in result:
            raise AssertionError("duplicate field: " + key)
        result[key] = value
    return result


class PackageTest(unittest.TestCase):
    def test_rm217_profile_and_jad_match(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory) / "build"
            dist = Path(directory) / "dist"
            classes = build / "preverified"
            classes.mkdir(parents=True)
            # A synthetic resource tests packaging without claiming to build the app.
            (classes / "application.bin").write_bytes(b"synthetic")
            subprocess.run(
                [sys.executable, str(PACKER), str(PROJECT), str(APP), str(build),
                 str(dist), "S40Rosetta"], check=True,
            )
            jar = dist / "S40Rosetta.jar"
            jad = fields((dist / "S40Rosetta.jad").read_bytes())
            with zipfile.ZipFile(jar) as archive:
                self.assertIsNone(archive.testzip())
                manifest = fields(archive.read("META-INF/MANIFEST.MF"))
            for key in ("MIDlet-Name", "MIDlet-Version", "MIDlet-Vendor", "MIDlet-1",
                        "MicroEdition-Configuration", "MicroEdition-Profile"):
                self.assertEqual(manifest[key], jad[key])
            self.assertEqual(manifest["MicroEdition-Configuration"], "CLDC-1.1")
            self.assertEqual(manifest["MicroEdition-Profile"], "MIDP-2.0")
            self.assertEqual(jad["MIDlet-Jar-URL"], jar.name)
            self.assertEqual(int(jad["MIDlet-Jar-Size"]), jar.stat().st_size)


if __name__ == "__main__":
    unittest.main()
