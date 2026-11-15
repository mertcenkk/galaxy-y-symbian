"""Late-bind audio, Wi-Fi, modem policy objects."""

from dataclasses import dataclass

from .hw import GPIO_WLAN_BT_REG_ON, Irq, PHYS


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
    reset_gpio = GPIO_WLAN_BT_REG_ON
    chip = "BCM4330"
    strategy = "optional-sdio-or-hosted-dhd"


@dataclass
class ModemPath:
    ipc_irqs = (int(Irq.IPC_A2C), int(Irq.IPC_C2A))
    wcdma_irq = int(Irq.WCDMA_IRQ)
    strategy = "canned-isi-hosted; native-radio-off"
    unbrick_bootimg = "E:/unbrick/boot.img"


def inventory() -> dict:
    a, w, m = AudioPath(), WifiPath(), ModemPath()
    return {
        "audio": a.__dict__,
        "wifi": w.__dict__,
        "modem": m.__dict__,
        "order": ["audio", "wifi", "modem"],
    }
