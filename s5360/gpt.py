"""BCM21553 general-purpose timer block, as programmed by plat-bcmap/gpt.c.

Layout (base 0x08830100):
  0x00              ISR: bit n set while channel n's terminal count is pending
  0x10*n + 0x04     CSR(n): control/status
  0x10*n + 0x08     RELOAD(n)
  0x10*n + 0x0C     VALUE(n): current down-counter

The counter reloads automatically (Linux's one-shot mode is software:
the ISR clears EN). INT_FLAG in CSR is write-1-to-clear. All channels
share IRQ_GPT1. Linux uses channel 1 as its clock event; so do we.
"""

from .hw import PHYS, Irq, GPT_AVAIL_BITMAP

GPT_ISR = 0x00
GPT_NUM = 6
GPT_TICK_CHANNEL = 1

GPT_CSR_EN = 1 << 31
GPT_CSR_CLKSEL = 1 << 30       # 26 MHz
GPT_CSR_INT_EN = 1 << 27
GPT_CSR_CLKSEL1 = 1 << 25      # 1 MHz
GPT_CSR_TIMER_PWRON = 1 << 24
GPT_CSR_INT_FLAG = 1 << 0      # W1C


def GPT_CSR(n: int) -> int:
    return 0x10 * n + 0x04


def GPT_RELOAD(n: int) -> int:
    return 0x10 * n + 0x08


def GPT_VALUE(n: int) -> int:
    return 0x10 * n + 0x0C


def clock_hz(csr: int) -> int:
    if csr & GPT_CSR_CLKSEL:
        return 26_000_000
    if csr & GPT_CSR_CLKSEL1:
        return 1_000_000
    return 32_768


class _Channel:
    def __init__(self) -> None:
        self.csr = 0
        self.reload = 0
        self.value = 0
        self.ticks = 0


class GptBlock:
    def __init__(self, irq: int = Irq.GPT1):
        self.irq = irq
        self.ch = [_Channel() for _ in range(GPT_NUM)]

    @staticmethod
    def _decode(offset: int) -> tuple[int, int]:
        n, reg = divmod(offset - 0x04, 0x10)
        return n, reg + 0x04

    def write32(self, offset: int, value: int) -> None:
        value &= 0xFFFFFFFF
        if offset == GPT_ISR:
            return  # read-only summary
        n, reg = self._decode(offset)
        if not 0 <= n < GPT_NUM:
            return
        c = self.ch[n]
        if reg == 0x04:
            flag = c.csr & GPT_CSR_INT_FLAG
            if value & GPT_CSR_INT_FLAG:
                flag = 0  # write 1 clears
            starting = (value & GPT_CSR_EN) and not (c.csr & GPT_CSR_EN)
            c.csr = (value & ~GPT_CSR_INT_FLAG) | flag
            if starting:
                c.value = c.reload
        elif reg == 0x08:
            c.reload = value
            c.value = value

    def read32(self, offset: int) -> int:
        if offset == GPT_ISR:
            return self.isr()
        n, reg = self._decode(offset)
        if not 0 <= n < GPT_NUM:
            return 0
        c = self.ch[n]
        return {0x04: c.csr, 0x08: c.reload, 0x0C: c.value}.get(reg, 0)

    def isr(self) -> int:
        return sum(1 << n for n, c in enumerate(self.ch)
                   if c.csr & GPT_CSR_INT_FLAG)

    def irq_pending(self) -> bool:
        return any((c.csr & GPT_CSR_INT_FLAG) and (c.csr & GPT_CSR_INT_EN)
                   for c in self.ch)

    def step(self, cycles: int = 1) -> bool:
        """Advance every running channel. Returns True if an IRQ fired."""
        fired = False
        for c in self.ch:
            need = GPT_CSR_EN | GPT_CSR_TIMER_PWRON
            if (c.csr & need) != need or c.reload == 0:
                continue
            for _ in range(cycles):
                if c.value == 0:
                    c.ticks += 1
                    c.csr |= GPT_CSR_INT_FLAG
                    if c.csr & GPT_CSR_INT_EN:
                        fired = True
                    c.value = c.reload
                else:
                    c.value -= 1
        return fired


def hz_to_load(tick_hz: int, gpt_clk: int = 32_768) -> int:
    if tick_hz <= 0:
        raise ValueError("tick_hz")
    return max(1, gpt_clk // tick_hz)


def gpt_available(channel: int) -> bool:
    return bool(GPT_AVAIL_BITMAP & (1 << channel))


GPT_BASE = PHYS["gpt"]
