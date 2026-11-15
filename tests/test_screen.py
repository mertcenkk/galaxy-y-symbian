"""nHD -> QVGA scaling and touch mapping (s5360.screen)."""

import unittest

from s5360.hw import DONOR_H, DONOR_W, SCREEN_H, SCREEN_W
from s5360.screen import letterbox_rgb565, map_touch, scale_rgb565


class TestScale(unittest.TestCase):
    def setUp(self):
        self.src = bytes(DONOR_W * DONOR_H * 2)

    def test_output_size(self):
        out = scale_rgb565(self.src)
        self.assertEqual(len(out), SCREEN_W * SCREEN_H * 2)

    def test_too_small_rejected(self):
        with self.assertRaises(ValueError):
            scale_rgb565(b"\x00" * 10)

    def test_top_left_corner_copies(self):
        out = scale_rgb565(self.src, DONOR_W, DONOR_H, DONOR_W, DONOR_H)
        self.assertEqual(out, self.src)


class TestLetterbox(unittest.TestCase):
    def test_output_size(self):
        out = letterbox_rgb565(bytes(DONOR_W * DONOR_H * 2))
        self.assertEqual(len(out), SCREEN_W * SCREEN_H * 2)


class TestTouchMap(unittest.TestCase):
    def test_origin(self):
        self.assertEqual(map_touch(0, 0), (0, 0))

    def test_center(self):
        self.assertEqual(map_touch(120, 160), (180, 320))

    def test_clamped_corner(self):
        # Inputs are clamped to the panel size before scaling.
        self.assertEqual(map_touch(SCREEN_W, SCREEN_H), (358, 638))


if __name__ == "__main__":
    unittest.main()
