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
| sctlr | 0x00c52879 | **MMU on** (Linux kexec identity map), D-cache and I-cache off, high vectors (V) set |
| lcdc_cr / status | 0x800 / 0xa9898000 | DMA off, FIFO empty after the bars |
| gpt_csr | 0x89000000 | EN, INT_EN and PWRON set; flag acked |

UART-A is clock-gated when Linux doesn't use it (no JIG attached):
`ADDR_CLKPWR_CLK_UARTA_ENABLE` bit 0 (`mach-bcm215xx/clock-21553.c`). The
first run hung in the unbounded THRE wait; v2 times out instead.

Scratch RAM after a soft reset: `+0x8000..+0xFFFF` is zeroed by the
bootloader, `+0x1000..+0x6FFF` is preserved, and `INFORM3` (`+0x4010`)
carries the reboot mode.

## UART-A power-up (run 2, 2026-11-15)

Linux's 8250 driver powers UART-A down whenever `/dev/ttyS0` is closed.
The clock gates stay on (`CLKPWR+0x50` = 1, `SYSCFG+0x118` = 1), but:

| Register | Closed | Open |
|---|---|---|
| SYSCFG IOCR3 `0x0888001c` | `0x08601d56` (bit 11 set) | `0x08601556` |
| UART-A UCR `0x08820100` | `0x40` (PWR_DIS) | `0x10` (PWR_STATE = on) |

`bcm_uart_power_up()` clears IOCR3 bit 11 and UCR bit 6, waits for UCR
bit 4, then programs 115200 8N1 from the live clock: 156 MHz × N/M =
156 × 0x3B / 0x9C = 59 MHz, divisor 32 (+0.03 %). Breadcrumb after the
kexec run: flags 0, `uart_ucr` 0x10, `uart_div` 32, `uart_lsr_up` 0x60.
The log is now on UART-A at 115200 baud; to see it, wire a 619 kΩ JIG and
a USB-serial adapter to the micro-USB port.

## MMU, vectors and IRQ tick (run 3, 2026-11-15)

Under kexec the stub is entered with the **MMU already on**: Linux
2.6.35's ARMv6 `cpu_v6_reset` is just `mov pc, r0`, so
`setup_mm_for_reboot()`'s flat identity map stays active. Caches are
off. A cold boot from the bootloader will enter with the MMU off;
`bcm_mmu_enable()` works in both cases because the old map and ours are
both identity for everything the stub touches.

`mmu.c` installs its own L1 table (1 MiB sections). Everything is
identity-mapped Strongly Ordered and execute-never, except
0x80000000–0x9FFFFFFF, which is identity Normal memory. VA `0xFFF00000`
maps to PA `0x81700000`, so the high-vector page is PA `0x817F0000`.
ARM1136 has no VBAR, and address 0 is OneNAND / boot ROM.

Breadcrumb after the run (the phone rebooted itself; USB needed a replug):

| Word | Value | Meaning |
|---|---|---|
| stage | 11 | all stages, including MMU, vectors, SVC and the IRQ tick |
| flags | 0 | no timeouts, SVC result matched |
| svc_number / svc_result | 0x42 / 0x422345 | SVC dispatched through our table |
| irq_ticks = irq_count | 6024 | 1024 + 5000 GPT1 interrupts, nothing else |
| irq_spurious | 0 | masking everything first worked |
| fault_* | 0 | no aborts or undefined instructions |

## Caches and watchdog (run 4, 2026-11-15)

- **Watchdog**: Linux drives watchdog 2 (`0x088A0010`, `/dev/watchdog`);
  under CWM it reads `0x80` (disabled). Watchdog 1 (`0x088A0000`) reads
  `0xffff3014` and is left alone. The stub arms watchdog 2 at entry with
  `0xc00a` (EN | SRSTEN | 1 Hz | 10 s), sets INFORM3 to recovery, and
  kicks it at every stage and every 1024 IRQ ticks. A watchdog reset
  **keeps scratch RAM**, so a hang now leaves its breadcrumb and comes
  back to CWM by itself.
