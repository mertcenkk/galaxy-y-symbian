"""Three-bank interrupt controller behaviour (s5360.intc)."""

import unittest

from s5360.hw import Irq
from s5360.intc import Intc


class TestIntc(unittest.TestCase):
    def setUp(self):
        self.intc = Intc()

    def test_initial_state_quiet(self):
        self.assertFalse(self.intc.cpu_irq_level())
        self.assertEqual(self.intc.pending_masked(), [])

    def test_raise_clear(self):
        self.intc.raise_irq(Irq.GPT1)
        self.intc.raise_irq(Irq.GPT1)  # idempotent
        self.assertEqual(self.intc.raw[0], 1 << int(Irq.GPT1))
        self.intc.clear_irq(Irq.GPT1)
        self.assertEqual(self.intc.raw[0], 0)

    def test_masking_gates_pending(self):
        self.intc.raise_irq(Irq.GPT1)
        self.assertNotIn(Irq.GPT1, self.intc.pending_masked())
        self.intc.enable(Irq.GPT1)
        self.assertIn(int(Irq.GPT1), self.intc.pending_masked())
        self.intc.disable(Irq.GPT1)
        self.assertNotIn(Irq.GPT1, self.intc.pending_masked())

    def test_invalid_source_masked_away(self):
        # IRQ 10 is an unassigned gap (WDOG1=9, GPT1=11) and is absent from
        # INTC_VALID bank 0, so even when enabled it must not surface.
        self.intc.enable(10)
        self.intc.raise_irq(10)
        self.assertNotIn(10, self.intc.pending_masked())
        self.assertFalse(self.intc.cpu_irq_level())

    def test_cpu_irq_level(self):
        self.intc.enable(Irq.UARTA)
        self.intc.raise_irq(Irq.UARTA)
        self.assertTrue(self.intc.cpu_irq_level())

    def test_imsr_read(self):
        self.intc.enable(Irq.GPT1)
        self.intc.raise_irq(Irq.GPT1)
        self.assertEqual(self.intc.imsr_read(0x00C), 1 << int(Irq.GPT1))
        self.assertEqual(self.intc.imsr_read(0x10C), 0)
        self.assertEqual(self.intc.imsr_read(0x18C), 0)
        self.assertEqual(self.intc.imsr_read(0x999), 0)

    def test_bank_out_of_range(self):
        with self.assertRaises(ValueError):
            self.intc.raise_irq(-1)
        with self.assertRaises(ValueError):
            self.intc.raise_irq(96)


if __name__ == "__main__":
    unittest.main()
