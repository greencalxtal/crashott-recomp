"""Builds tests/unit/native_tests.cpp with the bundled toolchain (tools/toolchain.py fetch) or $CXX, and
checks the installer's C++ disc image reader (launcher/xiso.cpp) and tools/xiso.py against made-up images.

    python -m unittest discover -s tests/unit
"""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import xiso  # noqa: E402

WINDOWS = sys.platform == "win32"
SOURCES = ("tests/unit/native_tests.cpp", "launcher/xiso.cpp", "launcher/diagnostics.cpp", "runtime/fs/save_backup.cpp", "runtime/online/mp_addresses.cpp", "runtime/online/mp_code.cpp")
SECTOR = 2048


def compiler():
    bundled = ROOT / "toolchain" / ("llvm-mingw/bin/x86_64-w64-mingw32-clang++.exe" if WINDOWS else "bin/zig-c++")
    return os.environ.get("CXX") or (str(bundled) if bundled.is_file() else shutil.which("clang++") or shutil.which("g++"))


def make_image(tree, partition=0):
    """An XDVDFS image of {name: bytes or dict}; the entries of a folder are a chain to the right."""
    out = bytearray(partition + 33 * SECTOR)

    def add(data):
        out.extend(b"\0" * (-(len(out) - partition) % SECTOR))
        sector = (len(out) - partition) // SECTOR
        out.extend(data)
        return sector

    def folder(items):
        table = bytearray()
        placed = [(name, *((*folder(v), 0x10) if isinstance(v, dict) else (add(v), len(v), 0))) for name, v in items.items()]
        for i, (name, sector, size, attributes) in enumerate(placed):
            entry = 14 + len(name)
            entry += -entry % 4
            right = (len(table) + entry) // 4 if i + 1 < len(placed) else 0
            table += (struct.pack("<HHIIBB", 0, right, sector, size, attributes, len(name)) + name).ljust(entry, b"\xff")
        table = table.ljust(SECTOR, b"\xff")
        return add(table), len(table)

    root = folder(tree)
    at = partition + 32 * SECTOR
    out[at:at + 28] = xiso.MAGIC + struct.pack("<II", *root)
    out.extend(b"\0" * (-len(out) % SECTOR))
    return bytes(out)


class Native(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not compiler():
            raise unittest.SkipTest("no C++ compiler")
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = Path(cls.temp.name) / ("native_tests.exe" if WINDOWS else "native_tests")
        subprocess.run([compiler(), "-std=c++20", "-O1", *(["-static"] if WINDOWS else []), "-o", str(cls.exe), *SOURCES], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=self.temp.name))

    def native(self, *args):
        return subprocess.run([str(self.exe), *map(str, args)], capture_output=True, text=True)

    def test_saves_and_diagnostics(self):
        result = self.native(self.dir)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_images(self):
        noise = random.Random(1).randbytes(5 * 1024 * 1024 + 17)
        tree = {b"default.xex": b"XEX2" + noise[:3000], b"empty.bin": b"", b"big.rcf": noise,
                b"shaders": {b"a.updb": b"a", b"deep": {b"b.out": b"bb"}}, b"none": {}, b"$SystemUpdate": {b"su": b"update"}}
        want = {"default.xex": tree[b"default.xex"], "empty.bin": b"", "big.rcf": noise, "shaders/a.updb": b"a",
                "shaders/deep/b.out": b"bb", "$SystemUpdate/su": b"update"}
        for partition in (0, xiso.PARTITIONS[2]):
            iso = self.dir / f"game{partition}.iso"
            iso.write_bytes(make_image(tree, partition))
            with xiso.Image(iso) as image:
                mine = sorted(f"{size} {offset} {name}" for name, offset, size in image.files)
                image.extract(self.dir / f"py{partition}")
            self.assertEqual(sorted(self.native("iso", iso).stdout.splitlines()), mine)
            self.assertEqual(self.native("iso", iso, self.dir / f"cpp{partition}").returncode, 0)
            for name, data in want.items():
                self.assertEqual((self.dir / f"cpp{partition}" / name).read_bytes(), data)
                if not name.startswith("$"):
                    self.assertEqual((self.dir / f"py{partition}" / name).read_bytes(), data)
            self.assertFalse((self.dir / f"py{partition}" / "$SystemUpdate").exists())

    def refused(self, data):
        iso = self.dir / "bad.iso"
        iso.write_bytes(data)
        with self.assertRaises(xiso.XisoError):
            xiso.Image(iso).close()
        self.assertEqual(self.native("iso", iso).returncode, 1)

    def test_refused_images(self):
        self.refused(b"")
        self.refused(b"not a disc" * 10000)
        for name in (b"..", b"../evil", b"a\\b", b"c:x", b"a\0b"):
            self.refused(make_image({name: b"x"}))
        good = make_image({b"default.xex": b"x" * 9000})
        self.refused(good[:-3 * SECTOR])  # cut short

    def test_loops_end(self):
        loop = bytearray(make_image({b"a": b"1", b"b": b"2"}))
        at = loop.index(struct.pack("B", 1) + b"b") - 13  # the second entry points back at itself and at the first
        loop[at:at + 4] = struct.pack("<HH", at % SECTOR // 4, at % SECTOR // 4)
        iso = self.dir / "loop.iso"
        iso.write_bytes(loop)
        with xiso.Image(iso) as image:
            self.assertEqual(sorted(f[0] for f in image.files), ["a", "b"])
        self.assertEqual(len(self.native("iso", iso).stdout.splitlines()), 2)
        # A folder that contains itself.
        nested = bytearray(make_image({b"d": {b"x": b"1"}}))
        root = struct.unpack_from("<I", nested, 32 * SECTOR + 20)[0]
        struct.pack_into("<I", nested, root * SECTOR + 4, root)
        self.refused(bytes(nested))


if __name__ == "__main__":
    unittest.main()
