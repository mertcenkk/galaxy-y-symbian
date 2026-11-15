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
