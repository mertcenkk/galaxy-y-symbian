# BCM21553 / totoro hardware dossier

Source of record: Samsung Galaxy Y Linux 2.6.35 (`board-totoro.c`,
`mach/hardware.h`, `mach/irqs.h`) from
[androidarmv6/android_kernel_samsung_bcm21553-common](https://github.com/androidarmv6/android_kernel_samsung_bcm21553-common)
and the equivalent `arch/arm/mach-bcm215xx/board-totoro.c` tree.

Physical confirmation of CWM/Odin on a given handset is a lab step
(`docs/boot/cwm-odin.md`). Register numbers below are from that kernel,
not from live JTAG.

## SoC

| | |
|---|---|
| Device | Samsung GT-S5360 Galaxy Y (`totoro`) |
| SoC | Broadcom BCM21553, 65 nm |
| CPU | ARM1136JF-S, ARMv6, 1 core, 832 MHz (DVFS can force this) |
| L2 | ARM L210 at `0x084A1000`, config word `0x00030012` |
| GPU | VideoCore IV / V3D at `0x08950000` (BCM2763 class) |
| RAM | 384 MB physically, ~290 MB left for an OS after I/O; AP DRAM starts at `0x81600000` (`CONFIG_SDRAM_BASE_ADDR`), zreladdr `0x81608000`. Below that is not given to Linux (CP side): never write there |
| NAND | OneNAND at `0x00000000` (~180 MB usable) |
| Display | 3.0" TFT, 240×320, 18-bit, TE supported, LCDC `0x08030000` |

Physical I/O window: `0x00000000`–`0x089xxxxx`, Linux virtual
`0xF0000000`. Symbian ASSP must identity-map or relocate the same
physical bases.

## Interrupt controller

`BCM21553_INTC_BASE = 0x08810000`. Three 32-bit banks (96 internal
IRQs). GPIO 0..63 continue at IRQ 96..159 (`GPIO_TO_IRQ(n) = 96 + n`).

Status aliases used by `entry_macro.S`: IMSR0 `+0x00c`, IMSR1 `+0x10c`,
IMSR2 `+0x18c`.

Valid-source masks (B0/B1 slightly wider on bank 0):

- SRC0 `0xCDB53BEF` (A) / `0xEDB53BEF` (B0/B1)
- SRC1 `0x824C7D20` (or `0x8E4C7D20` with DPRAM)
- SRC2 `0xC7CFE33F`

### Internal IRQs needed for bring-up

| IRQ | Name | Use |
|---|---|---|
| 0 | WAKETMR | Sleep timer 1 |
| 2 | UARTA | Console |
| 3 | UARTB | Secondary / modem-adjacent |
| 5 | KEYPAD | Volume / Home / Menu / Back matrix |
| 6 | GPIO | GPIO bank 1 demux |
| 11 | GPT1 | System tick |
| 21 | USBHSOTG | USB |
| 26 | SDIO2 | eMMC/OneNAND muxed slot |
| 27 | SDIO1 | Wi-Fi SDIO |
| 57 | SDIO3 | microSD |
| 64 | GPIO2 | GPIO bank 2 |
| 65 | WAKETMR2 | Sleep timer 2 |
| 68 | GPT2 | Second GPT pair |
| 72 | UARTC | Third UART |
| 83 | LCD_TEAR | LCD TE |
| 87 | AUDVOC | Vocoder / audio |
| 94/95 | IPC_A2C / C2A | Apps ↔ modem software IRQ |

Full numbering lives in `s5360/hw.py` (`IRQ` enum).

## Clocks and timers

- Clock/power: `BCM21553_CLKPWR_BASE = 0x08140000`
- GPT: `BCM21553_GPTIMER_BASE = 0x08830100`, availability bitmap `0x3F`
  (six GPT channels on the AP)
- Sleep timers: `0x08800000`, `0x08800100`
- Watchdogs: `0x088A0000`, `0x088A0010`
- Slow-clock calibration: `0x08870010`

GPT register layout (`plat-bcmap/gpt.c`): `ISR` at `+0x00` (bit n =
channel n pending), then per channel n: `CSR` `+0x10n+0x04`, `RELOAD`
`+0x10n+0x08`, `VALUE` `+0x10n+0x0C`. CSR bits: EN 31, CLKSEL 30
(26 MHz), INT_EN 27, CLKSEL1 25 (1 MHz; neither = 32 kHz), TIMER_PWRON
24, INT_FLAG 0 (write 1 to clear). The counter auto-reloads. All
channels share IRQ 11; Linux uses channel 1 as its clock event.

EKA2 nanokernel tick should use **GPT1 (IRQ 11)** at 1 kHz. Do not
enable the BCM21553 “CPUFreq governor” DVFS until the port is stable;
Linux custom kernels documented an “832 MHz crisis” when DVFS fought
the OPP table.

## UART

| Port | Phys | IRQ | Role on totoro |
|---|---|---|---|
| UART-A | `0x08820000` | 2 | Primary debug console |
| UART-B | `0x08821000` | 3 | BCM4330 Bluetooth HCI (H4); clocks CLKPWR `+0x5C/60/64`, AHB SYSCFG `+0x11C`, IOCR3 bit 12 = off |
| UART-C | `0x08822000` | 72 | Extra |

8250-compatible programming as in Linux `serial_8250` on this SoC.
Native hello-world: poll UART-A THR until LSR shows THRE.

## LCD

- LCDC `0x08030000`, IRQ_LCD_TEAR 83
- DSI `0x084A0000` (unused on this TFT)
- Panel: QVGA 240×320, 18-bit, TE enabled (`lcdc_pdata.te_supported`)
- SYSCFG_LCD muxes GPIO25/24 off IOCR6 when LCD is enabled
- Backlight: AAT1401 or PWM (`CONFIG_BACKLIGHT_AAT1401` / PWM)

The LCDC is a DBI/8080 command + data FIFO into the panel's own GRAM,
not a scan-out engine (`reg_lcdc.h`): `CMDR` `+0x00`, `DATR` `+0x04`,
`CR` `+0x18`, `STATUS` `+0x1C` (FIFO_EMPTY bit 31, FIFO_FULL bit 30).
AHB clock gate: write 1 to `0x0888012C`. Panels are ILI9341 / S6D04H0
(DCS: `0x2A` column, `0x2B` page, `0x2C` memory write); Linux drives
them at 32 bpp with `CR.UNPACKED_RGB888` (bit 7) for PIO pixel writes.

First native picture: test bars by PIO into the panel (window
`0x2A/0x2B`, `0x2C`, then one DATR write per pixel), relying on the
bootloader's panel init. DMA and TE later. Do not touch V3D until 2D
works.

## Touch and keys

GT-S5360 (non-DTV):

| Signal | GPIO | IRQ |
|---|---|---|
| TSP_INT | 30 | 126 |
| TSP_SDA | 27 | bitbang I2C |
| TSP_SCL | 26 | bitbang I2C |
| PMU IRQ | 34 | 130, falling |

Touch IC is one of Melfas MMS128 (`0x48`), Silicon Labs F760 (`0x20`),
or Synaptics TMA340 (`0x20`) depending on the unit. Digitiser PDD must
probe I2C 0x20 then 0x48.

Keypad matrix (`bcm215xx_kp_device`):

| Row, col | Linux key | Symbian 5th mapping |
|---|---|---|
| 0,0 | VOLUMEUP | EStdKeyInc |
| 1,0 | VOLUMEDOWN | EStdKeyDec |
| 2,0 | HOME | EStdKeyDevice0 / menu |
| 2,1 | MENU | EStdKeyApplication0 |
| 3,1 | BACK | EStdKeyNo / EKeyBack |

Headset button GPIO 42. Power is the PMU, not the keypad matrix.

## SD / NAND

| Block | Base | IRQ | Board flags |
|---|---|---|---|
| SDIO1 | `0x08110000` | 27 | SDIO Wi-Fi (BCM4330), 50 MHz, GPIO24 `WL_REG_ON`, host wake GPIO18, clk req GPIO37 |
| SDIO2 | `0x08120000` | 26 | eMMC **or** OneNAND; they cannot coexist |
| SDIO3 | `0x08400000` | 57 | microSD, card-detect GPIO/IRQ **16** |
| OneNAND | `0x00000000` | NAND ECC 8 | 128 KiB window |

Hosted path: Linux already mounts VFAT on SDIO3 as `/mnt/sdcard`. Native
path: implement SDHCI-like SDIO3 first (user `E:`), keep ROM on a
ramdisk or OneNAND later.

## I2C / SPI / sensors

- I2C1 `0x088A0020` IRQ 7, I2C2 `0x088B0020` IRQ 13, I2C3 `0x088F0020` IRQ 29
- Camera I2C “cami2c” addr `0x20`, IRQ_CAM_CCP2 81
- Accel BMA222 GPIO I2C SDA 15 / SCL 7
- Proximity GP2A SDA 28 / SCL 31
- Magnetometer MMC328X SDA 14 / SCL 5
- SPI1 `0x088D0000`, optional CS GPIO 35

## Radio / IPC (do not start here)

- WCDMA IRQs 32–34, cipher 35, HSUPA 41
- Apps↔CP software IRQs 94/95 (and 58/59 if `CONFIG_DPRAM`)
- SIM1 `0x08860000`, SIM2 `0x08930000`
- DSP RIP IRQ 1 / FIQ 19, vocoder 87

The cellular stack is a closed Broadcom modem CPU. Native telephony is
out of scope until IPC is reverse-documented. Hosted path can leave
`rild` running beside EKA2 or keep the radio off.

## Memory map (ASSP)

See `s5360/hw.py` `PHYS` and `assp-bcm21553/include/bcm21553.h`. Scratch
RAM at `0x28000000` is a candidate for early page tables before DRAM
policy is locked.

## Linux kernel as datasheet

Clone (do not vendor) into `linux-ref/kernel/`:

```text
git clone --depth 1 -b cm-11.0 ^
  https://github.com/androidarmv6/android_kernel_samsung_bcm21553-common.git ^
  linux-ref/kernel
```

Board file: `arch/arm/mach-bcm215xx/board-totoro.c`.
Defconfig family: `bcm21553_totoro_*_defconfig`.
