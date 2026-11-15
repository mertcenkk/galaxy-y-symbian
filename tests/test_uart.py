"""8250-like UART model (s5360.uart)."""

import unittest

from s5360.uart import LSR_TEMT, LSR_THRE, Uart16550


class TestUart16550(unittest.TestCase):
    def test_thr_captures_text(self):
        u = Uart16550()
        for b in b"hi\r\n":
            u.write8(0, b)
        self.assertEqual(u.text(), "hi\r\n")

    def test_lsr_always_transmit_ready(self):
        u = Uart16550()
        lsr = u.read8(5)
        self.assertTrue(lsr & LSR_THRE)
        self.assertTrue(lsr & LSR_TEMT)

    def test_rx_fifo(self):
        u = Uart16550()
        u.push_rx(b"AB")
        self.assertEqual(u.read8(0), ord("A"))
        self.assertEqual(u.read8(0), ord("B"))
        self.assertEqual(u.read8(0), 0)  # empty

    def test_ier_write_read(self):
        u = Uart16550()
        u.write8(1, 0x02)
        self.assertEqual(u.read8(1), 0x02)

    def test_thr_irq_on_transmit_empty_enable(self):
        u = Uart16550()
        u.write8(1, 0x02)  # IER_ETBEI
        u.write8(0, ord("x"))
        self.assertTrue(u.irq_pending)


if __name__ == "__main__":
    unittest.main()
