"""Synthetic sheet tests. Run with python tests/test_pc_assets.py."""
import struct
import sys
import unittest
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import xsh


class BannerPatchTest(unittest.TestCase):
    def setUp(self):
        # Two adjacent 8x8 tiles. Palette entries 1 and 2 are red and blue.
        self.sheet = bytearray(16 + 128 + 16 + 1024)
        struct.pack_into("<IHH", self.sheet, 0, (144 << 8) | 0x7b, 16, 8)
        self.sheet[13] = 0x20
        self.sheet[144] = 0x2a
        self.sheet[163::4] = bytes([255]) * 256
        self.sheet[166] = self.sheet[168] = 255
        self.patch = Image.new("RGB", (4, 3), "red")
        self.patch.putpixel((3, 0), (0, 0, 255))

    def test_patch_crosses_tile_boundary(self):
        data = xsh.paste_opaque(self.sheet, 0, 6, 5, self.patch)
        self.assertEqual(data[144:], self.sheet[144:])
        expected = Image.new("RGB", (16, 8))
        expected.paste(self.patch, (6, 5))
        self.assertEqual(xsh.decode(data, 0)[2].convert("RGB").tobytes(), expected.tobytes())

    def test_rejects_overflow_and_transparency(self):
        with self.assertRaises(SystemExit):
            xsh.paste_opaque(self.sheet, 0, 13, 5, self.patch)
        self.sheet[163] = 0
        with self.assertRaises(SystemExit):
            xsh.paste_opaque(self.sheet, 0, 6, 5, self.patch)


if __name__ == "__main__":
    unittest.main()
