"""Three-bank BCM21553 interrupt controller."""

from .hw import INTC_IMSR, INTC_VALID, NUM_INTERNAL_IRQS


class Intc:
    def __init__(self):
        self.raw = [0, 0, 0]
        self.mask = [0, 0, 0]  # 1 = enabled

    def _bank(self, irq: int) -> tuple[int, int]:
        if irq < 0 or irq >= NUM_INTERNAL_IRQS:
            raise ValueError(irq)
        return irq // 32, irq % 32

    def raise_irq(self, irq: int) -> None:
        b, bit = self._bank(irq)
        self.raw[b] |= 1 << bit

    def clear_irq(self, irq: int) -> None:
        b, bit = self._bank(irq)
        self.raw[b] &= ~(1 << bit)

    def enable(self, irq: int) -> None:
        b, bit = self._bank(irq)
        self.mask[b] |= 1 << bit

    def disable(self, irq: int) -> None:
        b, bit = self._bank(irq)
        self.mask[b] &= ~(1 << bit)

    def pending_masked(self) -> list[int]:
        out = []
        for b in range(3):
            live = self.raw[b] & self.mask[b] & INTC_VALID[b]
            for bit in range(32):
                if live & (1 << bit):
                    out.append(b * 32 + bit)
        return out

    def cpu_irq_level(self) -> bool:
        return bool(self.pending_masked())

    def imsr_read(self, offset: int) -> int:
        for i, off in enumerate(INTC_IMSR):
            if offset == off:
                return self.raw[i] & self.mask[i] & INTC_VALID[i]
        return 0
