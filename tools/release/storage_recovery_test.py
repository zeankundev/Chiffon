#!/usr/bin/env python3
"""Offline inspector regression for synthetic CHIFLOG2 checkpoint images.

This tests the inspector's reported selection and record prefix, not kernel
replay or storage durability. It never reads or writes a real disk image.
"""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


SECTOR = 512
SLOT_SECTORS = 128
SECTORS = 512
REGION = SECTORS - 2 * SLOT_SECTORS
INSPECTOR = Path(__file__).resolve().parents[1] / "inspect-persist.py"
UUID = bytes(range(16))


def fsid_for_uuid(uuid):
    value = 0xCBF29CE484222325
    for byte in uuid:
        value = ((value ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def header(generation):
    data = bytearray(SECTOR)
    struct.pack_into("<8sQQ", data, 0, b"CHIFLOG2", generation, fsid_for_uuid(UUID))
    struct.pack_into("<I", data, 32, zlib.crc32(data[:32]))
    return data


def record(path, payload):
    prefix = struct.pack("<5I", 0xC1F0C0DE, 1, 0o644, len(path), len(payload))
    body = path + payload
    crc = zlib.crc32(body, zlib.crc32(prefix))
    data = prefix + struct.pack("<I", crc) + body
    return data + bytes((-len(data)) % SECTOR)


def fixture():
    image = bytearray(SECTORS * SECTOR)
    # Minimal ext superblock fields used to locate and identify the root.
    sb = 2 * SECTOR
    struct.pack_into("<I", image, sb + 4, 100)  # 100 KiB, before journal
    image[sb + 56:sb + 58] = b"\x53\xef"
    image[sb + 104:sb + 120] = UUID
    for slot, generation, path in ((0, 4, b"/old"), (1, 5, b"/new")):
        offset = (REGION + slot * SLOT_SECTORS) * SECTOR
        image[offset:offset + SECTOR] = header(generation)
        image[offset + SECTOR:offset + 2 * SECTOR] = record(path, b"contents")
    return image


class InspectorRecoveryTest(unittest.TestCase):
    def inspect(self, image):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "disk.img"
            path.write_bytes(image)
            result = subprocess.run(
                [sys.executable, str(INSPECTOR), str(path), "--layout", "tiny", "--records"],
                capture_output=True, text=True, check=True, timeout=10,
            )
            return result.stdout

    def test_newest_valid_header_selected(self):
        output = self.inspect(fixture())
        self.assertIn("Kernel slot selection: slot 1, generation 5", output)
        self.assertIn("PUT    b'/new'", output)
        self.assertEqual(output.count("Valid record prefix: 1 records, 512 bytes"), 2)

    def test_damaged_newest_header_selects_older_slot(self):
        image = fixture()
        image[(REGION + SLOT_SECTORS) * SECTOR + 32] ^= 1
        output = self.inspect(image)
        self.assertIn("Kernel slot selection: slot 0, generation 4", output)
        self.assertIn("header CRC mismatch", output)
        self.assertIn("PUT    b'/old'", output)

    def test_damaged_record_stops_prefix_without_header_fallback(self):
        image = fixture()
        image[(REGION + SLOT_SECTORS + 1) * SECTOR + 24] ^= 1
        output = self.inspect(image)
        self.assertIn("Kernel slot selection: slot 1, generation 5", output)
        self.assertIn("Valid record prefix: 0 records, 0 bytes", output)
        self.assertIn("record CRC mismatch", output)


if __name__ == "__main__":
    unittest.main()
