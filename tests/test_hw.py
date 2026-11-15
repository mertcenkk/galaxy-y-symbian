"""Physical map and board-constant sanity checks (s5360.hw)."""

import unittest

from s5360 import hw


class TestPhysicalMap(unittest.TestCase):
    def test_key_bases(self):
        self.assertEqual(hw.PHYS["onenand"], 0x00000000)
        self.assertEqual(hw.PHYS["lcdc"], 0x08030000)
        self.assertEqual(hw.PHYS["intc"], 0x08810000)
        self.assertEqual(hw.PHYS["gpt"], 0x08830100)
        self.assertEqual(hw.PHYS["uart_a"], 0x08820000)
        self.assertEqual(hw.PHYS["scratch"], 0x28000000)

    def test_io_p2v_linux(self):
        self.assertEqual(hw.io_p2v_linux(0x00000000), 0xF0000000)
        self.assertEqual(hw.io_p2v_linux(0x08030000), 0xF8030000)

    def test_screen_and_donor_constants(self):
        self.assertEqual((hw.SCREEN_W, hw.SCREEN_H), (240, 320))
        self.assertEqual((hw.DONOR_W, hw.DONOR_H), (360, 640))

    def test_intc_offsets_and_valid_masks(self):
        self.assertEqual(hw.INTC_IMSR, (0x00C, 0x10C, 0x18C))
        self.assertEqual(len(hw.INTC_VALID), 3)
        for mask in hw.INTC_VALID:
            self.assertIsInstance(mask, int)
            self.assertGreaterEqual(mask, 0)
            self.assertLess(mask, 1 << 32)


class TestInterrupts(unittest.TestCase):
    def test_irq_numbering(self):
        self.assertEqual(int(hw.Irq.UARTA), 2)
        self.assertEqual(int(hw.Irq.GPT1), 11)
        self.assertEqual(int(hw.Irq.LCD_TEAR), 83)
        self.assertEqual(hw.NUM_INTERNAL_IRQS, 96)
        self.assertEqual(hw.GPIO_IRQ_BASE, 96)

    def test_irq_values_unique_and_in_range(self):
        values = [int(irq) for irq in hw.Irq]
        self.assertEqual(len(values), len(set(values)))
        self.assertTrue(all(0 <= v < hw.NUM_INTERNAL_IRQS for v in values))

    def test_gpio_to_irq(self):
        self.assertEqual(hw.gpio_to_irq(0), 96)
        self.assertEqual(hw.gpio_to_irq(30), 126)
        self.assertEqual(hw.SD_CD_IRQ, hw.gpio_to_irq(hw.GPIO_SD_CD))


class TestKeyMap(unittest.TestCase):
    def test_keymap_matches_sym_keys(self):
        self.assertEqual(set(hw.KEYMAP.values()), set(hw.SYM_KEYS.keys()))
        self.assertEqual(hw.KEYMAP[(2, 0)], "HOME")
        self.assertEqual(hw.SYM_KEYS["HOME"], "EStdKeyDevice0")


if __name__ == "__main__":
    unittest.main()
