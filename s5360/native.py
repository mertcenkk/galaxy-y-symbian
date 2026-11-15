"""Native bring-up sequence: UART hello, INTC, GPT tick, LCD bars.

Mirrors bcm_boot_main() in assp-bcm21553/src/boot_stub.c.
"""

from .gpt import (
    GPT_CSR,
    GPT_CSR_EN,
    GPT_CSR_INT_EN,
    GPT_CSR_INT_FLAG,
    GPT_CSR_TIMER_PWRON,
    GPT_ISR,
    GPT_RELOAD,
    GPT_TICK_CHANNEL,
    GptBlock,
    hz_to_load,
)
from .hw import Irq
from .intc import Intc
from .lcdc import Lcdc, draw_test_bars
from .uart import Uart16550


HELLO = b"totoro eka2\r\n"


def uart_hello(uart: Uart16550 | None = None) -> str:
    uart = uart or Uart16550()
    for b in HELLO:
        uart.write8(0, b)
    return uart.text()


def gpt_start_1khz(gpt: GptBlock) -> int:
    n = GPT_TICK_CHANNEL
    load = hz_to_load(1000)
    gpt.write32(GPT_CSR(n), GPT_CSR_TIMER_PWRON)
    gpt.write32(GPT_RELOAD(n), load)
    gpt.write32(GPT_CSR(n), GPT_CSR_TIMER_PWRON | GPT_CSR_INT_EN
                | GPT_CSR_INT_FLAG | GPT_CSR_EN)
    return load


def gpt_poll_tick(gpt: GptBlock) -> bool:
    n = GPT_TICK_CHANNEL
    if not gpt.read32(GPT_ISR) & (1 << n):
        return False
    gpt.write32(GPT_CSR(n), gpt.read32(GPT_CSR(n)) | GPT_CSR_INT_FLAG)
    return True


def bring_up() -> dict:
    uart = Uart16550()
    intc = Intc()
    gpt = GptBlock()
    lcd = Lcdc()

    text = uart_hello(uart)
    intc.enable(Irq.UARTA)
    intc.enable(Irq.GPT1)
    intc.enable(Irq.LCD_TEAR)

    load = gpt_start_1khz(gpt)
    gpt.step(load + 1)                 # expire one period
    if gpt.irq_pending():
        intc.raise_irq(Irq.GPT1)
    ticked = gpt_poll_tick(gpt)

    draw_test_bars(lcd)
    intc.raise_irq(lcd.tear())

    return {
        "hello": text.strip(),
        "tick": gpt.ch[GPT_TICK_CHANNEL].ticks,
        "polled": ticked,
        "isr_after_ack": gpt.read32(GPT_ISR),
        "irqs": intc.pending_masked(),
        "cpu_irq": intc.cpu_irq_level(),
        "pixels": len(lcd.gram),
        "corners": (lcd.gram[0], lcd.gram[lcd.width - 1]),
        "load": load,
    }
