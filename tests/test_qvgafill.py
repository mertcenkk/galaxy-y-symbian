"""tools/totoro/qvgafill.py + qvgascale.c: the 5800 Qvga layout pack completed for a 240x320 screen.

Regression for "akncapserver Killed -20 at a 240x320 screen" (incomplete CDL instances) and for the
scaling of the Qhd_touch lines borrowed for it. The scaler is the C that runs on the phone, built
for the host (skipped without a C compiler)."""

import ctypes
import importlib.util
import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools" / "totoro"
spec = importlib.util.spec_from_file_location("qvgafill", TOOLS / "qvgafill.py")
qvgafill = importlib.util.module_from_spec(spec)
spec.loader.exec_module(qvgafill)

TWO_THIRDS, HALF = 43691, 32768


def build_scaler():
    cc = shutil.which("gcc") or shutil.which("cc")
    if not cc:
        return None
    out = Path(tempfile.mkdtemp()) / "qvgascale.so"
    r = subprocess.run([cc, "-shared", "-fPIC", "-O2", "-o", str(out), str(TOOLS / "qvgascale.c")],
                       capture_output=True)
    if r.returncode:
        return None
    lib = ctypes.CDLL(str(out))
    lib.qvga_scale_px.restype = ctypes.c_int
    lib.qvga_scale_value.restype = ctypes.c_uint16
    return lib


LIB = build_scaler()


@unittest.skipIf(LIB is None, "no host C compiler")
class TestScaleCurve(unittest.TestCase):
    def px(self, x, r):
        return LIB.qvga_scale_px(x, r)

    def test_full_extent_is_the_screen(self):
        self.assertEqual(self.px(360, TWO_THIRDS), 240)
        self.assertEqual(self.px(640, HALF), 320)

    def test_grid_still_tiles(self):
        # regression (handset 2026-11-21): the dialler's keys overlapped when sizes were scaled 0.79 and
        # positions by the screen ratio. Three 120-px keys across 360 px must stay inside 240.
        for k in range(3):
            l, w = self.px(120 * k, TWO_THIRDS), self.px(120, TWO_THIRDS)
            self.assertLessEqual(l + w, self.px(120 * (k + 1), TWO_THIRDS) + 1)
        self.assertLessEqual(self.px(240, TWO_THIRDS) + self.px(120, TWO_THIRDS), 240)

    def test_never_zero(self):
        self.assertEqual(self.px(1, HALF), 1)

    def test_negative_symmetric(self):
        self.assertEqual(self.px(-50, TWO_THIRDS), -self.px(50, TWO_THIRDS))

    def test_value_encoding(self):
        v = lambda x: LIB.qvga_scale_value(ctypes.c_uint16(x), HALF)
        self.assertEqual(v(0xC004), 0xC004)                       # empty stays empty
        self.assertEqual(v(0x4000 - 10), 0x4000 - 5)              # p-10 -> p-5
        self.assertEqual(v(0x4000), 0x4000)                       # p
        self.assertEqual(v(0xFFF6), 0xFFFB)                       # -10 -> -5
        self.assertEqual(v(0x0280), 320)                          # 640 -> 320

    def test_line_and_font(self):
        class Desc(ctypes.Structure):
            _fields_ = [("fn", ctypes.c_uint32), ("kind", ctypes.c_uint16), ("land", ctypes.c_uint16)]
        buf = (ctypes.c_uint8 * 32)()
        vals = [215, 0x13, 0x31, 0x13, 0xC004, 0x4000 - 37, 34, 2]   # C l t r b W H J
        struct.pack_into("<8HI", buf, 12, *vals, 0x84400003)        # font: 34 px
        LIB.qvga_scale(buf, ctypes.byref(Desc(0, 1, 0)))
        out = struct.unpack_from("<8HI", bytes(buf), 12)
        self.assertEqual(out[0], 215)                                # colour untouched
        self.assertEqual(out[4], 0xC004)
        self.assertEqual(out[7], 2)                                  # justification untouched
        self.assertEqual((out[8] >> 21) & 0x7F, 17)                  # 34 px font -> 27, capped at H 17
        self.assertEqual(out[1], 13)                                 # l 19 -> 13 (x 2/3)
        self.assertEqual(out[6], 17)                                 # H 34 -> 17 (y 1/2)

    def test_font_never_taller_than_line(self):
        # regression (QEMU 2026-11-21): the dialler's digits, font 58 px in a 58-px line, came out
        # 46 px in a 29-px line and were not drawn
        class Desc(ctypes.Structure):
            _fields_ = [("fn", ctypes.c_uint32), ("kind", ctypes.c_uint16), ("land", ctypes.c_uint16)]
        buf = (ctypes.c_uint8 * 32)()
        struct.pack_into("<8HI", buf, 12, 215, 20, 26, 20, 0xC004, 0xC004, 58, 3, 0x87400001)
        LIB.qvga_scale(buf, ctypes.byref(Desc(0, 1, 0)))
        out = struct.unpack_from("<8HI", bytes(buf), 12)
        self.assertEqual(out[6], 29)
        self.assertEqual((out[8] >> 21) & 0x7F, 29)
        self.assertEqual(out[8] & ~(0x7F << 21), 0x87400001 & ~(0x7F << 21))   # other font bits kept


class TestAssembly(unittest.TestCase):
    def test_tables_and_thunks(self):
        tables = [("table_1", 0x810DAF2C, 0x81107700, ["0x810d86fd", "thunk_0", "0x8123571d"])]
        descs = {(0x8123571D, 0, False): "thunk_0"}
        s = qvgafill.assembly(tables, descs)
        self.assertIn("table_1:", s)
        self.assertIn(".word 0x810d86fd, thunk_0, 0x8123571d", s)
        self.assertIn("thunk_0:", s)
        self.assertIn("d_thunk_0:", s)
        self.assertIn(".word 0x8123571d", s)
        self.assertIn("bl qvga_scale", s)

    def test_thumb_bl_decode(self):
        # bl 0x810da5d8 at 0x810d8706 (f001 ff67), the Qvga pack's first API thunk
        img = bytearray(0x100)
        struct.pack_into("<HH", img, 0x06, 0xF001, 0xFF67)
        core = qvgafill.Core(bytes(img))
        base = 0x810D8700
        saved = qvgafill.B			# the bytes stand for ROM from `base` in this check
        try:
            qvgafill.B = base
            self.assertEqual(core.bl(base + 6), (0x810DA5D8, False))
        finally:
            qvgafill.B = saved


if __name__ == "__main__":
    unittest.main()