- **Self-test**: at stage 13 the stub stops kicking. The phone reset about
  10 s later; flags stayed 0, so the soft-reset fallback never ran.
- **Caches**: with I + D caches on (SCTLR `0x00c5387d`; DRAM Normal WB, I/O
  and scratch Strongly Ordered), a busy loop timed by the IRQ tick went
  from 985,216 to 26,786,097 iterations per 256 ticks: **27.2× faster**.
- IRQ ticks 6536 = 1024 + 256 + 256 + 5000, 0 spurious, no faults.

## SD card on SDIO3 (run 5, 2026-11-15)

Controller: standard SDHCI 2.0 (Arasan, version `0x8101`) at
`0x08400000`, capabilities `0x69ed34b4` (52 MHz base clock, 3.3 V). Linux
gates both clocks between requests (CLKPWR `+0x1CC` and SYSCFG `+0x154`
read 0 when the card is idle; controller registers then read bus noise).
Sampled during a Linux read: CMD18 `0x123a`, transfer mode `0x0037`
(ADMA2), host control `0x16` (4-bit, high speed), power `0x0f` (3.3 V).

`assp-bcm21553/src/sd.c` is a polled PIO driver that is **read-only by
construction**: CMD0/2/3/7/8/9/17 and ACMD6/41 only, enforced by
`tests/test_sd.py`. It resets the CMD/DAT lines (not the whole controller,
which would drop card power), identifies the card at about 203 kHz, then runs 4-bit
at 13 MHz.

Result on the handset's 16 GB card (`SD16G`). Every value matches Linux:

| | Stub breadcrumb | Linux |
|---|---|---|
| capacity | 30,320,640 sectors (CSD v2) | `/sys/block/mmcblk0/size` 30320640 |
| MBR | 0x55AA, partition 0, type 0x0C, LBA 2048 | same |
| FAT | FAT32, 16 sectors/cluster, 2 FATs, root at LBA 34816 | same |
| root dir sector | 7 entries, first `SYSTEM~1` | same |
| OCR / RCA / CID | `0xc0ff8000` (SDHC) / 1 / MID 0x27 "PH" | |
| speed | 128 KiB in 102 ticks, about 1.3 MB/s (CMD17 one block at a time) | |

For a cold boot (no Linux before us), the stub will also need to:
switch on the PMU `sd_a_vdd` regulator, set the SD3 pin mux, pulls and
drive strength (`board_sysconfig`), and read card detect from GPIO 16.

## Dedicated SD card layout (2026-11-15)

SanDisk `SD64G`, CID `035344534436344785e2e51714017b00` (MEDSD write allowlist), 124,735,488
sectors. Repartitioned with the user's approval by patching the MBR's partition table (boot code and
disk signature kept) and writing it with `dd` from CWM, after a CID check:

| Part | Start LBA | Sectors | Type | Content |
|---|---|---|---|---|
| p1 | 2048 | 123,684,864 (59 GiB) | `0x0C` FAT32, label `SYMBIANRW` | Symbian drive (C:/E:) |
| p2 | 123,686,912 | 1,048,576 (512 MiB) | `0xDA` non-FS data | raw ROFS image(s) |

p2 holds the 5800's `hybrid.img.rofs` (qembian `romcompose.py` format: 4 KB header
`SYBROFS\0`, version 2, 3 images: ROFS1 → local drive 9, 58,030,840 bytes at +0; ROFS2 → drive
10, 37,023,396 at +58,032,128; ROFS3 → drive 11, 1,277,192 at +95,055,872; data from +0x1000).
96,337,920 bytes, MD5 `429a5861534b598bd87ccfb3964468bd`, read back from p2 and matched.

The user's data card (CID `275048534431364760c92416b2017c00`) was not touched.
