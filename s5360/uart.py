"""8250-like UART-A model used by the native hello path."""

from .hw import PHYS, Irq

LSR_THRE = 0x20
LSR_TEMT = 0x40
LSR_DR = 0x01
IER_ETBEI = 0x02
IER_ERBFI = 0x01

# UART functional clock: 156 MHz * N / M (mach-bcm215xx/clock-21553.c).
UART_PLL_HZ = 156_000_000
# Live CLKPWR values on the handset under CWM (2026-11-15).
TOTORO_UARTA_N = 0x3B
TOTORO_UARTA_M = 0x9C


def uart_clock_hz(n: int, m: int) -> int:
    return (UART_PLL_HZ // m) * n


def uart_divisor(n: int, m: int, baud: int) -> int:
    """Rounded 8250 divisor; mirrors bcm_uart_divisor() in bcm21553.c."""
    if not (n and m and baud):
        return 0
    clk = uart_clock_hz(n, m)
    return (clk + 8 * baud) // (16 * baud)


class Uart16550:
    def __init__(self, base: int = PHYS["uart_a"], irq: int = Irq.UARTA):
        self.base = base
        self.irq = irq
        self.ier = 0
        self.thr_log: list[int] = []
        self.rx: list[int] = []
        self.irq_pending = False

    def write8(self, offset: int, value: int) -> None:
        if offset == 0:  # THR when DLAB=0
            self.thr_log.append(value & 0xFF)
            if self.ier & IER_ETBEI:
                self.irq_pending = True
        elif offset == 1:
            self.ier = value & 0x0F

    def read8(self, offset: int) -> int:
        if offset == 0:
            if not self.rx:
                return 0
            return self.rx.pop(0)
        if offset == 5:  # LSR
            lsr = LSR_THRE | LSR_TEMT
            if self.rx:
                lsr |= LSR_DR
            return lsr
        if offset == 1:
            return self.ier
        return 0

    def text(self) -> str:
        return bytes(self.thr_log).decode("ascii", errors="replace")

    def push_rx(self, data: bytes) -> None:
        self.rx.extend(data)
        if self.ier & IER_ERBFI and data:
            self.irq_pending = True
