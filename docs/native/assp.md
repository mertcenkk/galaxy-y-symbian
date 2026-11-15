# Native ASSP `bcm21553` and variant `totoro`

Bring-up order (must not skip):

1. `boot_stub` as Linux zImage wrapper → UART-A "hello"
2. MMU identity map of I/O + DRAM, vectors at 0xFFFF0000 or low
3. INTC mask all then enable UARTA + GPT1
4. GPT1 1 kHz → nanokernel tick
5. LCDC test pattern 240×320
6. SDIO3 FAT → EFILE
7. Digitiser + keypad → WSERV
8. Compose hybrid ROM
9. Audio / Wi-Fi / modem (see `docs/drivers`)

C sources under `assp-bcm21553/` and `variant-totoro/` match the
Python MMIO models in `s5360/` so host tests lock register behaviour
before an ARM toolchain exists.
