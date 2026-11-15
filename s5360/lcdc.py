"""Minimal LCDC list programmer for QVGA test bars."""

from .hw import PHYS, SCREEN_H, SCREEN_W, Irq

LCDC_CTRL = 0x00
LCDC_LIST = 0x08
LCDC_STATUS = 0x0C
LCDC_CTRL_EN = 0x1
LCDC_CTRL_TE = 0x2
LCDC_STAT_TE = 0x1


class Lcdc:
    def __init__(self, width: int = SCREEN_W, height: int = SCREEN_H):
        self.base = PHYS["lcdc"]
        self.width = width
        self.height = height
        self.ctrl = 0
        self.list_addr = 0
        self.fb = bytearray(width * height * 2)
        self.te = False

    def write32(self, offset: int, value: int) -> None:
        if offset == LCDC_CTRL:
            self.ctrl = value
        elif offset == LCDC_LIST:
            self.list_addr = value

    def tear(self) -> int:
        self.te = True
        return Irq.LCD_TEAR

    def blit_rgb565(self, pixels: bytes) -> None:
        n = min(len(pixels), len(self.fb))
        self.fb[:n] = pixels[:n]

    def test_bars(self) -> bytes:
        colors = (0xF800, 0x07E0, 0x001F, 0xFFFF)
        out = bytearray(self.width * self.height * 2)
        band = self.width // 4
        i = 0
        for _y in range(self.height):
            for x in range(self.width):
                c = colors[min(x // max(band, 1), 3)]
                out[i] = c & 0xFF
                out[i + 1] = c >> 8
                i += 2
        self.blit_rgb565(bytes(out))
        return bytes(out)
