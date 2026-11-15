# Avkon QVGA

Target HAL:

- `EDisplayXPixels` 240
- `EDisplayYPixels` 320
- `EDisplayBitsPerPixel` 16
- `EPen` 1, `EMouse` 0, `EKeyboard` 1 (few keys)

Resource work after WSERV runs: scale `*.mif` / layout LAF from
360×640. Until then the hosted compositor letterboxes or
nearest-neighbour scales.
