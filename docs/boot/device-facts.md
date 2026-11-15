# Handset facts (read from the device, 2026-11-15)

Read over `adb` while the phone ran CWM (CM11 `cm_totoro` kernel).
Nothing was written to NAND.

## NAND layout (`/proc/mtd`, OneNAND, 256 KiB erase blocks)

| mtd | Name | Size | Notes |
|---|---|---|---|
| 0 | `bcm_boot` | 256K | Primary bootloader. **Never write.** |
| 1 | `loke` | 2M | Secondary bootloader, holds download mode. **Never write.** |
| 2 | `loke_bk` | 2M | Bootloader backup |
| 3 | `systemdata` | 256K | |
| 4 | `modem` | 12.5M | CP firmware |
| 5 | `param_lfs` | 5M | |
| 6 | `boot` | 5M | Android `boot.img`: kernel **and** CWM recovery ramdisk |
| 7 | `boot_backup` | 5M | Erased (all 0xFF) |
| 8–10 | `system` / `cache` / `userdata` | | yaffs2 |
| 11 | `efs` | 256K | IMEI / NV. **Never write.** |
| 12 | `sysparm_dep` | 256K | |
| 13 | `umts_cal` | 256K | RF calibration. **Never write.** |
| 14 | `cal` | 1M | Calibration. **Never write.** |

Backups of mtd0–7 and 11–14 are in `rom/device-backup/2026-11-15-mtd/`
(gitignored, md5 list included) and on the SD card in
`rawbackup/chr/`; both were checked against the live NAND. Use those
`/dev/mtd/mtdN` dumps: the `/dev/block/mtdblockN` dumps in
`rawbackup/` are truncated.

## Boot image (mtd6)

`ANDROID!` header, page 4096, kernel at `0x81608000`, ramdisk at
`0x82600000`, tags at `0x81600100`, empty cmdline. Kernel cmdline comes
from the bootloader: `console=ttyS0,115200n8 mem=362M ...`.

**There is no recovery partition.** CWM is in the boot ramdisk. Flashing
anything else to `boot` removes CWM, and the only way back is Odin or
Heimdall in download mode.

## Serial console

- Linux console: `ttyS0` = UART-A (`0x08820000`), 115200 8N1.
- The MAX8986 USB switch (MUIC) puts the UART on the micro-USB D+/D−
  lines when the ID pin reads ADC `0x1d` ("JIG UART ON", nominally
  619 kΩ ID→GND; `0x1c` = 523 kΩ is "JIG UART OFF"). Source:
  `drivers/power/max8986-power.c`.
- Not yet confirmed on this unit: which of D+/D− is TX, and the logic
  level. Measure the idle TX line before connecting a USB-serial adapter.

## kexec: test without flashing

The running kernel has `CONFIG_KEXEC=y`. `tools/kexec-stub` loads
`boot_stub.bin` at `0x81608000` and jumps to it with no NAND writes:

```text
adb push tools/kexec-stub/kexec_stub /tmp/
adb push assp-bcm21553/boot_stub.bin /tmp/
adb shell /tmp/kexec_stub load /tmp/boot_stub.bin
adb shell /tmp/kexec_stub exec
```

Stage and unstage were checked on the device: `kexec_loaded` went 0 → 1 → 0.
After `exec`, pull the battery to get back to the untouched boot
partition. Note: kexec starts with the hardware in Linux's state, not
the bootloader's. A cold boot from NAND remains the final test.

## First native run (kexec, 2026-11-15)

`boot_stub.bin` v2 via `tools/kexec-stub`. The test bars appeared, and after
~5 s the stub soft-reset the phone into CWM. Breadcrumb (`kexec_stub peek`):

| Word | Value | Meaning |
|---|---|---|
| stage | 7 | every stage completed, including the hold and the reset |
| flags | 0x1 | **UART timeout**: UART-A THRE never set (LSR = 0 at entry) |
| ticks | 1024 | GPT channel 1 ticks at ~1 kHz from the 32 kHz clock |
| machine / atags | 0x1dd / 0x81601000 | as passed by ARM kexec |
| cpsr | 0x800000d3 | SVC mode, IRQ/FIQ masked |
| sctlr | 0x00c52879 | MMU, D-cache and I-cache off |
| lcdc_cr / status | 0x800 / 0xa9898000 | DMA off, FIFO empty after the bars |
| gpt_csr | 0x89000000 | EN, INT_EN and PWRON set; flag acked |

UART-A is clock-gated when Linux doesn't use it (no JIG attached):
`ADDR_CLKPWR_CLK_UARTA_ENABLE` bit 0 (`mach-bcm215xx/clock-21553.c`). The
first run hung in the unbounded THRE wait; v2 times out instead.

Scratch RAM after a soft reset: `+0x8000..+0xFFFF` is zeroed by the
bootloader, `+0x1000..+0x6FFF` is preserved, and `INFORM3` (`+0x4010`)
carries the reboot mode.
