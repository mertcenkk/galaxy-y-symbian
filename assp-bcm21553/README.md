# Native ASSP `bcm21553`

SoC-level bring-up in original C (MIT). The board-specific pieces live in
`../variant-totoro/`; late drivers in `../drivers/`.

| File | Role |
|---|---|
| `include/bcm21553.h` | Base addresses, IRQs, GPT layout, function decls |
| `src/bcm21553.c` | UART console, INTC enable, GPT 1 kHz, LCDC test bars |
| `src/boot_stub.c` | Bring-up sequence (steps 1..5 of `docs/native/assp.md`), logs each step |
| `src/startup.S` | zImage header, self-relocation, BSS clear, stack, calls `bcm_boot_main` |
| `src/link.ld` | Linked at zreladdr `0x81608000` (SDRAM base `0x81600000` + 0x8000) |
| `Makefile` | Cross-compile to ARMv6, links `../variant-totoro/totoro.c` |

The C mirrors the host MMIO models in `../s5360/`; run
`python -m unittest discover -s ../tests -v` to lock register behaviour
before flashing anything.

## Build

Fedora WSL: `sudo dnf install arm-none-eabi-gcc-cs arm-none-eabi-binutils-cs`

```text
make            # CROSS_COMPILE defaults to arm-none-eabi-
```

`boot_stub.bin` (~1.3 KB) is a raw image with a Linux zImage header
(magic `0x016F2818` at offset 0x24). It is position-independent until it
has copied itself to `0x81608000`, so the bootloader may load it anywhere
in DRAM. Packaging for the bootloader is in `docs/boot/cwm-odin.md`.

## Expected serial log (UART-A, bootloader's baud rate)

```text
totoro eka2
machine 0x........ atags 0x........
variant ok
intc ok
gpt ok          <- ~1 s after "intc ok": the 32 kHz GPT is ticking
lcdc ok         <- screen shows red / green / blue / white bars
.....           <- one dot per ~1 s
```

The last line printed tells you which step hung.

## Register sources (verified 2026-11-15)

Checked against `androidarmv6/android_kernel_samsung_bcm21553-common`
(`cm-11.0`), cloned outside the repo (see `../linux-ref/README.md`):

- DRAM base: `CONFIG_SDRAM_BASE_ADDR=0x81600000` in all totoro defconfigs.
- INTC / UART / IRQ numbers: `mach/reg_irq.h`, `mach/uncompress.h`, `mach/irqs.h`.
- GPT: `plat-bcmap/gpt.c` (ISR at 0x00, CSR/RELOAD/VALUE per channel at
  0x10 stride; Linux clockevent on channel 1).
- LCDC: `drivers/video/broadcom/dss/bcm215xx/reg_lcdc.h` + `lcdc.c`. It is
  a DBI command/data FIFO, not a scan-out engine; the panel (ILI9341 /
  S6D04H0, 32 bpp in Linux) takes DCS `0x2A/0x2B/0x2C`.

## Outstanding (before silicon)

- Check the stock `boot.img` header on the handset: plain zImage vs
  Android `ANDROID!` header. Wrap with `mkbootimg --base 0x81600000` if
  the latter.
- Confirm how UART-A reaches the outside on totoro (USB-switch UART mode
  with a JIG resistor, or test pads).
- The bootloader may leave a watchdog running (`0x088A0000`); if the phone
  resets every few seconds after "totoro eka2", add a watchdog kick.
- The test bars assume the bootloader left the panel initialised (Samsung
  logo). If the screen stays unchanged, port the panel power-on sequence.
