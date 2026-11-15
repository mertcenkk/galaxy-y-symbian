"""Native bring-up sequence gate (s5360.native)."""

import unittest

from s5360.native import HELLO, bring_up, uart_hello


class TestNativeBringUp(unittest.TestCase):
    def test_uart_hello(self):
        self.assertEqual(uart_hello(), HELLO.decode("ascii"))

    def test_bring_up_summary(self):
        s = bring_up()
        self.assertEqual(s["hello"], "totoro eka2")
        self.assertEqual(s["tick"], 1)
        self.assertTrue(s["polled"])
        self.assertEqual(s["isr_after_ack"], 0)
        self.assertEqual(s["load"], 32)
        self.assertEqual(s["pixels"], 240 * 320)
        self.assertEqual(s["corners"], (0x00FF0000, 0x00FFFFFF))
        self.assertTrue(s["cpu_irq"])
        self.assertIn(11, s["irqs"])  # GPT1
        self.assertIn(83, s["irqs"])  # LCD_TEAR


if __name__ == "__main__":
    unittest.main()
