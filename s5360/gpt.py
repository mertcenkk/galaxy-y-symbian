"""General-purpose timer (GPT1) for the 1 kHz nanokernel tick."""

from .hw import PHYS, Irq, GPT_AVAIL_BITMAP

# Software model of one compare channel. Linux programs GPT at 0x08830100.
GPT_CTRL = 0x00
GPT_LOAD = 0x04
GPT_COUNT = 0x08
GPT_CTRL_EN = 0x01
GPT_CTRL_IRQ = 0x02
GPT_CTRL_PERIODIC = 0x04


class GptChannel:
    def __init__(self, irq: int = Irq.GPT1):
        self.irq = irq
        self.ctrl = 0
        self.load = 0
        self.count = 0
        self.irq_pending = False
        self.ticks = 0

    def write32(self, offset: int, value: int) -> None:
        value &= 0xFFFFFFFF
        if offset == GPT_CTRL:
            self.ctrl = value
            if not (value & GPT_CTRL_EN):
                self.irq_pending = False
        elif offset == GPT_LOAD:
            self.load = value
            self.count = value

    def read32(self, offset: int) -> int:
        if offset == GPT_CTRL:
            return self.ctrl
        if offset == GPT_LOAD:
            return self.load
        if offset == GPT_COUNT:
            return self.count
        return 0

    def step(self, cycles: int = 1) -> bool:
        """Advance the counter. Returns True if IRQ fired."""
        if not (self.ctrl & GPT_CTRL_EN) or self.load == 0:
            return False
        fired = False
        for _ in range(cycles):
            if self.count == 0:
                self.ticks += 1
                if self.ctrl & GPT_CTRL_IRQ:
                    self.irq_pending = True
                    fired = True
                if self.ctrl & GPT_CTRL_PERIODIC:
                    self.count = self.load
                else:
                    self.ctrl &= ~GPT_CTRL_EN
                    break
            else:
                self.count -= 1
        return fired


def hz_to_load(tick_hz: int, gpt_clk: int = 32_768) -> int:
    if tick_hz <= 0:
        raise ValueError("tick_hz")
    return max(1, gpt_clk // tick_hz)


def gpt_available(channel: int) -> bool:
    return bool(GPT_AVAIL_BITMAP & (1 << channel))


GPT_BASE = PHYS["gpt"]
