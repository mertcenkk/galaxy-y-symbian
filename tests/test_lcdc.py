"""LCDC framebuffer / test-bar model (s5360.lcdc)."""

import unittest

from s5360.hw import SCREEN_H, SCREEN_W
from s5360.lcdc import LCDC_CTRL, LCDC_LIST, Lcdc


class TestLcdc(unittest.TestCase):
    def test_fb_size(self):
        lcd = Lcdc()
        self.assertEqual(len(lcd.fb), SCREEN_W * SCREEN_H * 2)

    def test_test_bars_size_and_blit(self):
        lcd = Lcdc()
        bars = lcd.test_bars()
        self.assertEqual(len(bars), SCREEN_W * SCREEN_H * 2)
        self.assertEqual(lcd.fb, bars)

    def test_ctrl_and_list_writes(self):
        lcd = Lcdc()
        lcd.write32(LCDC_CTRL, 0x3)
        lcd.write32(LCDC_LIST, 0x28000000)
        self.assertEqual(lcd.ctrl, 0x3)
        self.assertEqual(lcd.list_addr, 0x28000000)

    def test_tear_raises_lcd_tear_irq(self):
        lcd = Lcdc()
        self.assertFalse(lcd.te)
        irq = lcd.tear()
        self.assertTrue(lcd.te)
        self.assertEqual(irq, 83)


if __name__ == "__main__":
    unittest.main()
