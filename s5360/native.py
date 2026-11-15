"""Native bring-up sequence: UART hello, INTC, GPT tick, LCD bars."""

from .gpt import GPT_CTRL, GPT_CTRL_EN, GPT_CTRL_IRQ, GPT_CTRL_PERIODIC, GPT_LOAD, GptChannel, hz_to_load
from .hw import Irq
from .intc import Intc
from .lcdc import Lcdc
from .uart import Uart16550


HELLO = b"totoro eka2\r\n"


def uart_hello(uart: Uart16550 | None = None) -> str:
    uart = uart or Uart16550()
    for b in HELLO:
        uart.write8(0, b)
    return uart.text()


def bring_up() -> dict:
    uart = Uart16550()
    intc = Intc()
    gpt = GptChannel()
    lcd = Lcdc()

    text = uart_hello(uart)
    intc.enable(Irq.UARTA)
    intc.enable(Irq.GPT1)
    intc.enable(Irq.LCD_TEAR)

    load = hz_to_load(1000)
    gpt.write32(GPT_LOAD, load)
    gpt.write32(GPT_CTRL, GPT_CTRL_EN | GPT_CTRL_IRQ | GPT_CTRL_PERIODIC)
    # expire one period
    gpt.step(load + 1)
    if gpt.irq_pending:
        intc.raise_irq(Irq.GPT1)

    lcd.write32(0, 0x3)  # EN|TE
    bars = lcd.test_bars()
    intc.raise_irq(lcd.tear())

    return {
        "hello": text.strip(),
        "tick": gpt.ticks,
        "irqs": intc.pending_masked(),
        "cpu_irq": intc.cpu_irq_level(),
        "fb_bytes": len(bars),
        "load": load,
    }
