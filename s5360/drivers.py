"""Late-bind audio, Wi-Fi, modem policy objects."""

from dataclasses import dataclass

from .hw import GPIO_BT_N_RESET, GPIO_BT_VREG, GPIO_WL_REG_ON, Irq, PHYS


@dataclass
class AudioPath:
    i2s = PHYS["i2s"]
    vocoder_irq = int(Irq.AUDVOC)
    headset_gpio = 42
    strategy = "pcm-i2s-first-no-dsp"


@dataclass
class WifiPath:
    sdio = PHYS["sdio1"]
    irq = int(Irq.SDIO1)
    reset_gpio = GPIO_WL_REG_ON
    chip = "BCM4330"
    strategy = "optional-sdio-or-hosted-dhd"


@dataclass
class BluetoothPath:
    uart = PHYS["uart_b"]
    irq = int(Irq.UARTB)
    vreg_gpio = GPIO_BT_VREG
    reset_gpio = GPIO_BT_N_RESET
    chip = "BCM4330"
    strategy = "h4-uart-b; bc02-ldd-standin-for-5800-hci"


@dataclass
class ModemPath:
    ipc_irqs = (int(Irq.IPC_A2C), int(Irq.IPC_C2A))
    wcdma_irq = int(Irq.WCDMA_IRQ)
    strategy = "canned-isi-hosted; native-radio-off"
    unbrick_bootimg = "E:/unbrick/boot.img"


def inventory() -> dict:
    a, b, w, m = AudioPath(), BluetoothPath(), WifiPath(), ModemPath()
    return {
        "audio": a.__dict__,
        "bluetooth": b.__dict__,
        "wifi": w.__dict__,
        "modem": m.__dict__,
        "order": ["audio", "bluetooth", "wifi", "modem"],
    }
