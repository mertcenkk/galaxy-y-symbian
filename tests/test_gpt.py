"""BCM21553 GPT block model (s5360.gpt), layout from plat-bcmap/gpt.c."""

import unittest

from s5360.gpt import (
    GPT_CSR,
    GPT_CSR_CLKSEL,
    GPT_CSR_CLKSEL1,
    GPT_CSR_EN,
    GPT_CSR_INT_EN,
    GPT_CSR_INT_FLAG,
    GPT_CSR_TIMER_PWRON,
    GPT_ISR,
    GPT_RELOAD,
    GPT_VALUE,
    GptBlock,
    clock_hz,
    gpt_available,
    hz_to_load,
)

RUN = GPT_CSR_TIMER_PWRON | GPT_CSR_EN | GPT_CSR_INT_EN


class TestLayout(unittest.TestCase):
    def test_offsets_match_linux(self):
        self.assertEqual(GPT_ISR, 0x00)
        self.assertEqual(GPT_CSR(0), 0x04)
        self.assertEqual(GPT_RELOAD(1), 0x18)
        self.assertEqual(GPT_VALUE(5), 0x5C)
        self.assertEqual(GPT_CSR_EN, 0x80000000)
        self.assertEqual(GPT_CSR_INT_EN, 0x08000000)
        self.assertEqual(GPT_CSR_TIMER_PWRON, 0x01000000)

    def test_clock_select(self):
        self.assertEqual(clock_hz(0), 32_768)
        self.assertEqual(clock_hz(GPT_CSR_CLKSEL1), 1_000_000)
        self.assertEqual(clock_hz(GPT_CSR_CLKSEL), 26_000_000)


class TestHzToLoad(unittest.TestCase):
    def test_1khz_from_32k(self):
        self.assertEqual(hz_to_load(1000), 32)

    def test_minimum_load_is_one(self):
        self.assertEqual(hz_to_load(100_000), 1)

    def test_zero_rejected(self):
        with self.assertRaises(ValueError):
            hz_to_load(0)


class TestGptBlock(unittest.TestCase):
    def test_auto_reload_tick(self):
        g = GptBlock()
        g.write32(GPT_RELOAD(1), 3)
        g.write32(GPT_CSR(1), RUN)
        self.assertTrue(g.step(4))
        self.assertTrue(g.irq_pending())
        self.assertEqual(g.ch[1].ticks, 1)
        self.assertEqual(g.read32(GPT_VALUE(1)), 3)  # reloaded

    def test_isr_bit_and_w1c(self):
        g = GptBlock()
        g.write32(GPT_RELOAD(1), 1)
        g.write32(GPT_CSR(1), RUN)
        g.step(2)
        self.assertEqual(g.read32(GPT_ISR), 1 << 1)
        g.write32(GPT_CSR(1), g.read32(GPT_CSR(1)) | GPT_CSR_INT_FLAG)
        self.assertEqual(g.read32(GPT_ISR), 0)
        self.assertTrue(g.read32(GPT_CSR(1)) & GPT_CSR_EN)  # still running

    def test_needs_power_on(self):
        g = GptBlock()
        g.write32(GPT_RELOAD(0), 1)
        g.write32(GPT_CSR(0), GPT_CSR_EN | GPT_CSR_INT_EN)  # no PWRON
        self.assertFalse(g.step(5))
        self.assertEqual(g.ch[0].ticks, 0)

    def test_disabled_timer_never_fires(self):
        g = GptBlock()
        g.write32(GPT_RELOAD(0), 1)
        self.assertFalse(g.step(5))

    def test_flag_without_int_en_is_silent(self):
        g = GptBlock()
        g.write32(GPT_RELOAD(2), 1)
        g.write32(GPT_CSR(2), GPT_CSR_TIMER_PWRON | GPT_CSR_EN)
        self.assertFalse(g.step(2))
        self.assertEqual(g.read32(GPT_ISR), 1 << 2)
        self.assertFalse(g.irq_pending())

    def test_isr_is_read_only(self):
        g = GptBlock()
        g.write32(GPT_ISR, 0xFF)
        self.assertEqual(g.read32(GPT_ISR), 0)


class TestAvailability(unittest.TestCase):
    def test_bitmap_channels(self):
        self.assertTrue(gpt_available(0))
        self.assertTrue(gpt_available(5))
        self.assertFalse(gpt_available(6))
        self.assertFalse(gpt_available(31))


if __name__ == "__main__":
    unittest.main()
