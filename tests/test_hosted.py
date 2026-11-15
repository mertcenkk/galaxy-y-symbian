"""Hosted compositor and fake Avkon home (s5360.hosted)."""

import tempfile
import unittest
from pathlib import Path

from s5360.hw import DONOR_H, DONOR_W, SCREEN_H, SCREEN_W
from s5360.hosted import HOME_ITEMS, HostedMachine, fake_avkon_home


class TestFakeHome(unittest.TestCase):
    def test_frame_size(self):
        frame = fake_avkon_home()
        self.assertEqual(len(frame), DONOR_W * DONOR_H * 2)


class TestHostedMachine(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_boot_creates_drives_and_panel(self):
        m = HostedMachine(
            c_drive=self.root / "c", e_drive=self.root / "e", fb_path=self.root / "fb"
        )
        panel = m.boot()
        self.assertEqual(len(panel), SCREEN_W * SCREEN_H * 2)
        self.assertTrue((self.root / "c" / "sys").is_dir())
        self.assertTrue((self.root / "e" / "install").is_dir())
        self.assertTrue((self.root / "fb").is_file())

    def test_touch_mapping(self):
        m = HostedMachine(c_drive=self.root / "c", e_drive=self.root / "e")
        self.assertEqual(m.touch(0, 0), (0, 0))
        self.assertEqual(m.touch(120, 160), (180, 320))

    def test_key_mapping(self):
        m = HostedMachine(c_drive=self.root / "c", e_drive=self.root / "e")
        self.assertEqual(m.key("HOME"), "EStdKeyDevice0")
        self.assertIn("EStdKeyDevice0", m.keys)


if __name__ == "__main__":
    unittest.main()
