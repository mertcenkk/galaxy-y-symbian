# Variant `totoro`

Board-specific bring-up for the GT-S5360. `totoro.c` overrides the weak
`totoro_init()` that `assp-bcm21553/src/boot_stub.c` calls, so linking the
variant in is enough to take the board-specific path.

- Keymap and touch/PMU/SD GPIO facts: `docs/hardware/bcm21553-totoro.md`.
- Host model: `s5360/hw.py` (KEYMAP, SYM_KEYS, GPIO_*).
- QVGA Avkon layout target: `variant-totoro/avkon-qvga.md`.

The variant is intentionally a stub until the ASSP UART/tick/LCDC path is
proven on hardware; GPIO register programming comes after that.
