"""Run offline with the project IDF Python. No device, build or output files."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import unittest
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_flash


def generate(csv):
    tool = ROOT / ".sdk/esp-idf/components/partition_table/gen_esp32part.py"
    return subprocess.check_output([sys.executable, "-B", str(tool), "-q", "--offset", "0x8000",
        "--primary-bootloader-offset", "0x2000", "--flash-size", "32MB", "--", "-", "-"], input=csv)


def image(size):
    data = bytearray(size-32)
    data[0], data[12], data[23] = 0xe9, 0x12, 1
    data[80:87] = b"p4jk_v2"
    return data + hashlib.sha256(data).digest()


class Partition(unittest.TestCase):
    @patch("builtins.print")
    def test_device_mismatch_blocks_write(self, _log):
        csv = (ROOT / "firmware/partitions.csv").read_bytes()
        table = generate(csv)
        old = generate(csv.replace(b"10M,", b"4M,"))
        with patch.object(build_flash, "esptool") as tool, patch.object(build_flash, "subprocess") as sub, \
                patch.object(build_flash, "validate", return_value=(table, b"mock")):
            sub.Popen.return_value.__enter__.return_value.wait.return_value = 0
            rom = tool.detect_chip.return_value.__enter__.return_value
            rom.CHIP_NAME = "ESP32-P4"
            tool.read_flash.return_value = old
            with self.assertRaisesRegex(RuntimeError, "partition table differs"):
                build_flash.run("offline")
            tool.write_flash.assert_not_called()
            tool.read_flash.return_value = table
            build_flash.run("offline")
            tool.write_flash.assert_called_once_with(rom.run_stub.return_value, [(0x100000, b"mock")])

    def test_layout_and_guard(self):
        csv = (ROOT / "firmware/partitions.csv").read_bytes()
        table = generate(csv)
        old = generate(csv.replace(b"10M,", b"4M,"))
        self.assertEqual(hashlib.sha256(old).hexdigest(),
                         "be643bb24c664287dbfb601c4b0b747c00082a6cef9f34c04d628c3e0dbcc143")
        self.assertEqual(table[:64], old[:64])
        self.assertEqual(struct.unpack_from("<HBBII", table, 64),
                         (0x50aa, 0, 0, build_flash.APP, 10*1024*1024))
        self.assertEqual(build_flash.APP, 0x100000)
        self.assertEqual(table[76:84], b"factory\0")
        files = {}
        folder = MagicMock()
        folder.__truediv__.side_effect = lambda name: files.setdefault(name, MagicMock())
        (folder / "任务失败").exists.return_value = False
        (folder / "任务已完成").is_file.return_value = True
        partition = folder / "partition-table.bin"
        app = folder / "p4jk_v2.bin"
        app.read_bytes.return_value = image(10*1024*1024)
        for invalid in (old, table[:-1]):
            partition.read_bytes.return_value = invalid
            with self.assertRaisesRegex(RuntimeError, "layout"):
                build_flash.validate(folder)
        partition.read_bytes.return_value = table
        build_flash.validate(folder)
        app.read_bytes.return_value = image(10*1024*1024+1)
        with self.assertRaisesRegex(RuntimeError, "size"):
            build_flash.validate(folder)


if __name__ == "__main__":
    unittest.main()
