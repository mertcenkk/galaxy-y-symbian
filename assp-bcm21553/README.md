# Native ASSP `bcm21553`

SoC-level bring-up in original C (MIT). The board-specific pieces live in
`../variant-totoro/`; late drivers in `../drivers/`.

| File | Role |
|---|---|
| `include/bcm21553.h` | Public API: base addresses, IRQs, function decls |
| `src/bcm21553.c` | UART hello, INTC enable, GPT 1 kHz, LCDC test bars |
| `src/boot_stub.c` | Bring-up sequence (steps 1..5 of `docs/native/assp.md`) |
| `src/startup.S` | ARM1136 entry, sets a temp stack, calls `bcm_boot_main` |
| `src/link.ld` | Linker script (load base is a placeholder) |
| `Makefile` | Cross-compile to ARMv6 |

The C mirrors the host MMIO models in `../s5360/`; run
`python -m unittest discover -s ../tests -v` to lock register behaviour
before flashing anything.

## Build

```text
make CROSS_COMPILE=arm-none-eabi-
```

`boot_stub.bin` is the raw payload. Integrating it into a `boot.img` that
the PBL will start is described in `docs/boot/cwm-odin.md`.

## Outstanding (before silicon)

- Confirm GPT and LCDC register byte offsets against the Linux drivers in
  `linux-ref/kernel/` (the mach include tree ships no `reg_gpt.h` /
  `reg_lcdc.h`).
- Confirm the DRAM load base in `src/link.ld`.
- Implement the LCDC DMA list descriptor format.
