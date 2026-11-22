/*
 * symbian-s5360 (MIT): LCD.DLL's filtered 360x640 -> 240x320 downscale (board config lcd.filter=1; off by
 * default: it reads every screen row, 3x nearest-pixel's reads, which costs in full-screen motion).
 *
 * Nearest-pixel sampling (keep rows 0,2,4.. and columns 0,2 of every 3) drops one-pixel strokes of small
 * text. Here every 3x2 block of screen pixels gives 2 panel pixels: columns blended 5/8 + 3/8 (three
 * chained SWAR averages, no multiplies; within a level of the area-correct 2/3 + 1/3), the two rows
 * averaged. Pixels are 0x??RRGGBB words; every average rounds down per byte (what ARMv6 UHADD8 does).
 * Comparison images and evidence: docs/native/eka2-port.md "Filtered downscale". Plain C, no Symbian
 * types: tests/test_lcd_filter.py builds this header on the host.
 */
#ifndef LCD_FILTER_H
#define LCD_FILTER_H

static inline unsigned int LcdAvg(unsigned int a, unsigned int b)
	{
	return (a & b) + (((a ^ b) >> 1) & 0x7F7F7F);
	}

/* 5/8 a + 3/8 b */
static inline unsigned int LcdBlend58(unsigned int a, unsigned int b)
	{
	const unsigned int m = LcdAvg(a, b);
	return LcdAvg(m, LcdAvg(a, m));
	}

/* One 3x2 screen block -> 2 panel pixels. aP: screen pixel (3t, 2y) in the frame buffer; aDx / aDy:
 * word offsets of the next screen column / row (depend on the picture's rotation). */
static inline void LcdFilterBlock(const unsigned int* aP, int aDx, int aDy, unsigned int* aOut)
	{
	const unsigned int a0 = aP[0], a1 = aP[aDx], a2 = aP[2 * aDx];
	const unsigned int* q = aP + aDy;
	const unsigned int b0 = q[0], b1 = q[aDx], b2 = q[2 * aDx];
	aOut[0] = LcdAvg(LcdBlend58(a0, a1), LcdBlend58(b0, b1));
	aOut[1] = LcdAvg(LcdBlend58(a2, a1), LcdBlend58(b2, b1));
	}

#endif
