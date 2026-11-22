/* symbian-s5360 (MIT): scales a layout line that the 5800's Qhd_touch pack (360x640) returned
 * to the Qvga screen (240x320). tools/totoro/qvgafill.py links it into the ROM blob; its thunks
 * call the Qhd function, then qvga_scale() on the 32-byte result: header at +10, values from +12
 * (u16 each) - window lines C l t r b W H, text lines C l t r b W H J Font (u32 at +28).
 * Value encoding (AknLayout2scalable.dll's decoder): 0xc004 empty, 0x4000+n parent-relative,
 * anything else pixels. Font ids carry the height in pixels in bits 21..27.
 *
 * Positions and sizes: one ratio per axis, the screen's (portrait 2/3 across, 1/2 down; landscape
 * 1/2 across, 2/3 down), so that what tiles 360x640 tiles 240x320. (The first version used the Qvga
 * pack's own 0.79 for small values: sizes then outgrew their positions and the dialler's keys
 * overlapped.) Font heights: 0.79, the Qvga pack's own ratio, measured on the ~25000 values both
 * packs have (docs/native/eka2-port.md "Native 240x320"); 1/2 would be unreadable. */
#include <stdint.h>

struct qvga_desc { uint32_t fn; uint16_t kind; uint16_t land; };	/* kind 0 window, 1 text */

#define R_TWO_THIRDS 43691	/* in 1/65536 */
#define R_HALF 32768
#define R_FONT 51773		/* 0.79 */

int qvga_scale_px(int x, int r)
	{
	int m = x < 0 ? -x : x;
	int s = (m * r + 32768) >> 16;
	if (m && !s)
		s = 1;
	return x < 0 ? -s : s;
	}

uint16_t qvga_scale_value(uint16_t v, int r)
	{
	if (v == 0xc004)
		return v;
	if (v >= 0x2000 && v < 0x6000)		/* parent relative: p + n */
		return (uint16_t)(0x4000 + qvga_scale_px((int)v - 0x4000, r));
	return (uint16_t)qvga_scale_px((int16_t)v, r);
	}

void qvga_scale(uint8_t* out, const struct qvga_desc* d)
	{
	const int rx = d->land ? R_HALF : R_TWO_THIRDS, ry = d->land ? R_TWO_THIRDS : R_HALF;
	uint16_t* v = (uint16_t*)(out + 12);
	int i;
	for (i = 1; i <= 6; i++)
		v[i] = qvga_scale_value(v[i], (i & 1) ? rx : ry);	/* l r W : t b H */
	if (d->kind == 1)
		{
		uint32_t f = v[8] | ((uint32_t)v[9] << 16);
		int h = (f >> 21) & 0x7f;
		if (h)
			{
			int nh = qvga_scale_px(h, R_FONT);
			/* Nokia's font height is the text line's H (58/58, 39/39 in the dialler): never taller than the
			 * scaled H, or the label does not fit and is not drawn (the dialler's digits, 46 px in 29) */
			if (v[6] != 0xc004 && (v[6] < 0x2000 || v[6] >= 0x6000) && (int16_t)v[6] > 0 && nh > (int16_t)v[6])
				nh = (int16_t)v[6];
			f = (f & ~(0x7fu << 21)) | ((uint32_t)nh << 21);
			v[8] = (uint16_t)f;
			v[9] = (uint16_t)(f >> 16);
			}
		}
	}
