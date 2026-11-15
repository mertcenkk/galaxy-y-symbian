"""LCDC DBI command/data model (s5360.lcdc)."""

import unittest

from s5360.hw import SCREEN_H, SCREEN_W
from s5360.lcdc import (
    DCS_SET_COLUMN,
    DCS_WRITE_MEMORY,
    LCDC_CMDR,
    LCDC_CR,
    LCDC_CR_UNPACKED_RGB888,
    LCDC_DATR,
    LCDC_STATUS,
    LCDC_STATUS_FIFO_EMPTY,
    LCDC_STATUS_FIFO_FULL,
    TEST_BAR_COLOURS,
    Lcdc,
    draw_test_bars,
)


class TestLayout(unittest.TestCase):
    def test_offsets_match_reg_lcdc_h(self):
        self.assertEqual((LCDC_CMDR, LCDC_DATR, LCDC_CR, LCDC_STATUS),
                         (0x00, 0x04, 0x18, 0x1C))
        self.assertEqual(LCDC_CR_UNPACKED_RGB888, 0x80)
        self.assertEqual(LCDC_STATUS_FIFO_FULL, 1 << 30)


class TestLcdc(unittest.TestCase):
    def test_gram_size(self):
        self.assertEqual(len(Lcdc().gram), SCREEN_W * SCREEN_H)

    def test_test_bars(self):
        lcd = Lcdc()
        draw_test_bars(lcd)
        band = SCREEN_W // 4
        for i, colour in enumerate(TEST_BAR_COLOURS):
            self.assertEqual(lcd.gram[i * band], colour)
            self.assertEqual(lcd.gram[(SCREEN_H - 1) * SCREEN_W + i * band], colour)
        self.assertFalse(lcd.cr & LCDC_CR_UNPACKED_RGB888)  # restored
        self.assertEqual(lcd.commands, [0x2A, 0x2B, 0x2C])

    def test_window_clips_writes(self):
        lcd = Lcdc()
        lcd.write32(LCDC_CMDR, DCS_SET_COLUMN)
        for b in (0, 10, 0, 11):
            lcd.write32(LCDC_DATR, b)
        lcd.write32(LCDC_CMDR, DCS_WRITE_MEMORY)
        lcd.write32(LCDC_CR, LCDC_CR_UNPACKED_RGB888)
        for _ in range(4):
            lcd.write32(LCDC_DATR, 0x123456)
        self.assertEqual(lcd.gram[10], 0x123456)
        self.assertEqual(lcd.gram[11], 0x123456)
        self.assertEqual(lcd.gram[SCREEN_W + 10], 0x123456)
        self.assertEqual(lcd.gram[12], 0)

    def test_rgb565_expansion(self):
        lcd = Lcdc()
        lcd.write32(LCDC_CMDR, DCS_WRITE_MEMORY)
        lcd.write32(LCDC_DATR, 0xF800)
        self.assertEqual(lcd.gram[0], 0xFF0000)

    def test_status_reports_empty(self):
        self.assertTrue(Lcdc().read32(LCDC_STATUS) & LCDC_STATUS_FIFO_EMPTY)

    def test_tear_raises_lcd_tear_irq(self):
        lcd = Lcdc()
        self.assertEqual(lcd.tear(), 83)
        self.assertTrue(lcd.te)


if __name__ == "__main__":
    unittest.main()
