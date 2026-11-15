"""BCM21553 LCDC model: a DBI/8080 command + data FIFO into the panel.

The controller does not scan out a framebuffer. Software (or DMA) writes
MIPI DCS commands to CMDR and parameters/pixels to DATR; the panel's own
GRAM holds the image. Registers from drivers/video/broadcom/dss/bcm215xx/
reg_lcdc.h and plat-bcmap/include/plat/rdb/brcm_rdb_lcdc.h.

This model plays both the LCDC and a DCS panel (ILI9341/S6D04H0 class):
0x2A/0x2B set the window, 0x2C starts a memory write, then each DATR
write is one pixel (xRGB8888 when CR.UNPACKED_RGB888 is set).
"""

from .hw import PHYS, SCREEN_H, SCREEN_W, Irq

LCDC_CMDR = 0x00
LCDC_DATR = 0x04
LCDC_CR = 0x18
LCDC_STATUS = 0x1C

LCDC_CR_UNPACKED_RGB888 = 1 << 7
LCDC_STATUS_FIFO_EMPTY = 1 << 31
LCDC_STATUS_FIFO_FULL = 1 << 30

DCS_SET_COLUMN = 0x2A
DCS_SET_PAGE = 0x2B
DCS_WRITE_MEMORY = 0x2C

TEST_BAR_COLOURS = (0x00FF0000, 0x0000FF00, 0x000000FF, 0x00FFFFFF)


class Lcdc:
    def __init__(self, width: int = SCREEN_W, height: int = SCREEN_H):
        self.base = PHYS["lcdc"]
        self.width = width
        self.height = height
        self.cr = 0
        self.gram = [0] * (width * height)  # panel GRAM, xRGB8888
        self.te = False
        self._cmd: int | None = None
        self._params: list[int] = []
        self.col = (0, width - 1)
        self.page = (0, height - 1)
        self._x = self._y = 0
        self.commands: list[int] = []

    # -- register interface ------------------------------------------
    def write32(self, offset: int, value: int) -> None:
        value &= 0xFFFFFFFF
        if offset == LCDC_CMDR:
            self._command(value & 0xFF)
        elif offset == LCDC_DATR:
            self._data(value)
        elif offset == LCDC_CR:
            self.cr = value

    def read32(self, offset: int) -> int:
        if offset == LCDC_CR:
            return self.cr
        if offset == LCDC_STATUS:
            return LCDC_STATUS_FIFO_EMPTY  # the model drains instantly
        return 0

    # -- panel side --------------------------------------------------
    def _command(self, cmd: int) -> None:
        self.commands.append(cmd)
        self._cmd = cmd
        self._params = []
        if cmd == DCS_WRITE_MEMORY:
            self._x, self._y = self.col[0], self.page[0]

    def _data(self, value: int) -> None:
        if self._cmd in (DCS_SET_COLUMN, DCS_SET_PAGE):
            self._params.append(value & 0xFF)
            if len(self._params) == 4:
                p = self._params
                rng = ((p[0] << 8) | p[1], (p[2] << 8) | p[3])
                if self._cmd == DCS_SET_COLUMN:
                    self.col = rng
                else:
                    self.page = rng
        elif self._cmd == DCS_WRITE_MEMORY:
            self._pixel(value)

    def _pixel(self, value: int) -> None:
        if not self.cr & LCDC_CR_UNPACKED_RGB888:
            # 16-bit RGB565 data -> xRGB8888
            v = value & 0xFFFF
            r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
            value = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2)
        if self._y <= self.page[1] and 0 <= self._y < self.height and 0 <= self._x < self.width:
            self.gram[self._y * self.width + self._x] = value & 0x00FFFFFF
        self._x += 1
        if self._x > self.col[1]:
            self._x = self.col[0]
            self._y += 1

    def tear(self) -> int:
        self.te = True
        return Irq.LCD_TEAR


def draw_test_bars(lcd: Lcdc) -> None:
    """Same register sequence as bcm_lcdc_test_bars() in bcm21553.c."""
    w, h = lcd.width, lcd.height
    lcd.write32(LCDC_CMDR, DCS_SET_COLUMN)
    for b in (0, 0, (w - 1) >> 8, (w - 1) & 0xFF):
        lcd.write32(LCDC_DATR, b)
    lcd.write32(LCDC_CMDR, DCS_SET_PAGE)
    for b in (0, 0, (h - 1) >> 8, (h - 1) & 0xFF):
        lcd.write32(LCDC_DATR, b)
    lcd.write32(LCDC_CMDR, DCS_WRITE_MEMORY)
    lcd.write32(LCDC_CR, lcd.read32(LCDC_CR) | LCDC_CR_UNPACKED_RGB888)
    band = w // 4
    for _y in range(h):
        for x in range(w):
            lcd.write32(LCDC_DATR, TEST_BAR_COLOURS[min(x // band, 3)])
    lcd.write32(LCDC_CR, lcd.read32(LCDC_CR) & ~LCDC_CR_UNPACKED_RGB888)
