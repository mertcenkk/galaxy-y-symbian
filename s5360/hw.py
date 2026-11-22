"""BCM21553 physical map and totoro board constants.

Numbers match Linux mach-bcm215xx hardware.h / irqs.h / board-totoro.c.
"""

from enum import IntEnum

IO_PHYSICAL = 0x00000000
IO_VIRTUAL_LINUX = 0xF0000000

SCREEN_W = 240
SCREEN_H = 320
DONOR_W = 360
DONOR_H = 640
CPU_HZ = 832_000_000
RAM_BYTES = 384 * 1024 * 1024
USABLE_RAM_BYTES = 290 * 1024 * 1024

PHYS = {
    "onenand": 0x00000000,
    "nand": 0x02000000,
    "dmac": 0x08020000,
    "lcdc": 0x08030000,
    "sdio1": 0x08110000,
    "sdio2": 0x08120000,
    "clkpwr": 0x08140000,
    "usb_hsotg": 0x08200000,
    "sdio3": 0x08400000,
    "emi": 0x08420000,
    "cam": 0x08440000,
    "dsi": 0x084A0000,
    "l210": 0x084A1000,
    "slptmr1": 0x08800000,
    "slptmr2": 0x08800100,
    "intc": 0x08810000,
    "uart_a": 0x08820000,
    "uart_b": 0x08821000,
    "uart_c": 0x08822000,
    "auxadc": 0x08830020,
    "gpt": 0x08830100,
    "sim1": 0x08860000,
    "syscfg": 0x08880000,
    "wdt": 0x088A0000,
    "i2c1": 0x088A0020,
    "i2c2": 0x088B0020,
    "i2s": 0x088C0000,
    "gpio": 0x088CE000,
    "keypad": 0x088CE080,
    "spi1": 0x088D0000,
    "i2c3": 0x088F0020,
    "auxmic": 0x08911000,
    "spi2": 0x08920000,
    "sim2": 0x08930000,
    "pwm": 0x08940000,
    "v3d": 0x08950000,
    "scratch": 0x28000000,
}


class Irq(IntEnum):
    WAKETMR = 0
    DSPIRQ = 1
    UARTA = 2
    UARTB = 3
    SIM1IF = 4
    KEYPAD = 5
    GPIO = 6
    I2C1 = 7
    NANDECC = 8
    WDOG1 = 9
    GPT1 = 11
    MICON = 12
    I2C2 = 13
    GRAPHICS = 16
    AUDIO = 18
    DSPFIQ = 19
    DMA = 20
    USBHSOTG = 21
    SPI = 24
    SDIO2 = 26
    SDIO1 = 27
    I2C3 = 29
    MICIN = 30
    WCDMA_L2 = 32
    WCDMA_IRQ = 33
    WCDMA_FIQ = 34
    UART_WAKE = 37
    SDIO3 = 57
    GPIO2 = 64
    WAKETMR2 = 65
    GPT2 = 68
    WDOG2 = 69
    UARTC = 72
    SPI2 = 73
    AUXADC = 77
    CAM_CCP2 = 81
    LCD_TEAR = 83
    SIM2IF = 84
    AUDVOC = 87
    IPC_A2C = 94
    IPC_C2A = 95


NUM_INTERNAL_IRQS = 96
GPIO_IRQ_BASE = NUM_INTERNAL_IRQS

INTC_IMSR = (0x00C, 0x10C, 0x18C)
INTC_VALID = (0xCDB53BEF, 0x824C7D20, 0xC7CFE33F)
GPT_AVAIL_BITMAP = 0x3F

GPIO_TSP_INT = 30
GPIO_TSP_SDA = 27
GPIO_TSP_SCL = 26
GPIO_PMU_IRQ = 34
# BCM4330 (board-totoro.c): WLAN and BT have separate power/reset lines
GPIO_WL_REG_ON = 24  # WLAN only ("BT reset and WLAN reset are not shared")
GPIO_WLAN_HOST_WAKE = 18
GPIO_WLAN_CLK_REQ = 37
GPIO_BT_N_RESET = 20  # BCMBLT_N_RESET_GPIO, low = reset
GPIO_BT_VREG = 21  # BCMBLT_VREG_GPIO, high = on
GPIO_HEADSET_BUTTON = 42
GPIO_SD_CD = 16
SD_CD_IRQ = GPIO_IRQ_BASE + GPIO_SD_CD  # 112

TOUCH_I2C_ADDRS = (0x20, 0x48)

KEYMAP = {
    (0, 0): "VOLUMEUP",
    (1, 0): "VOLUMEDOWN",
    (2, 0): "HOME",
    (2, 1): "MENU",
    (3, 1): "BACK",
}

SYM_KEYS = {
    "VOLUMEUP": "EStdKeyInc",
    "VOLUMEDOWN": "EStdKeyDec",
    "HOME": "EStdKeyDevice0",
    "MENU": "EStdKeyApplication0",
    "BACK": "EStdKeyNo",
}


def gpio_to_irq(gpio: int) -> int:
    return GPIO_IRQ_BASE + gpio


def io_p2v_linux(phys: int) -> int:
    return phys - IO_PHYSICAL + IO_VIRTUAL_LINUX
