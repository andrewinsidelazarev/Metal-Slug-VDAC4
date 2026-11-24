import sys
from pathlib import Path
import unittest
import zlib
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from prepare_roms import swap16, program_image, validate
from pack_assets import sprite_pair, fix_pixels


class Pipeline(unittest.TestCase):
    def test_program_bank_and_byte_order(self):
        raw = bytearray(0x200000)
        raw[:4], raw[0x100000:0x100004] = bytes.fromhex("34127856"), bytes.fromhex("bc9af0de")
        result = program_image(raw)
        self.assertEqual(result[:4], bytes.fromhex("9abcdef0"))
        self.assertEqual(result[0x100000:0x100004], bytes.fromhex("12345678"))

    def test_reject_wrong_rom(self):
        with self.assertRaises(ValueError): validate(b"bad", 3, 0, "ROM")
        with self.assertRaises(ValueError): validate(b"bad", 4, zlib.crc32(b"bad"), "ROM")
        with self.assertRaises(ValueError): swap16(b"x")

    def test_every_sprite_plane_and_pixel(self):
        # Independent one-hot bit oracle: all 4 planes at every one of 256 pixels.
        for plane in range(4):
            for y in range(16):
                for x in range(16):
                    even, odd = bytearray(64), bytearray(64)
                    rom = even if plane < 2 else odd
                    rom[(32 if x < 8 else 0) + y * 2 + (plane & 1)] = 1 << (x & 7)
                    packed = sprite_pair(even, odd)
                    pixels = [value >> shift & 15 for value in packed for shift in (0, 4)]
                    expected = [0] * 256; expected[y * 16 + x] = 1 << plane
                    self.assertEqual(pixels, expected)

    def test_fix_layout(self):
        raw = bytearray(32)
        raw[16], raw[24], raw[0], raw[8] = 0x21, 0x43, 0x65, 0x87
        self.assertEqual(fix_pixels(raw)[:8], bytes(range(1, 9)))
        with self.assertRaises(ValueError): sprite_pair(bytes(64), bytes(65))


if __name__ == "__main__": unittest.main()
