import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from pack_zcol import Column, Recipes, pack_section, verify_section


class ZoomColumns(unittest.TestCase):
    def test_reflection_reads_upper_tile_and_applies_tile_flips(self):
        zoom = bytes([0x12]) * 65536
        c4 = bytearray(3 * 128)
        c4[128 + 2 * 8 + 4] = 2
        c4[256 + 2 * 8 + 3] = 7 << 4
        tiles = [0] * 32
        tiles[1] = 1 | (5 << 24)
        tiles[30] = 2 | (3 << 16) | (11 << 24)
        source = Recipes(zoom, bytes(c4))

        recipe = source.recipe(Column(32, 0, 22, tuple(tiles)), 0)
        self.assertIsNotNone(recipe)
        self.assertEqual(recipe.mask, (1 << 1) | (1 << 30))
        self.assertEqual(recipe.palette_count, 2)
        self.assertEqual(source.render(recipe), bytes([2]) * 256 + bytes([23]) * 256)
        entries = {recipe.key(): recipe}
        section, _, _ = pack_section(entries, source)
        verify_section(section, entries, source)

    def test_all_vertical_zoom_settings_match_native_tile_and_row(self):
        # Exercise every byte value and ensure reflected rows can address
        # the second half of the column even with a synthetic lookup table.
        zoom = bytes((3 * line + zy) & 255 for zy in range(256) for line in range(256))
        source = Recipes(zoom, b"")
        for rows in range(1, 64):
            for zy in range(256):
                expected = []
                mask = 0
                for line in range(16 * min(rows, 32)):
                    lut_line = line % 256
                    reflected = line >= 256
                    if reflected:
                        lut_line = 255 - lut_line
                    if rows > 32:
                        phase, lut_line = divmod(lut_line, zy + 1)
                        if phase & 1:
                            lut_line = zy - lut_line
                            reflected = not reflected
                    tile, row = divmod(zoom[zy * 256 + lut_line], 16)
                    if reflected:
                        tile, row = 31 - tile, 15 - row
                    expected.append(tile * 16 + row)
                    mask |= 1 << tile
                self.assertEqual(source.row_samples(rows, zy), (tuple(expected), mask), (rows, zy))
            source.row_samples.cache_clear()


if __name__ == "__main__":
    unittest.main()
