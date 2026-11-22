"""baseport/totoro/fb/lcd_filter.h: LCD.DLL's filtered 360x640 -> 240x320 downscale (lcd.filter).

The header is built for the host with a harness that walks the screen in 3x2 blocks through the same
per-rotation strides as DLcdPowerHandler::ComposeFiltered (syborg_fb.cpp). Checked against a Python
reference of the arithmetic, in all four picture rotations. Skipped without a C compiler."""

import ctypes
import random
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

FB = Path(__file__).resolve().parent.parent / "baseport" / "totoro" / "fb"
SW, SH, PW, PH = 360, 640, 240, 320

HARNESS = r"""
#include "lcd_filter.h"
/* picture: the frame buffer as LCD.DLL reads it, `rot` quarter turns from the screen (syborg_fb.c),
   rows of `pitch` words; out: 240x320 panel */
void compose(const unsigned int* p, int pitch, int rot, unsigned int* out)
	{
	const int pw = (rot & 1) ? 640 : 360, ph = (rot & 1) ? 360 : 640;
	int dx, dy, bx, by;
	switch (rot)
		{
	case 0:  dx = 1;      dy = pitch;  break;
	case 1:  dx = -pitch; dy = 1;      break;
	case 2:  dx = -1;     dy = -pitch; break;
	default: dx = pitch;  dy = -1;     break;
		}
	for (by = 0; by < 320; by++)
		for (bx = 0; bx < 120; bx++)
			{
			const int sx = 3 * bx, sy = 2 * by;
			const unsigned int* a = rot == 0 ? p + sy * pitch + sx :
									rot == 1 ? p + (ph - 1 - sx) * pitch + sy :
									rot == 2 ? p + (ph - 1 - sy) * pitch + (pw - 1 - sx) :
											   p + sx * pitch + (pw - 1 - sy);
			LcdFilterBlock(a, dx, dy, out + by * 240 + 2 * bx);
			}
	}
"""


def build():
    cc = shutil.which("gcc") or shutil.which("cc")
    if not cc:
        return None
    d = Path(tempfile.mkdtemp())
    (d / "h.c").write_text(HARNESS)
    so = d / "lcdf.so"
    r = subprocess.run([cc, "-shared", "-fPIC", "-O2", "-I", str(FB), "-o", str(so), str(d / "h.c")],
                       capture_output=True)
    return ctypes.CDLL(str(so)) if r.returncode == 0 else None


LIB = build()


def avg(a, b):
    return (a & b) + (((a ^ b) >> 1) & 0x7F7F7F)


def b58(a, b):
    m = avg(a, b)
    return avg(m, avg(a, m))


def reference(screen):
    out = []
    for y in range(PH):
        r0, r1 = screen[2 * y * SW:(2 * y + 1) * SW], screen[(2 * y + 1) * SW:(2 * y + 2) * SW]
        for t in range(PW // 2):
            a0, a1, a2 = r0[3 * t:3 * t + 3]
            c0, c1, c2 = r1[3 * t:3 * t + 3]
            out += [avg(b58(a0, a1), b58(c0, c1)), avg(b58(a2, a1), b58(c2, c1))]
    return out


def picture(screen, rot, pitch):
    """the screen as the frame buffer holds it at rotation rot (inverse of the harness's mapping)"""
    pw, ph = (SH, SW) if rot & 1 else (SW, SH)
    pic = [0xDEADBEEF] * (pitch * ph)			# padding past pw must never be read
    for sy in range(SH):
        for sx in range(SW):
            qx, qy = {0: (sx, sy), 1: (sy, ph - 1 - sx), 2: (pw - 1 - sx, ph - 1 - sy),
                      3: (pw - 1 - sy, sx)}[rot]
            pic[qy * pitch + qx] = screen[sy * SW + sx]
    return pic


def run(pic, pitch, rot):
    src = (ctypes.c_uint * len(pic))(*pic)
    out = (ctypes.c_uint * (PW * PH))()
    LIB.compose(src, pitch, rot, out)
    return list(out)


@unittest.skipIf(LIB is None, "no host C compiler")
class TestLcdFilter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        rnd = random.Random(5800)
        cls.screen = [rnd.getrandbits(24) | 0xFF000000 for _ in range(SW * SH)]
        cls.ref = reference(cls.screen)

    def test_rotations_match_reference(self):
        for rot in range(4):
            pitch = 640 + 7 if rot & 1 else 360 + 5			# padded lines, as the real 2560-byte ones
            with self.subTest(rot=rot):
                out = run(picture(self.screen, rot, pitch), pitch, rot)
                self.assertEqual([v & 0xFFFFFF for v in out], [v & 0xFFFFFF for v in self.ref])

    def test_thin_line_on_odd_row_kept(self):
        # nearest-pixel keeps rows 0,2,4..: a 1-px white line on row 101 vanished; filtered it is half grey
        screen = [0] * (SW * SH)
        for x in range(SW):
            screen[101 * SW + x] = 0xFFFFFF
        out = run(picture(screen, 0, SW), SW, 0)
        self.assertEqual(out[50 * PW + 10] & 0xFFFFFF, 0x7F7F7F)

    def test_thin_column_dropped_by_nearest_kept(self):
        # nearest keeps columns 0 and 2 of every 3: a 1-px line in column 1 vanished; now 3/8 of it shows
        screen = [0] * (SW * SH)
        for y in range(SH):
            screen[y * SW + 1] = 0xFFFFFF
        out = run(picture(screen, 0, SW), SW, 0)
        self.assertEqual(out[10 * PW + 0] & 0xFF, b58(0, 0xFFFFFF) & 0xFF)
        self.assertGreater(out[10 * PW + 0] & 0xFF, 0x50)

    def test_flat_colour_unchanged(self):
        screen = [0x123456] * (SW * SH)
        out = run(picture(screen, 0, SW), SW, 0)
        self.assertTrue(all(v == 0x123456 for v in out))


if __name__ == "__main__":
    unittest.main()
