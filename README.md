# Symbian on the Samsung Galaxy Y (GT-S5360)

This project runs **Nokia's S60 5th Edition (Symbian OS 9.4)** natively on the Samsung Galaxy Y, an
Android phone from 2011 built on the Broadcom BCM21553 SoC (board name `totoro`).

The phone boots straight into the user side of a Nokia 5800 XpressMusic: its home screen, apps, servers
and settings, all running on the Galaxy Y's own hardware. The kernel is the open EKA2 kernel from
the Symbian Foundation sources, built by [qembian](https://github.com/emgfc/qembian). This repository
adds a new board port for it (`totoro`). It also adds drivers for the Galaxy Y's screen, touch, keys,
SD card, sound, Wi-Fi, Bluetooth, battery and modem, written so the 5800's own drivers and servers can
talk to them unchanged.

No firmware is included. You need your own copy of the Nokia 5800 firmware (see
[Requirements](#requirements)).

> This is a research project, tested on one handset. It changes your phone's boot partition and
> needs a dedicated SD card. Read the whole guide before you start, and keep a backup of your boot image.

## Contents

- [What works](#what-works)
- [How it works](#how-it-works)
- [Requirements](#requirements)
- [Step by step](#step-by-step)
- [Daily use and debugging](#daily-use-and-debugging)
- [Documentation and findings](#documentation-and-findings)
- [Repository layout](#repository-layout)
- [Credits and thanks](#credits-and-thanks)
- [License and legal](#license-and-legal)

## What works

| Area | Status |
|---|---|
| Boot | Hands-free cold boot from the SD card on power-on; CWM recovery stays on Volume Up + Home + Power |
| Screen | The 5800's 360x640 UI scaled to the 240x320 panel (native 240x320 is an opt-in build) |
| Input | Touchscreen, hardware keys mapped to the 5800's, rotation from the accelerometer |
| Storage | SD card as drive E:, a persistent C: drive, the 5800's ROM (ROFS) on a raw SD partition |
| Sound | Loudspeaker, 3.5 mm stereo headphones with hot-plug switching, ringtones, Java game sound, volume |
| Power and hardware | Battery level and charging, backlight and sleep, real-time clock, vibration, switch off |
| Bluetooth | Works in S60 (BCM4330) |
| Wi-Fi | WPA2: scan, connect, DHCP, browsing (BCM4330) |
| Cellular | The phone's own modem CPU registers on the network; S60 shows the operator name and live signal bars |
| Not yet | Voice calls, SMS, mobile data, FM radio. Anything not listed in this table is untested. |

The full history, with what was tried and why, is in the [findings](#documentation-and-findings).

## How it works

```text
 power on
    |
    v
 Samsung bootloader --> boot partition (mtd6): the CWM/CM11 kernel + ramdisk, with our hook added
    |                       |
    |                       +-- Vol Up + Home + Power: CWM recovery and adb, untouched
    v
 hook (symbian_boot.sh): SYMBIAN.IMG on the SD card?  no --> boot Android as usual
    | yes
    v
 kexec_stub  (tools/kexec-stub)        loads boot_stub.bin with Linux's kexec, no NAND writes
    v
 boot_stub   (assp-bcm21553)           sets up the CPU, reads SYMBIAN.IMG + SYMBIAN.CFG from SD p1
    v
 EKA2 kernel + totoro baseport         qembian's kernel, our board port (baseport/totoro)
    |   - drivers: display, touch/keys, SD, sound, battery/PMU, BCM4330 Bluetooth and Wi-Fi
    |   - qembian's fake modem, inside the kernel: answers the 5800's modem requests (Nokia ISI)
    |   - totoro_cp.cpp: talks to the Galaxy Y's real modem CPU for network, signal, SIM
    v
 Nokia 5800 user side (ROFS)           read from a raw partition on the SD card (p2)
```

The main ideas:

- **The 5800's user side runs unchanged.** The phone's own applications, servers and drivers come
  from its firmware. Where the 5800 expects Nokia hardware, the kernel provides "stand-in" drivers
  with the same interface (from qembian, adapted to this board).
- **qembian does the heavy lifting.** It builds the EKA2 kernel, composes a "hybrid" ROM (the
  5800's firmware plus the open kernel), and provides the stand-ins and the fake modem. This
  repository adds the `totoro` board and a small series of patches to qembian
  (`tools/totoro/qembian-patches`).
- **The Linux kernel is the datasheet.** Samsung's GPL source for the Galaxy Y documents the
  registers, power rails and chips. The C code here is written from it, not copied.
- **No serial cable.** The kernel writes its log into a RAM ring that survives a reset. The reboot
  chord (Volume Up + Volume Down + Home) restarts into CWM, and `kexec_stub log` prints the ring
  over adb.

## Requirements

**Hardware**

- A Samsung Galaxy Y GT-S5360.
- A CWM recovery for it, installed from a CM11-era boot image (its kernel needs `CONFIG_KEXEC`). See
  [docs/boot/cwm-odin.md](docs/boot/cwm-odin.md).
- A **dedicated** microSD card. It gets repartitioned and becomes the phone's Symbian storage.
- A USB cable and `adb` on your PC.

**Firmware (not included)**

- Your own copy of the Nokia 5800 XpressMusic RM-356 firmware, version 31.0.101. The exact files and
  their SHA-256 checksums are listed in qembian's README, under "Firmware".

**Software**

- Linux (or WSL2 on Windows) with podman or Docker, git, Python 3.11 or newer, about 15 GB of disk.
- A checkout of [qembian](https://github.com/emgfc/qembian), built as its README describes. This
  repository's tools expect it at `~/qembian` (or set `QEMBIAN=/path/to/qembian`).
- `arm-none-eabi-gcc` for the boot stub and `kexec_stub`.

## Step by step

These are the steps used for the handset this project was developed on. Commands run from the root of
this repository unless stated otherwise.

### 1. Build qembian and import the 5800 firmware

Follow qembian's "Building" section (fetch, epocroot, host tools, kernel). Then import and extract the
5800 firmware:

```sh
cd ~/qembian
tools/fw/store.py import /path/to/your/RM-356-flash-files
tools/fw/inventory.py --device nokia-5800-rm356
```

### 2. Build the Galaxy Y kernel

```sh
tools/totoro/build.sh urel
```

This installs `baseport/totoro` into qembian's build tree, generates the fake modem's reply table
from the 5800 profile, and builds the kernel ROM in qembian's container.

### 3. Compose the hybrid image

```sh
python3 tools/totoro/hybrid.py
```

This applies `tools/totoro/qembian-patches` to qembian (once), builds the stand-in drivers against
the totoro board, and composes `~/qembian/build/roms/totoro-5800/hybrid.img` plus
`hybrid.img.rofs` (the 5800's ROFS images). It also writes the board config
`rom/out/totoro-5800-hybrid.cfg`.

Always run it **without** `--no-standins` after you change the kernel: that option reuses the
previously composed kernel side, so your change would not be in the image.

### 4. Build the boot pieces

```sh
make -C assp-bcm21553              # boot_stub.bin
make -C tools/kexec-stub           # kexec_stub
```

### 5. Prepare the SD card

Partition the dedicated card like this (MBR), for example with `fdisk` and `mkfs.vfat` on your PC.
Everything on the card is erased:

| Partition | Size | Type | Content |
|---|---|---|---|
| p1 | rest of the card, starting at LBA 2048 | `0x0C` FAT32 | `SYMBIAN.IMG`, `SYMBIAN.CFG`; Symbian's drive E: |
| p2 | 512 MiB, at the end | `0xDA` (raw data) | `hybrid.img.rofs`, written raw; the persistent C: lives after it |

Put the card in the phone, boot into CWM, and write the ROFS to p2 raw. The file is about 96 MB, too
big for CWM's RAM disk, so stage it on p1. Check with `adb shell cat /proc/partitions` that
`mmcblk0` is the card you prepared:

```sh
adb shell 'mkdir -p /tmp/sd; mount -t vfat -o rw /dev/block/mmcblk0p1 /tmp/sd'
adb push ~/qembian/build/roms/totoro-5800/hybrid.img.rofs /tmp/sd/rofs.tmp
adb shell 'dd if=/tmp/sd/rofs.tmp of=/dev/block/mmcblk0p2 bs=1048576; sync; rm /tmp/sd/rofs.tmp; umount /tmp/sd'
```

Then allow writes to your card. The SD driver only writes to cards on an allowlist of card IDs, so
it can never damage a card you did not choose. Read your card's CID with
`adb shell cat /sys/block/mmcblk0/device/cid`, add it to `KWritableCids` in
[baseport/totoro/medsd/totoro_medsd.cpp](baseport/totoro/medsd/totoro_medsd.cpp), and rebuild
(steps 2 and 3).

The layout and the reasons behind it are in [docs/boot/device-facts.md](docs/boot/device-facts.md)
and the E5 to E7 sections of the [findings](docs/native/eka2-port.md).

### 6. Copy the image to the card

CWM does not mount the card's first partition by itself, so mount it by hand first:

```sh
adb shell 'mkdir -p /tmp/sd; mount -t vfat -o rw /dev/block/mmcblk0p1 /tmp/sd'
adb push ~/qembian/build/roms/totoro-5800/hybrid.img /tmp/sd/SYMBIAN.IMG
adb push rom/out/totoro-5800-hybrid.cfg /tmp/sd/SYMBIAN.CFG
adb shell 'md5sum /tmp/sd/SYMBIAN.IMG; sync; umount /tmp/sd'
```

Compare the md5sum with your local file.

### 7. Try it once without flashing anything

From CWM, kexec loads the boot stub directly. Nothing is written to the phone's flash; pulling the
battery returns to the untouched phone.

```sh
adb push tools/kexec-stub/kexec_stub assp-bcm21553/boot_stub.bin /tmp/
adb shell 'chmod 755 /tmp/kexec_stub; /tmp/kexec_stub load /tmp/boot_stub.bin && /tmp/kexec_stub exec'
```

The boot stub shows a progress bar while it loads `SYMBIAN.IMG`, then the Nokia start-up follows.

### 8. Install the dual-boot boot image (optional)

For a hands-free boot on power-on, build a dual-boot image from **your own** working CWM/CM11 boot
image. The Linux kernel, recovery and charger mode are kept unchanged; only a hook is added:

```sh
adb shell dump_image boot /tmp/mtd6-backup.img          # in CWM
adb pull /tmp/mtd6-backup.img                           # keep this backup safe
python3 tools/totoro/mkdualboot.py --base mtd6-backup.img -o boot-dual-totoro.img
adb push boot-dual-totoro.img /tmp/
adb shell flash_image boot /tmp/boot-dual-totoro.img
```

After that:

- **Power on:** boots Symbian when `SYMBIAN.IMG` is on the card.
- **Volume Up + Home + Power:** CWM recovery with adb, as before.
- **No `SYMBIAN.IMG`, or a file named `NOSYMBIAN` on the card:** boots Android as before.

Details: the "Hands-free cold boot" item in the [findings](docs/native/eka2-port.md).

## Daily use and debugging

- **Reboot chord:** Volume Up + Volume Down + Home restarts into CWM and writes a report into the
  log ring (modem requests, audio, Wi-Fi, battery, events).
- **Read the log** in CWM: `adb shell /sbin/kexec_stub log` (or `/tmp/kexec_stub log` without the
  dual-boot image).
- **Board config:** `SYMBIAN.CFG` holds `key=value;` settings read at boot. Examples: `wifi.enable`,
  `bt.enable`, `audio.headset`, `lcd.filter`, `acc.headset` (S60 headset reporting, off by default).
  They are explained in the findings where each one was introduced.
- **Tests:** `python -m unittest discover -s tests -v` checks the host-side models, patches and
  invariants.

## Documentation and findings

### The main log: [docs/native/eka2-port.md](docs/native/eka2-port.md)

Every milestone and every problem, in order, with the evidence and the fix.

**Plan and boot**
- [What we start from](docs/native/eka2-port.md#what-we-start-from)
- [Design decisions](docs/native/eka2-port.md#design-decisions)
- [Milestones](docs/native/eka2-port.md#milestones)
- [E1: boot to supervisor, crash monitor](docs/native/eka2-port.md#e1-result-2026-11-15-done-and-e2-with-it)
- [E3: user side starts](docs/native/eka2-port.md#e3-result-2026-11-15-user-side-starts-stops-at-the-screen)
- [E4: the text shell on the Galaxy Y's screen](docs/native/eka2-port.md#e4-result-2026-11-15-the-symbian-text-shell-is-on-the-galaxy-ys-screen)
- [Longer sessions and cold boot](docs/native/eka2-port.md#longer-sessions--cold-boot-2026-11-19)
- [Switch off: the connection monitor blocked from boot](docs/native/eka2-port.md#switch-off-the-connection-monitor-blocked-from-boot-2026-11-19-solved)

**Storage**
- [E5: the SD card as drive E:](docs/native/eka2-port.md#e5-result-2026-11-15-the-sd-card-is-drive-e-read-only)
- [E5 writes: dedicated card, CID allowlist](docs/native/eka2-port.md#e5-writes-2026-11-15-dedicated-card-cid-allowlist)
- [E7: a persistent C: on the SD card](docs/native/eka2-port.md#e7-2026-11-16-a-persistent-c-on-the-sd-card)
- [SD card speed](docs/native/eka2-port.md#sd-card-speed-2026-11-17)
- [Background load and the ROFS cache](docs/native/eka2-port.md#background-load-on-dfc-thread-0-and-the-rofs-cache-2026-11-26-built-not-yet-run-on-the-handset)

**The 5800 user side**
- [E6 plan: the 5800's S60 user side on the Galaxy Y](docs/native/eka2-port.md#e6-plan-the-5800s-s60-user-side-on-the-galaxy-y)
- [E6 findings: what the 5800 user side needs from the board](docs/native/eka2-port.md#e6-findings-2026-11-15-continued-what-the-5800-user-side-really-needs-from-the-board)
- [E6a: ROFS from the card, memory layout, board config](docs/native/eka2-port.md#e6a-result-2026-11-15-rofs-from-the-card-new-memory-layout-board-config)
- [E6b: qembian's fake modem in the totoro kernel](docs/native/eka2-port.md#e6b-result-2026-11-16-qembians-fake-modem-runs-in-the-totoro-kernel)
- [E6c: the 5800's S60 user side runs on the Galaxy Y](docs/native/eka2-port.md#e6c-result-2026-11-16-the-5800s-s60-user-side-runs-on-the-galaxy-y)
- [Performance: where the time goes](docs/native/eka2-port.md#performance-2026-11-16-where-the-time-goes-and-what-helped)
- [Alignment faults: the menu's list view](docs/native/eka2-port.md#alignment-faults-the-menus-list-view-and-the-applications-folder-2026-11-17)
- [The "dialer freeze" was the keyguard](docs/native/eka2-port.md#the-dialer-freeze-was-the-keyguard-2026-11-18)

**Screen and input**
- [E6d: the 5800 home screen on the Galaxy Y panel](docs/native/eka2-port.md#e6d-result-2026-11-16-the-5800-home-screen-on-the-galaxy-y-panel)
- [Input: keypad and touchscreen](docs/native/eka2-port.md#input-2026-11-15-keypad-and-touchscreen-work)
- [E6e: touch in S60](docs/native/eka2-port.md#e6e-result-2026-11-16-touch-works-in-s60)
- [Key map: the Galaxy Y keys as the 5800's](docs/native/eka2-port.md#key-map-2026-11-16-the-galaxy-y-keys-as-the-5800s)
- [Screen speed and full width](docs/native/eka2-port.md#screen-speed-and-full-width-2026-11-17)
- [Synchronous screen updates](docs/native/eka2-port.md#synchronous-screen-updates-no-more-black-flashes-2026-11-17)
- [Accelerometer and rotation](docs/native/eka2-port.md#accelerometer-and-rotation-2026-11-18)
- [Filtered downscale](docs/native/eka2-port.md#filtered-downscale-2026-11-21-lcdfilter1-off-by-default)
- [Native 240x320](docs/native/eka2-port.md#native-240x320-2026-11-21-works-but-opt-in-hybridpy---native-the-default-stays-stretched)

**Sound**
- [Sound, part A: a test tone through the loudspeaker](docs/native/eka2-port.md#sound-part-a-2026-11-16--2026-11-19-solved-a-test-tone-through-the-galaxy-y-loudspeaker)
- [Sound, part B: the 5800's own sound](docs/native/eka2-port.md#sound-part-b-2026-11-19-the-5800s-own-sound-through-the-loudspeaker)
- [Volume follows the app's bar](docs/native/eka2-port.md#volume-follows-the-apps-bar-2026-11-21)
- [Unlock brightness, Java sound, and records that survive the log ring](docs/native/eka2-port.md#unlock-brightness-java-sound-and-records-that-survive-the-log-ring-2026-11-26)
- [FM Radio and the 3.5 mm headset (open)](docs/native/eka2-port.md#fm-radio-and-the-35-mm-headset-2026-11-29-s60-sees-the-headset-but-audio-and-the-radio-dont-follow-off-by-default)

**Hardware polish**
- [Backlight and sleep, RTC, vibra, battery and charging, stereo headset](docs/native/eka2-port.md#daily-driver-hardware-polish-2026-11-19---2026-11-21-backlightsleep-rtc-vibra-batterycharging-stereo-headset)

### Drivers and interfaces

| Document | What it covers |
|---|---|
| [docs/drivers/cp-ipc.md](docs/drivers/cp-ipc.md) | The Galaxy Y's modem CPU, its shared-memory IPC and the CAPI2 messages used for network, signal and SIM |
| [docs/drivers/bcm4330-download.md](docs/drivers/bcm4330-download.md) | BCM4330 Wi-Fi firmware download, boot and first ioctl over SDIO |
| [docs/drivers/bcm4330-scan.md](docs/drivers/bcm4330-scan.md) | Wi-Fi scanning: BCM4330 escan results turned into the 5800 WLAN engine's frames |
| [docs/drivers/wlan-interface.md](docs/drivers/wlan-interface.md) | The 5800's WLAN kernel interface (WlmServer, wlanldd, wlanpdd) |
| [docs/drivers/bt-bc02-interface.md](docs/drivers/bt-bc02-interface.md) | The 5800's Bluetooth HCI transport (Hci.dll, BC02.LDD) |
| [docs/drivers/audio-wifi-modem.md](docs/drivers/audio-wifi-modem.md) | Early notes on audio, Wi-Fi and modem |

### Hardware, boot and background

| Document | What it covers |
|---|---|
| [docs/hardware/bcm21553-totoro.md](docs/hardware/bcm21553-totoro.md) | BCM21553 / totoro hardware dossier: interrupts, clocks, LCD, touch, SD, UART |
| [docs/boot/device-facts.md](docs/boot/device-facts.md) | Facts read from the handset: kexec, memory, SD cards, the dedicated card layout |
| [docs/boot/cwm-odin.md](docs/boot/cwm-odin.md) | Recovery, CWM, Odin and unbricking |
| [docs/native/assp.md](docs/native/assp.md) | The native `bcm21553` ASSP and `totoro` variant |
| [assp-bcm21553/README.md](assp-bcm21553/README.md) | The boot stub and bare-metal SoC code |
| [docs/os/candidate.md](docs/os/candidate.md) | Why S60 5th Edition |
| [docs/os/donor-x6.md](docs/os/donor-x6.md) | Early donor plan (Nokia X6); the port uses the 5800 |
| [docs/qemu/hybrid-rom.md](docs/qemu/hybrid-rom.md) | The hybrid ROM idea (qembian + `sym94`) |
| [docs/qemu/wsl-build.md](docs/qemu/wsl-build.md) | Composing and booting the 5800 on Linux/WSL |
| [docs/hosted/s5360.md](docs/hosted/s5360.md) | An earlier idea: EKA2 hosted on the phone's Linux kernel |
| [linux-ref/README.md](linux-ref/README.md) | How the Linux reference kernel is used (read-only datasheet) |
| [docs/boot/logs](docs/boot/logs) | Handset logs referenced by the findings |

## Repository layout

| Path | Contents |
|---|---|
| [baseport/totoro](baseport/totoro) | The EKA2 board port: bootstrap, variant (`specific/`: interrupts, timers, PMU, audio, modem host, modem CPU, Wi-Fi, Bluetooth), display, input, SD media driver, and the Bluetooth and WLAN stand-ins |
| [assp-bcm21553](assp-bcm21553) | Bare-metal SoC code and `boot_stub.bin` |
| [tools/totoro](tools/totoro) | Build scripts (`build.sh`, `hybrid.py`, `mkdualboot.py`), the qembian patch series and the `totoro-5800` profile |
| [tools/kexec-stub](tools/kexec-stub) | `kexec_stub`: loads a native payload from the running Linux, reads the log ring |
| [docs](docs) | Documentation and findings |
| [s5360](s5360), [tests](tests) | Host-side Python models and tests |
| [variant-totoro](variant-totoro), [hosted](hosted), [qemu](qemu), [drivers](drivers) | Earlier stages of the project |
| [linux-ref](linux-ref) | Pointers to the Linux kernel used as a datasheet (the sources are not in this repository) |

## Credits and thanks

This port stands on the work of many people and projects. It would not have been possible without
them. Thank you.

- **[qembian](https://github.com/emgfc/qembian)** by emgfc: the foundation of this project. It
  builds the EKA2 kernel for current toolchains, composes hybrid ROMs from a phone's firmware,
  provides the stand-in drivers and the fake modem that answers the 5800's requests, and its tools
  (ROM tools, disassembly helpers, the gdb probes on QEMU) made most of the findings possible. The
  Galaxy Y board is a sibling of its Syborg board.
- **The Symbian Foundation and Nokia**, for releasing the EKA2 kernel and the platform sources
  under the Eclipse Public License, and for the Syborg virtual platform and its board support
  package, from which the `totoro` baseport started.
- **CodeSourcery**, for the original Syborg QEMU board.
- **Nokia**, for the 5800 XpressMusic and S60 5th Edition, whose user side runs here unmodified.
- **Samsung**, for publishing the GT-S5360 Linux kernel source under the GPL, and **Broadcom**, for
  the BCM21553 and BCM4330 drivers in it. That source was the datasheet for every register,
  power rail and chip this port drives.
- **The Linux kernel** developers.
- **QEMU** and its contributors.
- **ClockworkMod** recovery, the **CyanogenMod** project, and the **XDA Developers Galaxy Y (totoro)
  community**, whose CWM and CM11 builds with kexec support made a no-flash boot possible.
- **fedor4ever**, for [elf2e32_next](https://github.com/fedor4ever/elf2e32_next) and
  [GCC4Symbian](https://github.com/fedor4ever/GCC4Symbian), used through qembian's toolchain.
- **[EKA2L1](https://github.com/EKA2L1/EKA2L1)** and its contributors, whose documentation of
  Symbian internals was a valuable reference.
- **The GNU toolchain** (GCC, binutils), used to build the boot code and to read the firmware.

## License and legal

- Original code and documentation in this repository: MIT (see [LICENSE](LICENSE)), unless a file
  says otherwise.
- Files derived from the Syborg baseport (in [baseport/totoro](baseport/totoro), marked in their
  headers) are under the Eclipse Public License 1.0 (see [LICENSE-EPL-1.0](LICENSE-EPL-1.0)), like
  the code they come from.
- The patches in `tools/totoro/qembian-patches` keep the license of the files they change (EPL-1.0
  for the kernel and stand-ins, GPL-2.0-or-later OR EPL-1.0 for the fake modem core).
- Linux kernel sources are only referenced, not included.
- **No Nokia or Samsung firmware is included**, and none may be added. Use your own legally
  obtained copies. Symbian, S60 and Nokia are trademarks of their owners; Samsung and Galaxy are
  trademarks of Samsung. This project is not affiliated with them.
