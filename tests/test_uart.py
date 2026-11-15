"""8250-like UART model (s5360.uart)."""

import unittest

from s5360.uart import (
    LSR_TEMT,
    LSR_THRE,
    TOTORO_UARTA_M,
    TOTORO_UARTA_N,
    Uart16550,
    uart_clock_hz,
    uart_divisor,
)


class TestUartClock(unittest.TestCase):
    def test_live_clock_is_59mhz(self):
        self.assertEqual(uart_clock_hz(TOTORO_UARTA_N, TOTORO_UARTA_M), 59_000_000)

    def test_115200_divisor_and_error(self):
        div = uart_divisor(TOTORO_UARTA_N, TOTORO_UARTA_M, 115200)
        self.assertEqual(div, 32)
        actual = uart_clock_hz(TOTORO_UARTA_N, TOTORO_UARTA_M) / (16 * div)
        self.assertLess(abs(actual - 115200) / 115200, 0.01)

    def test_linux_13mhz_platform_rate(self):
        # device.c's static uartclk = 13 MHz -> divisor 7 at 115200
        self.assertEqual(uart_divisor(1, 12, 115200), 7)

    def test_zero_guard(self):
        self.assertEqual(uart_divisor(0, 12, 115200), 0)
        self.assertEqual(uart_divisor(1, 0, 115200), 0)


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
