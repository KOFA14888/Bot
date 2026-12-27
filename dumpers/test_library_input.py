
# ================================================================================
# Все обновления тут:
# Бот: https://t.me/imguisource_bot
# Канал: https://t.me/ImGui_Source_FIXNEY (ImGui Source)
# Второй: https://t.me/il2cpp_src (shit src 🧨)
# ================================================================================

"""Input validation tests using synthetic libraries without executable code."""

import hashlib
from io import BytesIO
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile

from library_input import APK_PATHS, MAX_SIZE, InputError, read_library, validate_elf


def fixture(arch):
    arm32 = arch == "arm32"
    header, step, length = (52, 32, 8) if arm32 else (64, 56, 16)
    offset = header + 2 * step
    data = bytearray(offset + length)
    data[:7] = b"\x7fELF" + bytes((1 if arm32 else 2, 1, 1))
    struct.pack_into("<HHI", data, 16, 3, 40 if arm32 else 183, 1)
    struct.pack_into("<HHH", data, header - 12, header, step, 2)
    if arm32:
        struct.pack_into("<I", data, 28, header)
        struct.pack_into("<8I", data, header, 1, 0, 0, 0, len(data), 4096, 6, 4096)
        struct.pack_into("<8I", data, header + step, 2, offset, offset, 0, length, length, 6, 4)
    else:
        struct.pack_into("<Q", data, 32, header)
        struct.pack_into("<II6Q", data, header, 1, 6, 0, 0, 0, len(data), 4096, 4096)
        struct.pack_into("<II6Q", data, header + step, 2, 6, offset, offset, 0, length, length, 8)
    return data


class HeaderTests(unittest.TestCase):
    def test_normalized_segments(self):
        for arch in APK_PATHS:
            with self.subTest(arch=arch):
                data = fixture(arch)
                load, dynamic, size = validate_elf(BytesIO(data), arch, len(data))
                self.assertEqual(load, [(1, 6, 0, 0, 0, len(data), 4096, 4096)])
                self.assertEqual(dynamic[0], 2)
                self.assertEqual(size, 4096)

    def test_every_truncation_is_rejected(self):
        for arch in APK_PATHS:
            data = fixture(arch)
            for end in range(len(data)):
                with self.subTest(arch=arch, end=end), self.assertRaises(InputError):
                    validate_elf(BytesIO(data[:end]), arch, end)

    def test_bad_headers(self):
        for offset, fmt, value, message in [
            (5, "B", 2, "little-endian"),
            (6, "B", 0, "version"),
            (52, "H", 0, "header size"),
            (16, "H", 2, "ET_DYN"),
            (18, "H", 62, "machine=62"),
            (32, "Q", 0, "program header"),
            (54, "H", 32, "program header"),
            (64 + 32, "Q", 500, "segment 0"),
            (64 + 40, "Q", MAX_SIZE + 1, "1 GiB"),
            (120, "I", 0, "PT_DYNAMIC"),
            (120 + 16, "Q", 4096, "outside"),
            (120 + 32, "Q", 7, "length"),
        ]:
            with self.subTest(offset=offset):
                data = fixture("arm64")
                struct.pack_into("<" + fmt, data, offset, value)
                with self.assertRaisesRegex(InputError, message):
                    validate_elf(BytesIO(data), "arm64", len(data))


class CommandTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "test input.apk"

    def run_cli(self, *args, script="dump.py", error=None):
        result = subprocess.run(
            [sys.executable, Path(__file__).with_name(script).resolve(), self.source, *args],
            cwd=self.root, capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(result.returncode, 2 if error else 0, result.stderr)
        if error:
            self.assertIn(error, result.stderr)
            self.assertNotIn("Traceback", result.stderr)
        self.assertEqual(list(self.root.iterdir()), [self.source])
        return result.stdout

    def test_apk_preference_and_override(self):
        with zipfile.ZipFile(self.source, "w", zipfile.ZIP_DEFLATED) as apk:
            for arch in ("arm32", "arm64"):
                apk.writestr(APK_PATHS[arch], fixture(arch))
        for arch, args in [("arm64", []), ("arm32", ["--arch", "arm32"])]:
            output = self.run_cli("--check", *args)
            self.assertIn(f"Selected {arch}", output)
            self.assertIn(hashlib.sha256(fixture(arch)).hexdigest(), output)
            self.assertEqual(read_library(self.source, arch)[0], fixture(arch))

    def test_multiblock_archive(self):
        data = fixture("arm64") + bytes(3 * 1024**2) + b"end"
        with zipfile.ZipFile(self.source, "w", zipfile.ZIP_DEFLATED) as apk:
            apk.writestr(APK_PATHS["arm64"], data)
        self.assertIn(hashlib.sha256(data).hexdigest(), self.run_cli("--check"))

    def test_wrong_apk_member(self):
        with zipfile.ZipFile(self.source, "w") as apk:
            apk.writestr(APK_PATHS["arm64"], fixture("arm32"))
        self.run_cli("--check", error="Expected arm64, found arm32")
        self.run_cli("--arch", "arm32", error="APK lacks")

    def test_duplicate_member(self):
        with zipfile.ZipFile(self.source, "w") as apk, warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            for _ in range(2):
                apk.writestr(APK_PATHS["arm64"], fixture("arm64"))
        self.run_cli("--check", error="Duplicate APK entry")

    def test_damaged_archive(self):
        self.source.write_bytes(b"PK\x03\x04")
        self.run_cli("--check", error="Cannot read")
        with zipfile.ZipFile(self.source, "w") as apk:
            apk.writestr(APK_PATHS["arm64"], fixture("arm64"))
        data = bytearray(self.source.read_bytes())
        data[data.index(b"\x7fELF") + 8] ^= 1
        self.source.write_bytes(data)
        self.run_cli("--check", error="CRC")

    def test_raw_elf(self):
        self.source = self.root / "libunity.so"
        self.source.write_bytes(fixture("arm32"))
        self.assertIn("ELF headers OK", self.run_cli("--check"))
        self.run_cli("--arch", "arm64", error="Expected arm64")
        self.run_cli("--check", "-o", "result", error="cannot be combined")
        self.run_cli("--check", "--api-only", error="cannot be combined")
        self.run_cli("--check", "--declarations-only", error="cannot be combined")
        self.run_cli("--api-only", "--declarations-only", error="cannot be combined")

    def test_normal_dispatch_and_direct_readers(self):
        for arch in APK_PATHS:
            self.source.write_bytes(fixture(arch)[:20])
            self.run_cli(error="Truncated")
            self.run_cli(script=f"elf{arch[-2:]}.py", error="Truncated")


if __name__ == "__main__":
    unittest.main()
