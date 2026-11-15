"""General-purpose timer channel model (s5360.gpt)."""

import unittest

from s5360.gpt import (
    GPT_CTRL,
    GPT_CTRL_EN,
    GPT_CTRL_IRQ,
    GPT_CTRL_PERIODIC,
    GPT_LOAD,
    GptChannel,
    gpt_available,
    hz_to_load,
)


class TestHzToLoad(unittest.TestCase):
    def test_1khz_from_32k(self):
        self.assertEqual(hz_to_load(1000), 32)

    def test_minimum_load_is_one(self):
        self.assertEqual(hz_to_load(100_000), 1)

    def test_zero_rejected(self):
        with self.assertRaises(ValueError):
            hz_to_load(0)


class TestGptChannel(unittest.TestCase):
    def test_periodic_tick(self):
        g = GptChannel()
        g.write32(GPT_LOAD, 3)
        g.write32(GPT_CTRL, GPT_CTRL_EN | GPT_CTRL_IRQ | GPT_CTRL_PERIODIC)
        fired = g.step(4)
        self.assertTrue(fired)
        self.assertTrue(g.irq_pending)
        self.assertEqual(g.ticks, 1)
        self.assertEqual(g.count, 3)  # reloaded for the next period

    def test_one_shot_disables(self):
        g = GptChannel()
        g.write32(GPT_LOAD, 1)
        g.write32(GPT_CTRL, GPT_CTRL_EN | GPT_CTRL_IRQ)  # no PERIODIC
        fired = g.step(2)
        self.assertTrue(fired)
        self.assertEqual(g.ticks, 1)
        self.assertFalse(g.ctrl & GPT_CTRL_EN)

    def test_disabled_timer_never_fires(self):
        g = GptChannel()
        g.write32(GPT_LOAD, 1)
        # CTRL stays 0 (disabled)
        self.assertFalse(g.step(5))
        self.assertEqual(g.ticks, 0)

    def test_ctrl_write_clear_clears_pending(self):
        g = GptChannel()
        g.write32(GPT_LOAD, 1)
        g.write32(GPT_CTRL, GPT_CTRL_EN | GPT_CTRL_IRQ)
        g.step(2)
        self.assertTrue(g.irq_pending)
        g.write32(GPT_CTRL, 0)
        self.assertFalse(g.irq_pending)

    def test_readback(self):
        g = GptChannel()
        g.write32(GPT_LOAD, 7)
        self.assertEqual(g.read32(GPT_LOAD), 7)
        g.write32(GPT_CTRL, GPT_CTRL_EN)
        self.assertEqual(g.read32(GPT_CTRL), GPT_CTRL_EN)
        self.assertEqual(g.read32(0x99), 0)


class TestAvailability(unittest.TestCase):
    def test_bitmap_channels(self):
        self.assertTrue(gpt_available(0))
        self.assertTrue(gpt_available(5))
        self.assertFalse(gpt_available(6))
        self.assertFalse(gpt_available(31))


if __name__ == "__main__":
    unittest.main()
