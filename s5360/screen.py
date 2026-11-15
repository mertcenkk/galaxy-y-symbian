"""Scale S60 5th nHD frames onto the Galaxy Y QVGA panel."""

from .hw import DONOR_H, DONOR_W, SCREEN_H, SCREEN_W


def scale_rgb565(
    src: bytes,
    src_w: int = DONOR_W,
    src_h: int = DONOR_H,
    dst_w: int = SCREEN_W,
    dst_h: int = SCREEN_H,
) -> bytes:
    expect = src_w * src_h * 2
    if len(src) < expect:
        raise ValueError(f"src too small: {len(src)} < {expect}")
    dst = bytearray(dst_w * dst_h * 2)
    for y in range(dst_h):
        sy = y * src_h // dst_h
        for x in range(dst_w):
            sx = x * src_w // dst_w
            si = (sy * src_w + sx) * 2
            di = (y * dst_w + x) * 2
            dst[di] = src[si]
            dst[di + 1] = src[si + 1]
    return bytes(dst)


def letterbox_rgb565(
    src: bytes,
    src_w: int = DONOR_W,
    src_h: int = DONOR_H,
    dst_w: int = SCREEN_W,
    dst_h: int = SCREEN_H,
) -> bytes:
    """Fit nHD into QVGA preserving 16:9, pad with black."""
    scale = min(dst_w / src_w, dst_h / src_h)
    nw, nh = max(1, int(src_w * scale)), max(1, int(src_h * scale))
    scaled = scale_rgb565(src, src_w, src_h, nw, nh)
    canvas = bytearray(dst_w * dst_h * 2)
    ox, oy = (dst_w - nw) // 2, (dst_h - nh) // 2
    for y in range(nh):
        src_row = y * nw * 2
        dst_row = ((oy + y) * dst_w + ox) * 2
        canvas[dst_row : dst_row + nw * 2] = scaled[src_row : src_row + nw * 2]
    return bytes(canvas)


def map_touch(x: int, y: int, src_w: int = SCREEN_W, src_h: int = SCREEN_H,
              dst_w: int = DONOR_W, dst_h: int = DONOR_H) -> tuple[int, int]:
    """Panel coords -> donor Avkon coords."""
    nx = min(src_w - 1, max(0, x)) * dst_w // src_w
    ny = min(src_h - 1, max(0, y)) * dst_h // src_h
    return nx, ny
