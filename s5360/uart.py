"""8250-like UART-A model used by the native hello path."""

from .hw import PHYS, Irq

LSR_THRE = 0x20
LSR_TEMT = 0x40
LSR_DR = 0x01
IER_ETBEI = 0x02
IER_ERBFI = 0x01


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
