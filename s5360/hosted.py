"""Hosted compositor: nHD Avkon buffer + Linux fb/evdev/SD."""

from dataclasses import dataclass, field
from pathlib import Path

from .hw import DONOR_H, DONOR_W, SCREEN_H, SCREEN_W, SYM_KEYS
from .screen import map_touch, scale_rgb565


HOME_ITEMS = ("Menu", "Contacts", "Messaging", "Photos", "Music", "Settings")


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def fill_rect(buf: bytearray, w: int, x0: int, y0: int, x1: int, y1: int, colour: int) -> None:
    lo, hi = colour & 0xFF, colour >> 8
    for y in range(max(0, y0), min(h := (len(buf) // (w * 2)), y1)):
        for x in range(max(0, x0), min(w, x1)):
            i = (y * w + x) * 2
            buf[i] = lo
            buf[i + 1] = hi


def fake_avkon_home(w: int = DONOR_W, h: int = DONOR_H) -> bytes:
    """Stand-in home screen used until a donor ROM is composed."""
    buf = bytearray(w * h * 2)
    fill_rect(buf, w, 0, 0, w, h, rgb565(0x10, 0x20, 0x40))
    fill_rect(buf, w, 0, 0, w, 36, rgb565(0x00, 0x00, 0x00))
    fill_rect(buf, w, 0, h - 48, w, h, rgb565(0x20, 0x20, 0x20))
    tile_w, tile_h = w // 3, (h - 84) // 2
    for i, _name in enumerate(HOME_ITEMS):
        col, row = i % 3, i // 3
        x, y = col * tile_w + 8, 44 + row * tile_h
        fill_rect(buf, w, x, y, x + tile_w - 16, y + tile_h - 16, rgb565(0x40, 0x80, 0xC0))
    return bytes(buf)


@dataclass
class HostedMachine:
    c_drive: Path
    e_drive: Path
    fb_path: Path | None = None
    donor_w: int = DONOR_W
    donor_h: int = DONOR_H
    panel_w: int = SCREEN_W
    panel_h: int = SCREEN_H
    last_touch: tuple[int, int] | None = None
    keys: list[str] = field(default_factory=list)
    panel: bytes = b""

    def boot(self) -> bytes:
        self.c_drive.mkdir(parents=True, exist_ok=True)
        self.e_drive.mkdir(parents=True, exist_ok=True)
        (self.c_drive / "sys").mkdir(exist_ok=True)
        (self.e_drive / "install").mkdir(exist_ok=True)
        frame = fake_avkon_home(self.donor_w, self.donor_h)
        self.panel = scale_rgb565(frame, self.donor_w, self.donor_h, self.panel_w, self.panel_h)
        if self.fb_path:
            self.fb_path.write_bytes(self.panel)
        return self.panel

    def touch(self, panel_x: int, panel_y: int) -> tuple[int, int]:
        self.last_touch = map_touch(panel_x, panel_y, self.panel_w, self.panel_h,
                                    self.donor_w, self.donor_h)
        return self.last_touch

    def key(self, linux_name: str, down: bool = True) -> str:
        sym = SYM_KEYS[linux_name]
        if down:
            self.keys.append(sym)
        return sym
