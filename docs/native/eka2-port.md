# EKA2 on the Galaxy Y: port plan

Goal: the open EKA2 kernel (the one qembian builds for QEMU) running natively on the
BCM21553 as a new board variant, **`totoro`**, built and composed with qembian's existing
pipeline. Later, the 5800 user side runs on top, as it already does in QEMU.

## What we start from

**qembian (QEMU, `~/qembian`)**
- EKA2 kernel and BSP are already built for `__CPU_ARM1136__` / `CFG_CPU_ARM1136` with VFPv2.
  The QEMU board CPU is an ARM1136 r0p2 (`docs/hacks.md` H-cpu-arm1136), the same core family
  as the BCM21553's ARM1136JF-S.
- The Syborg baseport (`sf/adapt/qemu/baseport/syborg`) is small. The parts that change
  per board:
  - `bootstrap/syborg.{s,inc}` (605 + 86 lines): RAM/ROM/HW banks, debug char out,
    restart, super page.
  - `specific/` (about 900 lines): interrupt controller, tick timer, debug port, idle, HAL,
    RTC hook.
  - `kasyborg.mmp`, `variant.mmh`, `config.inc`, `rom/*.iby`.
- `scripts/build-syborg.sh` already takes `SYBORG_BASEPORT=<dir>`, so a `totoro` baseport
  directory builds with the same container, sbs config and rombuild flow. Output:
  `epoc32/rom/<bp>_tshell_ARMV5_udeb.img`.

**This repo: verified on the handset under kexec** (`docs/boot/device-facts.md`)

| Need of the variant | Verified BCM21553 code (`assp-bcm21553/src`) |
|---|---|
| Debug output | UART-A power-up + 8250 at 115200 (`bcm_uart_power_up`) |
| Interrupt controller | INTC 3 banks, IMR/ICR/IMSR, level, mask-all (`mmu.c`) |
| Nanokernel tick | GPT ch1, 32 kHz, IRQ 11, W1C flag (`bcm21553.c`, `mmu.c`) |
| MMU, vectors | ARMv6 sections, high vectors, SO I/O (`mmu.c`, `vectors.S`) |
| Caches | I+D on, WBWA DRAM (`bcm_caches_enable`) |
| Watchdog | WDT2 `0x088A0010`, 1 Hz, reset keeps scratch RAM |
| Restart | INFORM3 + SOFTRST (`bcm_soft_reset`) |
| Media (later) | SDIO3 read-only PIO (`sd.c`) |
| Headless diagnostics | breadcrumb in scratch RAM, read by `kexec_stub peek` |

## Design decisions

1. **Load path (now): kexec chain load.** `kexec_stub` loads two things: our boot stub at
   `0x81608000` and the Symbian ROM image at a 1 MiB-aligned physical address. The stub
   arms the watchdog, powers up UART-A, opens the log ring, turns off the MMU and caches that Linux left on, and
   jumps to the ROM's bootstrap. Nothing is written to NAND.
   **Later:** the same stub, flashed as the `boot` zImage, loads the ROM from the SD card
   with `sd.c` (cold boot, no Linux).
2. **No serial cable, so a log ring in scratch RAM.** The bootstrap's `DoWriteC` and the
   variant's debug output write every character to UART-A *and* to a ring buffer in scratch RAM
   (`0x28001000`–`0x28002FFF`, untouched by Linux and the bootloader; header next to the
   breadcrumb). The ring survives a watchdog or soft reset. `kexec_stub` gets a `log` command that
   prints it. Kernel traces, `Kern::Printf` and the crash monitor (EXMON) all go through
   this path.
3. **Watchdog as the safety net.** The stub arms WDT2. The variant kicks it from the
   nanokernel tick, so a kernel hang resets into recovery with the log intact.
4. **Physical memory map (Symbian's view)**

   | Range | Use |
   |---|---|
   | `0x80000000`–`0x815FFFFF` | modem (CP) side: never mapped as RAM |
   | `0x81600000`–`0x817FFFFF` | stub + its vectors: excised |
   | `0x81800000`–`0x81FFFFFF` | ROM image (≤ 8 MiB for kernel-side ROMs): excised |
   | `0x82000000`–`0x97FFFFFF` | RAM bank for EKA2 (352 MiB; Linux had `mem=362M` from `0x81600000`) |
   | `0x08000000`–`0x08FFFFFF` | I/O (INTC, UART, GPT, LCDC, SDIO, CLKPWR, SYSCFG, WDT, SOFTRST) |
   | `0x28000000`–`0x2800FFFF` | scratch RAM (breadcrumb, log ring, INFORM) |

5. **Copy Syborg, don't fork the kernel.** `totoro` is a sibling baseport directory in
   qembian's epocroot. The kernel, memory model and generic bootstrap stay shared. Totoro-only
   changes live in the baseport and in a qembian patch series, as the Syborg hacks do.

## Milestones

| | Exit criterion (read with `kexec_stub log` / `peek`) |
|---|---|
| **E1 boot to supervisor** ✅ | bootstrap banner, `Variant installed`, `MM::Init1`, `NTimerQ::Init1`, `K::Init3`, extension loading in the ring log; tick IRQs counting |
| E2 crash monitor + reboot ✅ | a forced `Kern::Fault` produces an EXMON dump in the ring and a reset into CWM |
| E3 file server ✅ | EFILE + ESTART with Z: from the core ROM; a text `eshell` or a log line from user side |
| E4 screen ✅ | minimal LCD PDD on the LCDC PIO path (`bcm_lcdc_*`); EWSRV text shell visible |
| E5 SD as a drive ✅ (read-only data card, read-write dedicated card) | `sd.c` as a media driver (read-only first), the 5800 ROFS from a file on SD |
| E6 5800 user side ✅ | hybrid ROM (sym94 personality) on the phone; touch, keys, GPIO, rotation |
| E7 cold boot ✅ (dual-boot `mtd6` + SD self-load) | `boot_stub` loads `SYMBIAN.IMG`+`SYMBIAN.CFG` from FAT32 SD, cold-boot HW init in place, hands-free power-on boot from `mtd6` (keeping CWM on `VolUp+Home+Power`) |

## E1 result (2026-11-15): done, and E2 with it

First run on the handset (`docs/boot/logs/e1-run1-tail.log`, the last 8 KB of the
241,754 characters written):

- Bootstrap → EKA2 kernel → kernel extensions → **file server (EFILE) running**: Z: (ROM)
  mounted, `MEDINT.PDD` loaded from Z:, the loader searching `Z:\Sys\Bin\ESTART.EXE`.
- ESTART is missing (Syborg's custom e32strt was dropped with hostfs), so `Fserv fault 11` →
  `FAULT: KERN 0x4` → the **crash monitor** (EXMON) printed its `Password:` prompt to the
  log ring and UART-A → nothing kicked the watchdog → **reset into CWM**, with the log intact.

So E2 (crash monitor + reboot) works as well. Built by `tools/totoro/build.sh`
(installs `baseport/totoro` into qembian's epocroot, `mkoby.py` derives the ROM from
Syborg's tshell .oby). Loaded with `kexec_stub chain boot_stub.bin totoro_e1_ARMV5_udeb.img`.

What was done:
- [x] `kexec_stub chain` / `log`, stub chain mode, log ring, MMU/caches off and jump
- [x] `baseport/totoro`: bootstrap (RAM `0x82000000` + 352 MB, ROM bank at `0x81800000`, BCM
      HW banks, DoWriteC → ring + UART-A, restart → INFORM3 + SOFTRST, fast counter GPT0)
- [x] `specific/`: INTC dispatch (3 banks, 96 lines), GPT1 tick (977 µs), WDT kick (stops after
      60 s in E1 so a good boot also ends in a reset), debug output → ring + UART-A,
      crash monitor → ring + UART-A
- [x] kernel ROM: EKERN, variant, BTRACEX, EXMON, MEDINT, EUSER, HAL + the shared user side

Next (E3): put a generic ESTART (and an `estart.txt` without hostfs) in the ROM, cut F32's
udeb trace (it fills the 8 KB ring), and see the user side start.

## E3 result (2026-11-15): user side starts, stops at the screen

Changes: Syborg's ESTART built for totoro without hostfs (`baseport/totoro/estart`),
`estart.txt` with **C:** on the internal RAM drive (MEDINT, formatted at cold boot);
`kerneltrace 0x80000041` (KPROC instead of KBOOT, which switches on F32's own trace and
flooded the ring); UART output from the bootstrap, variant and crash monitor no longer waits for THRE (the
bootstrap's ~190k-character page-table dump alone cost ~16 s at 115200 baud); variant
diagnostics in breadcrumb words 32-39 (`kexec_stub peek 28005080`).

Run (`docs/boot/logs/e3-run2-tail.log`): EFILE → **ESTART** → **domainSrv.exe** →
**EWSRV.EXE** all created, then `Thread EWSRV.EXE::Main Panic WServ fault 6` = 
`EWindowsInitialisation`: EWSRV loads `EDISP.DLL`, the generic screen driver, which
needs the display HAL and framebuffer that `LCD.DLL` provides. Syborg's LCD.DLL
drives QEMU's framebuffer, so it is not in the totoro ROM. EWSRV is system-critical:
KERN 4 → crash monitor → watchdog reset.

Variant breadcrumb at the fault: 185 GPT1 ticks = 185 IRQs, all IRQ 11 (the tick works; it
froze when the crash monitor masked interrupts), 0 spurious, GPT1 CSR `0x89400000`,
IMR0 `0x800`. Whole boot to EWSRV in under a second after `Init3`.

Next (E4): a totoro `LCD.DLL`: a framebuffer in RAM (240x320), the display HAL
attributes EDISP reads, and a periodic DFC that copies the framebuffer to the panel's
GRAM by LCDC PIO (`bcm_lcdc_*`, verified in the stub). Then EWSRV and ESHELL on the screen.

## E4 result (2026-11-15): the Symbian text shell is on the Galaxy Y's screen

`baseport/totoro/fb` (LCD.DLL): Syborg's framebuffer driver with the QEMU registers
removed. Fixed 240x320 panel (2592 x 3456 twips), 32 bpp framebuffer in RAM, the
display HAL unchanged, and a refresh DFC (`NTimer` every 102 ticks, about 100 ms) that pushes
the framebuffer into the panel's GRAM by LCDC PIO (DCS 0x2A/0x2B/0x2C, unpacked RGB888,
bounded FIFO waits), the path the stub's colour bars proved. `EKDATA.DLL` (keyboard
data, no hardware) comes from the Syborg build.

Run (`docs/boot/logs/e4-run1-tail.log`): ESTART → domainSrv → **EWSRV** → **ESHELL**, no
faults. **The text shell was visible on the phone's screen** (confirmed by looking at the
handset). Breadcrumb: 70,306 ticks = 70,306 IRQs (about 69 s), 0 spurious, 52,113 idle entries, 60 watchdog
kicks, **510 frames** pushed (about 7 frames/s). Then the planned E1 stop: no kicks after
61,440 ticks, watchdog reset into CWM.

Open points: no input yet (keypad/touch), colour order and orientation not yet checked
against a known pattern, PIO refresh costs CPU (DMA + TE later), RAM drive only.

## Input (2026-11-15): keypad and touchscreen work

Found on the live phone (`/sys/bus/i2c`, dmesg): touch = **Silicon Labs F760** at I2C `0x20`
(vendor 0x15, HW 1, SW 0xa) on the GPIO bit-banged bus `i2c-3` (SCL GPIO 26, SDA GPIO 27,
INT GPIO 30); keypad = BRCM keypad block (IRQ 5); power key = MAX8986 PMU.

`baseport/totoro/input` (EINPUT.DLL, kernel extension, original code), polled every 20 ticks:
- keypad: `~KPSSR0` at `0x088CE0A0`, bit = col + (row % 4) * 8 → Vol+ (bit 0) =
  `EStdKeyIncVolume`, Vol- (bit 8) = `EStdKeyDecVolume`, Home (bit 16) = `EStdKeyApplication0`;
- F760 over bit-banged I2C: write `{0xAA, 0x02}`, read 13 bytes; touch point → `EButton1Down` /
  `EPointerMove` / `EButton1Up`; the capacitive **Menu/Back keys come from the touch controller**
  (`buf[1]`), mapped to `EStdKeyDevice0/1` (the S60 soft keys);
- digitiser HAL: 240x320, no offset.

Test run (`docs/boot/logs/input-run1-events.log`): every key (Vol+, Vol-, Home, Menu,
Back) produced down/up events; taps and drags produced pointer events with sensible
coordinates. 4,741 controller reads, **0 I2C errors**, 38 key and 314 pointer events.

Open: power key (PMU interrupt), interrupt-driven touch instead of 50 Hz polling,
calibration and orientation checked against the S60 UI.

## E5 result (2026-11-15): the SD card is drive E: (read-only)

`baseport/totoro/medsd` (MEDSD.PDD, original code): the verified `sd.c` protocol in a local
media driver on the kernel's linear I/O slots: polled PIO, CMD17, 4-bit at 13 MHz. It reports
the first MBR partition and registers as local drive 1 (`EFixedMedia1`, Syborg's NVMem slot).
**Read-only by construction**: `KMediaAttWriteProtected`, write/format/enlarge/reduce return
`KErrAccessDenied`, and only CMD0/2/3/7/8/9/17/55 and ACMD6/41 are ever sent. `estart.txt` mounts it as
`E:  1  ELOCAL  FAT  0  FS_SYNC_DRIVE` (never a format flag on this line).

Run (`docs/boot/logs/e5-run2-sd.log`): card 30,320,640 sectors (SDHC), partition 0x0C at
LBA 2048; F32 mounted E: (15,505,293,312 bytes); ESTART listed the 39 root entries, the
same as Linux, file sizes exact (e.g. `PA-v1.5-stable-1.0-20230408.zip` 115,987,925).
First run: ESTART's listing code left with no trap handler (E32USER-CBase 69); fixed
with `CTrapCleanup` + `TRAP`.

**Writes are a decision for the user**: this card holds their files and the only backup
copies of the NAND dumps (also kept on the PC). Options: a dedicated second card, or a
separate partition, before any write path is enabled.

## E5 writes (2026-11-15): dedicated card, CID allowlist

- Second card: SanDisk `SD64G`, CID `035344534436344785e2e51714017b00`, came NTFS. With the user's
  go-ahead it was retyped `0x0C` and formatted FAT32 (`newfs_msdos -F 32 -L SYMBIANRW`) from CWM,
  after re-checking the CID. 1,948,451 clusters of 32 KB, partition at LBA 2048.
- MEDSD writes only to cards in `KWritableCids` (Linux sysfs CID strings); the user's data card
  (`275048534431364760c92416b2017c00`) is excluded, enforced by `tests/test_sd_cid.py`. Writes:
  CMD24 single block, read-modify-write for partial sectors, DAT0 busy wait. No format support.
- **Bug found:** with `FS_SYNC_DRIVE`, efat32 skips its free-space scan thread ("the drive is
  synchronous, skipping"), so a dirty FAT32 volume shows 0 free and every allocation fails with
  KErrDirFull/KErrDiskFull. Fixed: E: is mounted asynchronously (flags `0`). Found with the
  FAT driver's own trace (`RFs::SetDebugRegister(KFSYS)` from ESTART).
- ESTART calls `RFs::FinaliseDrive(EFinal_RW)` after writing, so the FAT32 clean bit and FSInfo are
  set before the run ends in a watchdog reset.

Run (`docs/boot/logs/e5-rw6-write.log`): free 63,846,809,600 bytes at mount; wrote
`E:\TOTORO_RW.TXT` (100,160 bytes), read back **MATCH**, FinaliseDrive r=0 (clean bit set),
208 SD block writes. **Checked independently in Linux (CWM)**: same size, header text and all
100,000 pattern bytes match; `fsck_msdos -n` clean apart from an advisory FSInfo next-free hint.

## E6 plan: the 5800's S60 user side on the Galaxy Y

qembian already boots the 5800 (RM-356, `sym94`) to the home screen in QEMU: `kernel-side.img`
(our EKA2 + Syborg baseport + stand-ins, `scripts/build-standins.sh`) + the firmware's user side,
combined by `tools/romcompose.py` into `hybrid.img` (~45 MB core), plus `.rofs` (~96 MB,
ROFS1/2/3) served from a flash window by the `medrofs` stand-in.

**Stand-ins (13), by hardware dependency** (`grep KHw/EInt` in `src/standins`):

| Stand-in | Needs | On totoro |
|---|---|---|
| nokiaiscdriver(+extension), sisadriver, iscisimultiplexer (fake modem), custom, secldd, lightldd/pdd, aamdaifdriver | nothing (pure software) | unchanged, rebuilt for totoro |
| `d_display` (S60 DisplayDriver) | Syborg fb + GL, `EIntFb` | **rewrite** on our LCDC path |
| `exyin` (S60 touch digitiser) | Syborg pointer | **rewrite** on the F760 code (EINPUT) |
| `medrofs` (Z: ROFS1/2/3) | flash window at `0x60000000` | point at the ROFS image in RAM |
| `mednvmem2` (E:) | Syborg NVMemory | drop; drives from MEDSD/MEDINT |

**Screen** (decision in `docs/os/candidate.md`): S60 5th is laid out for 360x640 and the panel
is 240x320. First picture: `d_display`/LCD expose a 360x640 framebuffer and push it to the
panel downscaled by 2/3; touch is scaled by 3/2. Native QVGA resources are a later project.

**Memory (physical)**

| Range | Use |
|---|---|
| `0x81600000`-`0x817FFFFF` | boot stub |
| `0x81800000`-`0x857FFFFF` | core `hybrid.img` (64 MB slot) |
| `0x85800000`-`0x8B7FFFFF` | ROFS image (96 MB slot), mapped by medrofs |
| `0x8B800000`-`0x97FFFFFF` | EKA2 RAM, about 200 MB (the 5800 had 128 MB) |

**Measured (2026-11-15):** CWM has 263 MB RAM, 237 MB free, and a 128 MB `/tmp`; `hybrid.img` is
45.0 MB and `hybrid.img.rofs` is 96.3 MB. Staging all 141 MB through kexec (a user copy plus the
kernel's copy) does not fit. Preferred: **ROFS from a raw partition on the dedicated SD card**,
read by a totoro `medrofs` through the MEDSD code; kexec stages only the 45 MB core (fits
easily, and is also what a cold boot (E7) needs). Fallback: mmap-streamed kexec of everything.

**Steps**
1. E6a: a totoro device profile for the 5800 firmware (baseport `totoro`, stand-ins as above),
   `kernel-side.img` built from the totoro baseport, `hybrid.img` composed.
2. E6b: loader + bootstrap for the bigger layout (4-segment kexec chain, ROM slot 64 MB,
   RAM bank `0x8B800000`).
3. E6c: totoro `medrofs` (RAM address), `d_display` + scaled LCD, `exyin` on F760, S60 key map
   (Home = application key, Menu/Back = soft keys, volume).
   ROFS now lives on the dedicated card's raw partition p2 (`docs/boot/device-facts.md`):
   a totoro `medrofs` reads the header from p2's first sector and serves drives 9/10/11 through
   the shared SD code (one SDHCI owner, with a mutex between MEDSD and MEDROFS).
4. E6d: boot and read the log ring for the S60 start-up chain (starter, SysAp, AknCapServer,
   home screen), one blocker at a time.

## E6 findings (2026-11-15, continued): what the 5800 user side really needs from the board

Read from qembian's sources (`scripts/build-standins.sh`, `src/standins`, `src/hosted`):

1. **Build path.** `build-standins.sh` builds the profile's stand-ins against `kernel.baseport` and
   lays them into `epoc32/rom/<bp>/<bp>_tshell_ARMV5_<var>_rom.oby` after the first `device[]`
   line, giving `kernel-side.img`; `romcompose.py` keeps only its kernel side. Profiles inherit with
   `extends = "<id>"` (arrays of tables merge by `name`, `remove = [...]` drops entries), so a
   `totoro-5800` profile can override just `kernel.baseport`, drives, config and stand-ins.
   Needed: `mkoby.py` writes `totoro_tshell_ARMV5_udeb_rom.oby`; the profile is installed into
   qembian's `models/` from this repo.
2. **Board config.** Stand-ins read settings with `BoardConfig()`, a `key=value;` string at
   `KHwSVPPlatformDevice + 0x400` (QEMU's platform device). 5800 string:
   `modem.imei=…;modem.power_off_ms=3000;modem.ind=09ef0506@35>09c0;modem.simst=01:01;exyin.rotate=270;audio.ring_units=16;audio.lead_pct=25;d_display.caps=27;d_display.native=landscape;d_display.pitch=2560;d_display.rows=360`.
   Totoro: point `KHwSVPPlatformDevice` into scratch RAM (string at `0x28006000`), written by
   the boot stub from the kexec chain descriptor.
3. **Display.** `d_display` takes geometry and the framebuffer from the LCD HAL; its only
   hardware use is the Syborg fb ORIENTATION/PARTIAL registers (+ an optional GL device, unused
   for the 5800). Totoro: `KHwBaseClcd` → a scratch "virtual fb register" page that our LCD
   driver reads (rotation). `lcd_n95` builds the baseport's `fb/syborg_fb.cpp`, i.e. our LCD.DLL:
   take width/height from board config (360x640, landscape HAL, 2560-byte pitch) and push to the
   panel at 1/2 scale (180x320 picture, 30-pixel bars; 360x640 at 2/3 would be 427 rows high).
4. **Modem.** The ISC stand-ins talk to QEMU's `syborg-modem` registers, and the CMT peer
   (ISI replies, SIM, SMS, power) runs **in QEMU** (`syborg_modem_core.c`). That core is a plain C
   library also used by hosted EKA2 (`src/hosted/variant/hmodem.cpp`, `__HOSTED__` register hooks
   in `_shared/iscpeer.inl`). Totoro: host the core in a kernel extension (timers on NTimer/DFC,
   "interrupts" as DFC callbacks) and route `ModemRead/ModemWrite` to it, as hosted EKA2 does.
5. **Touch.** `exyin` reads the Syborg pointer registers after `EIntPointer`. Totoro: a
   virtual pointer page fed by EINPUT's F760 code, plus a callback/soft interrupt into exyin's ISR.
6. **Audio.** `aamdaifdriver` uses QEMU's audio device (`_shared/sybsnd.h`). Totoro: a silent
   stub page (as hosted EKA2's `hsnd.cpp`).
7. **ROFS.** MEDSD also registers drives 9/10/11 (`EFixedMedia2`, `KPartitionTypeRofs`) from the
   card's p2 (SYBROFS v2 header), sharing MEDSD's DFC queue so one thread owns the SDHCI.
8. **Memory.** Core `hybrid.img` 45 MB at `0x81800000` (64 MB slot); EKA2 RAM `0x85800000`–
   `0x97FFFFFF` (296 MB). kexec stages 45 MB (fits CWM's 237 MB free and 128 MB `/tmp`).

**Order:** (a) ROFS in MEDSD + memory/loader + board config, (b) modem core in-kernel, (c) profile +
kernel-side build + hybrid compose, (d) display scaling, (e) touch bridge and audio stub, (f) boot and
work through the S60 start-up in the log ring.

## E6a result (2026-11-15): ROFS from the card, new memory layout, board config

Run `e6a-run2` (kexec `chain boot_stub.bin e1.img board.cfg`, dedicated card in): boots to the text
shell on the new layout (ROM slot 64 MB at `0x81800000`, EKA2 RAM `0x85800000`, 296 MB), then the
2-minute watchdog stop resets it into CWM. Logs: `docs/boot/logs/e6a-run2-tail.log`.

- **ROFS.** MEDSD finds p2's SYBROFS v2 header and registers the ROFS media; with
  `Y: 9 EROFS ROFS` in `estart.txt`, ESTART lists the 5800's first ROFS image: `DevIcon.fil`,
  `DevLogo.fil`, `feeds_view_template.html`, `private\`, `Resource\`, `Sys\`, `System\`
  (write-protected, as it should be). E: still mounts and passes the write test alongside it
  (both drives share MEDSD's one DFC queue). SD crumbs: ~17,000–32,000 reads, ~210 writes,
  no init error.
- **Board config.** The stub copies the config string from the chain descriptor to
  `0x28006000`. The kernel reads it back at Init3 and again at the end of the run:
  `totoro: board config at end [modem.imei=490154203237518;exyin.rotate=270;…]`.
  Crumbs: word 53 = stub staged 0x80 bytes, first byte `m`; words 51–52 = kernel saw the same
  string (`mode…`).
- **Gotcha.** After the watchdog reset, `0x28006000` holds garbage: the bootloader uses that
  scratch area itself. Verify the config only from inside the run (log or crumbs 51–53), never by
  peeking it from CWM afterwards.
- **Log ring.** A full boot writes ~200 KB of kernel trace, so the 8 KB ring keeps only the last
  part. Anything that must be seen after a run goes into crumbs or is printed again just before
  the watchdog stop (as the board config now is).

Next: E6b, hosting `syborg_modem_core.c` in the kernel.

## E6b result (2026-11-16): qembian's fake modem runs in the totoro kernel

The modem core (`src/qemu-syborg/hw/arm/syborg_modem_core.c`, unchanged) is hosted by the variant
(`baseport/totoro/specific/totoro_modem.cpp`), modelled on qembian's hosted board (`hmodem.cpp`):

- **Registers.** The ISC stand-ins will reach the two 0x2000 windows through the exported
  `TotoroModemRead/Write(addr)` (kasyborg ordinals 38/39, frozen in `baseport/totoro/eabi/kasyborg.def`).
  `KHwBaseModem` (`0xC6100000`) is only a token address, never mapped. E6c adds the matching
  `#elif defined(__TOTORO__)` branch to qembian's `iscpeer.inl` (`variant.mmh` already defines `__TOTORO__`).
- **Interrupts.** Virtual lines `EIntModem0/1` = 160/161 (after the GPIO range 96..159).
  `SyborgInterrupt::SetVirtual` sets the level; `IrqDispatch` runs high and enabled virtual lines after
  the INTC banks, so latency is at most one 1 ms tick.
- **Timers.** NTimer one-shots; callbacks run the core in the timer IDFC.
- **Locking and stack.** Every core call runs with interrupts off (unicore) on a private 20 KB stack
  (`TotoroCallOnStack`): the core keeps 2 KB frames on the stack, more than a supervisor stack can spare.
  Guest errors are buffered and printed after the call.
- **Power.** `MTC_POWER_OFF`/`RESET` → a DFC → `Kern::Restart` (into recovery for now).
- **Build.** This sbs ignores `OPTION GCCE`, and the core is C99, so `tools/totoro/build-modemcore.sh`
  compiles it (plus `modem/modem_env.c`: memcmp/strlen/strchr…, a small `vsnprintf`, host-tested in
  `tests/test_modem_env.py`) with sbs's own flags plus `-std=gnu99` into `_totoro_modemcore.lib`.
  `tools/totoro/gen_modem.py` makes the reply table (`modem_replies.inc`, 53 replies) and the board config
  (`rom/out/totoro-5800.cfg`) from qembian's `nokia-5800-rm356` profile.

**Self-test on the phone** (`modem.selftest=1` in the board config; log `docs/boot/logs/e6b-run1-modem.log`):
ID `c51d0020`; `MTC_STATE_QUERY_REQ` answered at once with `0x65` plus the MTC state indication (held:
no interrupt); a RAPIDO `0xF3/0x34` answered by `0x35` after 83 ticks (`audio.ring_units=16` → 80 ms)
through the NTimer, virtual IRQ 160, ISR and DFC. Result crumb word 54 = `0x5303000f` (all four checks).
The rest of the boot is unchanged (E: write test, Y: ROFS listing).

Side note: MEDSD.PDD re-exports libgcc's `__aeabi_uidiv`/`__udivsi3` (unfrozen exports since E5); harmless.

Next: E6c, the `totoro-5800` profile, the stand-in build against the totoro baseport, and the hybrid image.

## E6c result (2026-11-16): the 5800's S60 user side runs on the Galaxy Y

`tools/totoro/hybrid.py` builds `totoro-5800`: qembian's `nokia-5800-rm356` profile merged with
`tools/totoro/totoro-5800/profile.toml` (baseport `totoro`; `medrofs` and `mednvmem2` removed; our
`ESTARTCOMP.TXT`), the stand-ins built against the totoro baseport by qembian's own
`build-standins.sh` (container side), and the hybrid composed by `device.build` → `romcompose.py`
from the 5800 firmware qembian already extracted (linked into `build/roms/totoro-5800/`, never copied).
`tools/totoro/build.sh` also writes `totoro_tshell_ARMV5_<var>_rom.oby` for it.

- **Image:** `hybrid.img` 44.9 MB; our kernel side at 0x825FD000–0x82AD9000 (after the firmware,
  inside the 64 MB slot). Its ROFS (`hybrid.img.rofs`) is byte-identical to the card's SYBROFS copy.
- **Drives** (`ESTARTCOMP.TXT`): C: internal RAM (LD 0, formatted each boot), Z: ROFS1/2/3 from the
  card (LD 9/10/11), E: the card's FAT partition (LD 1) with **no** format/scan flags. No D:.
- **Board symbols for stand-ins** (`syborg.h`): virtual IRQs `EIntFb` 162 and `EIntPointer` 163;
  `KHwSVPAudioDevice` is a zero scratch page (audio absent → silent); d_display's GL probe lands on the
  breadcrumb page and never matches. Pages 0x6400–0x7FFF are zeroed at Init1.
- **qembian change:** a three-line `__TOTORO__` branch in `src/standins/_shared/iscpeer.inl`
  (`tools/totoro/qembian-patches/iscpeer-totoro.patch`, applied by `hybrid.py` if missing).
- **Run time:** board config `totoro.run_s` (hybrid: 240 s) before the deliberate watchdog reset.

Runs (config `rom/out/totoro-5800-hybrid.cfg`):
1. `KERN 52` (EStartExtensionsFailed) right after exyin: exyin's digitiser HAL clashed with EINPUT's.
   EINPUT now leaves the digitiser to exyin when the board config has `exyin.*` (keys stay in EINPUT).
2. No crash for 240 s: GSServer, Autolock (killed −33), the location stack, Phonebook, vcommandmanager;
   the ISC stand-in talks to the in-kernel modem (channel 53). StartupSettings exits −18.
   Log: `docs/boot/logs/e6c-run2-s60.log`.
3. Start-up milestones, now in crumbs 55–58 (sniffed from the kernel's `SYBPROP` lines by
   `DebugOutput`): system state 101f8766/41 = 104 at 38 s; UI phase 101f8766/46 = 101 at 42 s, not
   104 (qembian's home-screen milestone comes after the first-boot queries, which need touch).

Next: E6d (LCD.DLL as the 360×640 landscape HAL with 1/2-scale panel output and `EIntFb` vsyncs),
then E6e (F760 touch → exyin's pointer page + `EIntPointer`) to answer the first-boot queries.

## E6d result (2026-11-16): the 5800 home screen on the Galaxy Y panel

LCD.DLL as built for the hybrid (qembian's `lcd_n95` stand-in compiling our `fb/syborg_fb.cpp` with
`SYBORG_FB_N95`) now:

- takes the phone's screen from the board config (`lcd.width=360;lcd.height=640`, written by
  `hybrid.py` from `[board.display]`) and reports it natively landscape as on the 5800: HAL 640×360,
  2560-byte lines (= `d_display.pitch`), 1.6 MB buffers;
- turns the picture as QEMU's syborg-fb does, from d_display's ORIENTATION register on its virtual
  fb page (quarter turns clockwise memory → screen), and pushes the 360×640 screen at 1/2 scale
  (nearest pixel) to the 240×320 panel: 180×320 in the middle, 30-pixel black bars left and right;
- runs d_display's vsync: a 60 Hz NTimer sets FRAME_COUNT and, while INT_MASK bit 0 is set,
  INT_CAUSE bit 0 and a **pulse** on `EIntFb`. Pulses (`TotoroVirtualIrq(id, 2)`, kasyborg
  ordinal 42) are dispatched once and cleared, since d_display's ISR never lowers the line.
- Not done: d_display's partial (power-save) mode is ignored; panel push is ~10 frames/s.

`hybrid.py` writes the whole board config (`rom/out/totoro-5800-hybrid.cfg`: qembian's keys, the LCD
size, `[totoro] board_config` from `profile.toml`).

**Run** (`docs/boot/logs/e6d-run1.log`): the owner saw the Nokia logo and start-up animation, upright,
with black bars on both sides, then the first-boot city query, answered "Afghanistan" with the
capacitive Menu key (EINPUT's touch keys), and the **home screen**. Crumbs: UI phase 101f8766/46 =
**104 at 86 s** (qembian's 5800 idle milestone), system state 110 at 110 s. Touch does not work yet
(E6e). Messaging was killed −33 (as Autolock earlier).

Next: E6e, F760 touch → exyin's virtual pointer page + `EIntPointer`.

## E6e result (2026-11-16): touch works in S60

exyin (qembian's digitiser stand-in) reads syborg-pointer v2 registers. A RAM page cannot be that
device's FIFO, so totoro's `ReadReg`/`WriteReg` (`specific/syborg.h`) route `KHwBaseKmiPointer` to a
pointer FIFO in the variant (`specific/totoro_pointer.cpp`: 64 entries; LATCH pops the head into
X/Y/FLAGS/TS; VERSION 2; exports `TotoroPointerRead/Write/Push`, kasyborg ordinals 43–45). No qembian
change. EINPUT (with `exyin.*` in the board config) turns each F760 sample into a FIFO entry —
DOWN/MOVE/UP, x/y in host screen units (0..0x7FFF over the portrait screen, from the panel's middle
`lcd.width/2` columns; the side bars clamp to the edge) — and each push pulses `EIntPointer`.
exyin then applies `exyin.rotate=270` and its default calibration onto the 640×360 HAL screen.

Run (`docs/boot/logs/e6e-run1-touch.log`, with `exyin.trace=1`): panel (149,233) → exyin D (465,121),
i.e. screen (238,466) of 360×640 turned by 270°, as expected. The owner confirmed taps work.
Home screen at 112 s (UI phase 104). `totoro.run_s` is now 300.

Next candidates: audio stub (exyin-like silent device is already there; check the start-up tone hack),
S60 key map for the Galaxy Y keys, a persistent C: (SD partition or file), the −33 kills
(Autolock, Messaging), panel refresh rate, and turning off the E1 watchdog stop for longer sessions.

## E7 (2026-11-16): a persistent C: on the SD card

The SYBROFS partition (p2, 512 MiB) holds 96 MB of ROFS data, so C: lives in the same partition:
a fixed region 128 MiB after its start, 256 MiB long (LBA p2+0x40000, 0x80000 sectors). No
repartitioning; the region was all zeros before.

- MEDSD serves it as a third medium (`DMediaDriverSdUser`, `EFixedMedia3`, local drive 2, FAT,
  internal), set up only on the allowlisted (writable) card and only if the ROFS data ends below the
  region and the partition is long enough. Every write is bounded to the region; FAT (E:) writes are
  now bounded to p1 (before: the whole card). Format chunks are acknowledged without erasing
  (efat32 writes its own boot sector, FATs and root directory).
- `ESTARTCOMP.TXT`: C: 2 `FS_FORMAT_CORRUPT,FS_SCANDRIVE` (formatted only when it does not mount),
  D: 0 back on internal RAM (the 5800's D:), E: p1 unchanged.

Runs (`docs/boot/logs/c-drive-runs.log`):
1. EStart formatted C: (boot sector OEM "EPOC", FAT16; 12 MB used after first boot); the owner chose
   Turkey at the first-boot query; home screen at 118 s. The ROFS bytes on p2 still match
   (MD5 `429a5861…`), checked from CWM before and after.
2. Next boot: home screen at **30 s** (first boots 86–118 s): no first-boot queries, C: kept.

Gotcha: inspecting C: from CWM with a loop mount of a /tmp copy left loop0 attached to the deleted
file; the next kexec froze CWM (battery pull). Inspect with dd/md5sum only, or detach the loop
device (`losetup -d`) and reboot CWM before a run.

## Performance (2026-11-16): where the time goes, and what helped

The owner found the 5800 UI laggy. Measurements added to the variant (kept):

- a 1 MHz free-running GPT channel (`KGptPerfChannel` 2) for timing;
- idle time summed around WFI (`Syborg::Idle`), LCD.DLL's panel push time summed per frame;
- a sampling profiler: at each 1 ms tick the interrupted thread (names copied from the raw
  `NameBuf()` at first sight: `DObject::Name` may not run in an ISR, and a thread may exit before
  the report); every 10 s `totoro prof:` lines (top 6 threads) and a `totoro perf:` line (idle %,
  LCD push %, log chars/s, ARMAHB clock mode). Crumbs 59–63 keep clock mode, totals and the last
  window after the reset.

Findings (`docs/boot/logs/perf-runs.log`):

- CPU clock: ARMAHB mode 0xF (APPS PLL / 1.5 = 832 MHz), left by CWM and kept. Not the problem.
- The 5800 draws in software (no GPU on the 5800), so slow drawing is CPU time.
- Full-screen PIO push: 39 ms per frame, ~7 frames/s, 27.5 % of the CPU, in DFC thread 0
  (priority 27, above every app). Window server + font/bitmap server ~24 %, idle ~24 %, SD ~5 %.

Tried and reverted (both felt worse to the owner):

1. Dirty-rectangle push (compose the 1/2-scale frame, compare, send the changed rectangle) at
   ~20 checks/s from an own DFC thread at priority 12: composing alone cost ~31 % (≈15 ms per
   check; the frame buffer is mapped uncached, and the rotated reads stride 2560 bytes), and at
   priority 12 the home screen starved the push: changes reached the panel seconds late.
2. The same with the frame buffer mapped fully cached and the push at priority 24: composing still
   ~24 %, and the owner saw overlapping UI remnants (likely cache aliasing between mappings).

What helped (slightly): an optimised (`urel`) kernel side. qembian builds `urel` with
`scripts/build-kernel.sh urel` then `scripts/build-syborg.sh urel`, after one fix: qembian's
`sexecpers.cpp` shim calls `DObject::ObjectId()`, an inline defined only in `object.cpp`, which an
optimised build does not emit out of line (`tools/totoro/qembian-patches/sexecpers-urel.patch`, an
identical inline definition). `tools/totoro/build.sh urel` and `profile.toml [kernel] variant =
"urel"` then give a 42.0 MB hybrid (EKERN 420 KB instead of 1.1 MB). The profile stays on `udeb` for
development.

Open: the LCD push is the largest fixed cost. Candidates: the LCDC DMA path Linux uses
(`csl_lcdc.c`), pushing only on d_display's frame posts / Wserv activity, or an uncached shadow read
in memory order for the rotation.

## Key map (2026-11-16): the Galaxy Y keys as the 5800's

| Galaxy Y | 5800 key | Scan code | Path |
|---|---|---|---|
| Home | Menu | `EStdKeyApplication0` (0xB4) | keypad row 2 col 0 |
| Menu (capacitive, left) | Call | `EStdKeyYes` | F760 touch key (and keypad row 2 col 1) |
| Back (capacitive, right) | End | `EStdKeyNo` | F760 touch key (and keypad row 3 col 1) |
| Vol + / − | Volume | `EStdKeyIncVolume`/`DecVolume` (0xA2/0xA3) | keypad col 0 rows 0/1 |
| Power | Power | `EStdKeyDevice2` (0xA6) | MAX8986 PMU `ENV2` bit 0 over I2C1 |

The 5800's softkeys are on its touch screen, so the capacitive keys became Call/End (the owner's choice).

**Power key.** It is not on the keypad: the MAX8986 PMU (I2C1 at `0x088A0020`, address 0x08, Linux
`ponkey-max8986.c`) reports it. EINPUT polls `ENV2` (0x4D) every ~60 ms, **read only** (the PMU also
sets the regulators; `INT1` is never read, as reading clears it), through the SoC's I2C1 controller
polled the way Linux's `i2c-bcm1161.c` drives it. Two findings:

- Linux gates the controller between transfers (`CLKPWR + 0x1B8` HSBSC enable, and the CLKEN
  autosense bit), so after kexec it is off: every read timed out (crumb word 52 = `0xE0000015`) until
  EINPUT turned both on.
- `ENV2` reads 0xA0 idle and 0xA1 while the key is held; the first read is taken as the idle level, so
  a wrong polarity guess could never hold the key down.

Crumb word 52 keeps the power-key state after the reset (`0x1<ENV2><poll>` or `0xE…` errors).

Runs (`docs/boot/logs/keymap-runs.log`): the owner confirmed Home → Menu, Call and End, and Power →
profile menu. Volume keys reach the 5800 with the right codes but show nothing on the home screen
(no call, no media; audio is absent on this port), to recheck with audio. Seen during the End-key
tests: `Telephone` Panic ViewSrv 11 and `PhoneServer` Panic USER 70 (open).

## Screen speed and full width (2026-11-17)

Goal (owner): more frames per second and no black side bars.

**Side bars.** The 5800 screen is 9:16, the panel 3:4. A 3:4 Symbian screen was tried in qembian's QEMU
(a background agent): the firmware's two layout packs are `10283389.dll` "Qhd_touch" (360x640 / 640x360) and
`10281fc6.dll` "Qvga" (240x320 / 320x240, non-touch, for the old-apps compatibility window). 480x640 and
360x480: `akncapserver Panic CdlEng 7` (no layout), NOKIA logo forever; 240x320: `akncapserver` killed -20
over and over. So LCD.DLL now **stretches** the screen over the whole panel (`lcd.stretch`, default 1): rows
at 1/2, columns at 2/3 (2 of every 3), everything a third wider. EINPUT maps touch over the full width too.

**Where the time went** (per-check statistics, `totoro LCD:` line every 10 s):

| | before | now |
|---|---|---|
| send a frame | 28 ms of CPU PIO (365 ns per blocking LCDC write; `WTR` already Linux's fast 0/3/3) | 32-36 us to start a DMA chain; the transfer takes up to ~35 ms on its own |
| find changes | rotated uncached reads of the whole 360x640 frame buffer: 14 ms per check (33 MB/s) | only WSERV's dirty box (below); 5 ms per check while active, nothing when idle |
| LCD share of CPU | 14-30 % | 3-4 % |

Notes:
- DMA: the PL080-style controller at `0x08020000` (Linux `plat-bcmap/include/plat/dma.h`), channel 0,
  memory to peripheral, request line 19 (LCD), 32-bit, src burst 32 / dst burst 16, 19 list items of up
  to 4080 words from a physically contiguous cached shadow (cleaned before each frame) into LCDC `DATR`
  (`0x08030004`), LCDC CR bit 31 (DMA) + bit 7 (unpacked 888) during the transfer. `lcd.dma=0` = CPU writes.
  The next check waits while the channel is enabled; a stuck one (200 ms) falls back to CPU writes.
- Reading through a second, cached, supervisor-only view of the frame buffer (lines invalidated with
  `Cache::SyncMemoryBeforeDmaRead`; `AfterDmaRead` is a no-op on ARM11 and gave stale pictures) and
  `#pragma GCC optimize ("O2")` (the udeb kernel side is `-O0`) did **not** make full reads faster: it is
  memory bandwidth. The caches are on (`SCTLR 0x00c5387f`, printed at boot).
- WSERV's dirty rects: qembian's `d_display` gets them as ctl 9 (`{x | w<<16, y | h<<16}`, portrait screen
  coordinates) and ctl 8 (whole). `tools/totoro/qembian-patches/d_display-dirty-totoro.patch` (under
  `__TOTORO__`) merges them into a box in the fb register page (regs 20..24) and answers them without a log
  line (`KStubHandledQuiet`: one line per update filled the 8 KB log ring). LCD.DLL takes the box, reads it
  and the previous box again (WSERV may report before it has finished drawing), and the whole screen
  every 0.5 s as a safety net.
- Refresh: up to `lcd.fps` (default 30) checks/s while the picture changes, about 10/s after a second
  without changes.
- Test runs are now 2 minutes (`totoro.run_s=120`). Careful: the first minutes after boot are busy (SD card,
  icon precache, font server, voice command training: idle ~17 %), so everything feels slower then.

**Dialer lag (fixed).** As digits are typed, nokiatsy sends PN_CALL (0x01) message 0x28, the
emergency-number check, with the number so far; the fake modem had no reply, and each digit waited for the
previous check's ~10 s timeout (reproduced in QEMU). qembian `platform/isi/replies-bb5.txt` now has
`reply 01 28 29 00 00  # on: 5800` (NOKIATSY's 0x29 parser at 0x809a7034 [verified code]: byte [10] = 1 means
emergency, anything else "not an emergency number"; so 112/911 are treated as ordinary numbers too), with
the regression test `test_5800_dialer_emergency_check_answered` in qembian `tests/device_py_test.py`.
`tools/totoro/build.sh` regenerates the totoro table from it. Owner: digits appear at once.

**The kernel side was unoptimised.** Benchmarks (kexec_stub `membench` under CWM's Linux vs the same loops in
LCD.DLL) first suggested a 2-6x slower memory system under Symbian: 10M loop 181 vs 121 ms, 16 KB reads
106 vs 600 MB/s. The page tables were right (kernel data L2 `0x858b3157`: TEX 101, C 0, B 1 = WBWA, not
shared), no cache ways locked (`c9 lockdown` bits 3:0 = 0; cache type `0x1d992992`: 32 KB, 4-way, WB), the CPU
is ARM1136 r1p5 (`MIDR 0x4117b365`), interrupts off made no difference. The disassembly then showed the
benchmark (and all of LCD.DLL) compiled at `-O0`: udeb kernel-side code is unoptimised, and GCC 4.4 ignores
`#pragma GCC optimize`. Linux's loops at `-O0`: 133 ms, 146 MB/s, 95 MB/s, i.e. the memory system is fine.
So the profile now builds the kernel side **urel** (`profile.toml [kernel] variant`; `tools/totoro/build.sh
urel`, 42.1 MB hybrid). Owner: "clearly much better", menu animations visible. `udeb` stays available for
debugging.

**Where the frame rate stands (urel).** During use about 6-13 WSERV updates/s, the LCD push 3 % of the CPU,
the real DMA transfer 7.5 ms (every 32nd frame timed), the SD driver thread the largest CPU user (~19 %).
Open:
- black flashes (up to half the screen, a fraction of a second) while an image is dragged in the image viewer.
  Not missed areas: a full compare every 100 ms while the picture changes (now in) did not change them.
  Probably intermediate states (an area cleared to black before it is painted) that LCD.DLL's timer-driven
  checks catch; a real display driver pushes only when WSERV reports an update. Next: push on reports only.
- the SD driver's CPU time; pushing only the dirty part of the panel.

## SD card speed (2026-11-17)

After the urel switch the SD media driver (`medsd/totoro_medsd.cpp`, DFC queue priority 24, above most of
the UI) was the largest CPU user (~19 %): fully polled, one CMD17 per 512-byte block, 13 MHz. Statistics
line every 10 s (`totoro SD: ...`: reads, blocks, multi-block commands, time and us per block, writes, ROFS
cache hits/misses, bus clock). Changes, each switchable in the board config:

- **Multi-block reads** (`sd.multi`, default 1): runs of whole blocks as one CMD18 of up to 32 blocks
  (16 KB, auto CMD12). SD thread 19 % -> 10-12 %; the owner found apps opening faster.
- **High-speed mode** (`sd.hs`, default 1): CMD6 switch (function group 1 = 1), host HS bit, 50 MHz target
  = 26 MHz from the 52 MHz base (the SDHCI 2.0 divider is a power of two, so `sd.mhz` 25 gave 13 MHz);
  kept only if the MBR reads back with its signature. Little felt difference: each read command costs the
  card ~1.5 ms before data flows, and ROFS requests averaged 2.7 blocks.
- **ROFS read-ahead cache** (`sd.rofscache`, default 1): the read-only ROFS image in 16 KB chunks (one CMD18
  each), 16 chunks (256 KB) LRU. 66 % hits while Maps opened; the owner found boot and apps faster.

- **Interrupt-driven waits** (`sd.irq`, default 1): in the SD thread a wait spins up to 30 us, then enables
  the SDHCI signal for the awaited bits (IRQ 57, `EIntSdio3`, the first hardware interrupt besides the GPT)
  and sleeps on a fast semaphore; the ISR masks the signal and an IDFC wakes the thread; a 100 ms timer is
  the safety net, 1 s the timeout. First run: 1300 sleeps, 0 timer wakes, 96-102 us per block (was 152).

C: writes were one CMD24 each at ~1.2-1.7 ms per block.

- **Multi-block writes** (2026-11-21, `sd.mwrite`, default 1): runs of whole blocks go out as one CMD25 of
  up to 32 blocks (16 KB, auto CMD12, through the same 16 KB buffer as the reads); partial edges stay
  read-modify-write CMD24. `sd.preerase` (default 1) sends ACMD23 with the block count first so the card
  can pre-erase. On an error mid-transfer the driver sends CMD12 by hand and waits for DAT0 before failing
  the request. The allowlist and the per-medium bounds check are unchanged. The 30 s statistics line now
  counts multi-block write commands. `sd.mwrite=0` falls back to CMD24 if a card misbehaves.
- **Handset result (urel, SanDisk SD64G, 26 MHz high speed).** The owner copied the six `SYMBIAN.*` files
  (~168 MB) into a folder on E: with the file manager. One 30 s window: 126250 blocks written in 3922
  multi-block commands, **157 us/block** (was ~1.2-1.7 ms: 8-10x, ~3.2 MB/s), reads 62 us/block; the SD
  thread was 38 % of the CPU. All six copies matched their originals' md5 in CWM. C: after a normal session
  (settings, a 229 KB SQLite database rewritten): a read-only FAT16 walk found no cross-links, no
  size/chain mismatches and no lost clusters. Log: `docs/boot/logs/sd-mwrite-run2.log`.

## Synchronous screen updates: no more black flashes (2026-11-17)

Black flashes (boot animation, dialer digits, the Options menu, dragging an image) were half-drawn areas:
S60 clears an area to its background before painting it and reports it to the display driver (ctl 9) only
afterwards, and LCD.DLL's timer-driven reads caught the cleared state. Now the variant exports
`TotoroFbRegister` (46) / `TotoroFbUpdate` (47): LCD.DLL registers a push function and qembian's `d_display`
(patch `d_display-dirty-totoro.patch`) calls it from ctl 8/9, in WSERV's thread, which waits in the call:
LCD.DLL waits for a transfer in flight, composes exactly that box and starts the DMA, as a real display
driver copies the rect to its panel buffer during ctl 9 (`lcd.sync=0`: the old timer path). A `DMutex`
keeps the timer's and WSERV's pushes apart; the timer only compares the whole screen after 500 ms without
reported updates. Owner: no flashes, still fast, the Bounce game animates smoothly.

Unreported drawing: Bounce Touch reports its playfield (~14 updates/s) but draws its lower part without a
report, which stayed white. Now, while updates arrive, one update every 100 ms is widened to the whole
screen (WSERV waits, so still nothing half drawn; ~5 % CPU while animating). Owner: the lower part
follows, still visibly behind. The game also sends `ctl 44` with a 360x640 box (ignored; freeze/unfreeze
per the N95 notes) and rotation 3.

Fixed 2026-11-18 (found in QEMU by an agent): Bounce Touch asks for landscape, WSERV switches to mode 2
(640x360, rotation 0), and from then on every ctl 9 rect (the game's own, through scdv in its process, and
WSERV's) is in landscape frame buffer coordinates; the patch read them as portrait, so `{0,0,640x360}`
covered only the top 360 rows. `TotoroDirty` now maps the rect into portrait screen coordinates with the
inverse of LCD.DLL's own picture-to-screen turn for the current ORIENTATION. Owner: the screen updates in
sync. The full compare inside an update is back to every 500 ms (a safety net only).

Open (Bounce Touch): touch is turned 180 degrees in the game only (tap at (x, y) acts at the mirrored
point, scroll and drag reversed); the same in QEMU, so not our drivers. The game keeps its own orientation
("Current orientation: %d", object at global+0x3c0, vfunc +0x70) and imports no sensor library; likely the
landscape direction a real 5800 takes from its accelerometer. Next: the orientation sensor.
Note: qembian's QEMU now also shows the ALF alignment fault (KERN-EXEC 3 in the menu): it needs the
SCTLR.A fix too.

Diagnostics: running totals of synchronous pushes entered/left in the LCD line (a freeze with in > out
would be inside LCD.DLL; one unexplained freeze after opening the dialer at boot did not recur); routine
statistics every 30 s and the profiler's top 3 (the 8 KB log ring held only ~1 minute).

## Alignment faults: the menu's list view and the Applications folder (2026-11-17)

ALF (the UI toolkit server behind the menu) died whenever the menu was shown as a list, and the
Applications folder never opened: `Exc 1 ... FAR=442c6f4d FSR=00000001`, an alignment fault. The generic
bootstrap's `InitialMMUCR` sets SCTLR.A (bit 1) on every CPU, so with U (bit 22) every unaligned access
faults; the 5800's code (RVCT for ARM1136) can rely on unaligned access, which ARMv6 does in hardware with A
clear. QEMU never faulted. The variant now clears A at Init3 (`assp.cpp` CpuReport; board config
`cpu.align=1` keeps it): the owner's menu opens in list view and the Applications folder opens.

## Accelerometer and rotation (2026-11-18)

Goal: S60's orientation (auto-rotation; Bounce Touch's 180-degree touch flip is probably its landscape
direction without sensor data).

- **Chip**: Bosch BMA222 at I2C address 0x08 on a bit-banged bus (Linux board-totoro.c: i2c-gpio, SDA
  GPIO 15, SCL GPIO 7). From CWM (`kexec_stub i2cdump 4 8 10`, read-only): id 0x03, live data.
- **Reader** (`specific/totoro_accel.cpp`, read-only, never writes the chip): open-drain bit-banging on the
  GPIO block (IOTR 2 bits per pin, GPOR, GPIPS at 0x18), ~250 kHz, one combined read of registers
  0x00..0x07. Export `TotoroAccelRead` (48): mg, offsets removed, phone axes +x right, +y top, +z out of
  the screen, the reaction to gravity (face up = +1000 z).
- **Axes and offsets** from a tilt test recorded in scratch RAM (`accel.trace=1`: a sample every 2 s at
  0x28005800, survives the reset): chip +X = the phone's left, +Y = its top, +Z = into the screen; raw
  offsets x -2, y -32, z -3 counts (64 per g): without them portrait upright reads only 0.5 g, with them
  every pose is 1 g within 2 %; a best fit over all poses gives (-3, -33, -3). Samsung's own calibration
  is in EFS (never touched).
- **5800 driver**: qembian had no stand-in for the 5800's `accelerometerldd.ldd`/`accelerometerpdd.pdd`
  (Symbian^3's `accelerometer.ldd` speaks another protocol). An agent added one (qembian
  `src/standins/accelerometer/accelerometerldd.cpp`, `accpdd_s60v5.cpp`, `_shared/accvector.h`,
  `docs/devices/nokia-5800-rm356/accelerometer.md`; not in our patches: new qembian files): `accssy.dll`
  opens channel "accelerometer" v1.0.1816; samples go out on P&S category 0x20000581 key 0 as int8 x/y/z
  (LIS302DL counts, ~18 mg). The stand-in reads qembian's syborg-sensor registers (ID 0xc51d0030, X/Y/Z mg,
  SEQ); on totoro `ReadReg(KHwBaseSensor)` goes to `TotoroSensorRead` (49), served from the BMA222 (a read
  at most every 20 ms). Its .mmp needed `library PlatformLib` (edited in qembian directly).
- **Why nothing rotated** (found in QEMU by an agent): orientationssy.dll's angle function (0x822b3b60)
  drops every sample with an axis exactly 0, and the stand-in's int8 counts (~18 mg) were 0 for clean or
  small axes. qembian's `accs60v5.h` `Acc5Count` now never returns 0 (+-1, about 1 degree; regression test in
  qembian tests/accelerometer_s60v5_test.c). The chain after it: SensorSourcePlugIn -> DisplayUp /
  DisplayRightUp, `autorotateui_rotate.rul` -> `RAknUiServer::RotateScreen` -> screen mode 2 (640x360).
  The 5800's rules use only DisplayRightUp (the phone's top turned left); the idle screen stays portrait.
- **Landscape was upside down** on the phone and 180 degrees off from touch: d_display turned the
  landscape picture by `3 - rotation` (270 degrees, the N95's sense), which put its top on the phone's left
  edge, while the touch mapping (exyin.rotate=270: native = (screen y, 359 - screen x)) matches a 90-degree
  turn. Our d_display patch now uses `(rotation + 1) & 3` under `__TOTORO__` (`FbOrientation`, also for the
  update rects). Owner: landscape upright with the top turned left, back to portrait when upright, Bounce
  Touch starts in landscape and its touch matches (the earlier "180-degree touch flip" was this).
- Open: the stream stopped after ~2 minutes in QEMU (autorotateui deactivates when the light goes off).

## The "dialer freeze" was the keyguard (2026-11-18)

Twice the phone seemed to freeze when the dialer was opened a minute or two after boot (screen not
changing, keys dead, black frame buffer, CPU idle; LCD.DLL's push counters matched, so not the display
path). Found in QEMU by agents (qembian docs/devices/nokia-5800-rm356/dialer-freeze.md): S60 turns the
keyguard on by itself ~100-130 s after boot (and the state survives a reboot); while locked, taps and the
dialer are ignored, and the 5800 unlocks only with its lock switch, EStdKeyDeviceF (0xB3; switch.dll
gpio 0x28 -> 0xB3), which nothing on our phone sent. Now a **short press of the power key** (released
within 0.8 s) is the lock switch (EINPUT `PollPower`); held longer it is the 5800's power key
(EStdKeyDevice2: profile menu, switch off) from 0.8 s until the release. Owner (4-minute run): short
press unlocks and locks, the dialer opens, holding opens the profile menu. qembian's 5800 keymap got the
same correction (its "lock" key had been EStdKeyDevice7, the camera key).

Found on the way, fixed in qembian's reply table (picked up by the phone build): Autolock verifies the
security code 12345 (PN_SECURITY 08 07) and changes it (08 04) ~40 s after every boot; both were
unanswered and Autolock was killed with -33 after 2 x 30 s. Now `reply 08 07 08 00 00` and
`reply 08 04 05 00 00` (nokiatsy's dispatch at 0x8099403c). The repeating READ_IMSI (09 1D) requests
come from RightsServer (DRM), answered "not available"; harmless.

## Sound, part A (2026-11-16 → 2026-11-19, solved): a test tone through the Galaxy Y loudspeaker

Background: the 5800's own audio (RAPIDO DSP shared memory) is unsolved in qembian too, so full sound
needs (A) a Galaxy Y PCM output and (B) PCM out of the 5800's audio engine. This is A.

Path (Linux `drivers/staging/bcm21553/.../alsa_athena`, AP only, no DSP/modem): AUDVOC poly-ringer FIFO
(phys `0x30800604`, 128 stereo frames) → mixer DAC1 → loudspeaker DAC (SYSCFG ANACR0) → MAX8986 audio
amplifier (I2C1 slave 0x4D; the 0x08 slave with the regulators is only ever read).
`specific/totoro_audio.cpp` (board config `audio.test=1`, E1 ROM, 30 s after boot) plays two 1 kHz beeps.

Captured from Android 4.4.4 (CyanogenMod-based, root adb, Samsung USB driver needed on Windows) while a
ringtone played, with new peek-tool commands (`peekh`, `i2cdump`, `coefdump`, `poke`/`pokeh`, `audtone`):
`docs/boot/logs/audio-capture-*.txt`. Findings:

- In Android's working state, CPU feeding works: `audtone` (DMA off, CPU writes into the FIFO) was
  heard. Mixer biquads at 0, and CWM's values of ANACR5/6/8 and IOCR0, do not silence it.
- Android's state copied into the test: ANACR0 `0x240020D4`, ANACR1 `0xC0000180`, ANACR3 `0x12400`,
  CLKPWR `0x140` bits 0/5 clear, mixer DAC1 ← PL|PR, mixer gains `0x1FC6`, slope gains `0x81FF`,
  identity PR IIR / PR EQ tables (25 words, `[0,0,0,0,unity]`×5), amplifier `08=0x90`, `05=0x21`.
- **MPM DGA reset**: turning the poly path off (PLYEN 0) with the other paths off resets the MPM ALGC
  table; DGA 0 then reads `0x1FFF` = Linux's `AUDDRV_MUTE_MPMDGA1`. The test now writes the DGAs after
  enabling the path. With that, the owner heard a power on/off buzz from the speaker, still no tone.
- Full CWM-vs-Android dumps (SYSCFG, CLKPWR, TL3R, PMU) differ elsewhere only in clocks/monitors/pin
  drive, none audio.

Bisecting from CWM (2026-11-16, evening): CWM's kernel has the Broadcom ALSA driver, so the test's steps run
by hand there (`tools/totoro/audio/cwm-audtest.sh`, peek-tool commands `i2cset`, `alsatone`, `memdump`,
`biquadload`), with no Symbian reboot per try. Results (heard = the owner listening):

- The test's sequence in CWM: silent, same as under Symbian. The `0x1FFF` DGA readback was a latch artifact:
  re-read with `coefdump`, the MPM table is 0, as in Android.
- `alsatone` (S16 stereo 48 kHz through `/dev/snd/pcmC0D0p`): **heard**. CWM's driver plays without the modem.
  Its state while playing (`rom/out/audio-capture/cwm-alsa-playing-full.txt`) differs from the test's only in
  AUDVOC slope gains, DMA mode and the **mixer biquads** (`BIQUAD_CFG`, coefficients loaded: `0xF9A` = 240).
- On top of the driver's state, CPU-fed `audtone` with only the analog side powered up: **heard**. Then
  `BIQUAD_CFG` = 0 for the 4 mixers (what the test does): **silent**. So the test's "0 biquads" is the
  silencer.
- The driver's values come from the sysparm `audio_parm` (CP RAM, index at `0x80094168`, table at
  `0x80061688`, 8 apps x 9 modes x 1632 bytes, `MPMbiquad_cfg` at +0x52, `AUDVOC_MIXER_IIR[60]` (u32, 22-bit)
  at +0x474; the kernel's copy matches). Every mode: config `0x0881` (8 biquads, output from stage 8, clip 1;
  bit 0 reads back as 0). 12 sections of `[0,0,0,0,0x100000]` (identity), except loudspeaker mode 4 which has
  two real sections (7, 8). Saved as `rom/out/audio-capture/bq-mode4.bin`.
- **Solved (2026-11-19):** Comparing `cwm-audtest.sh` against Linux's `AUDDRV_EnableHWOutput(AUDDRV_RINGTONE_OUTPUT)` (`csl_aud_drv_hw.c`) and the live ALSA capture (`cwm-alsa-playing-full.txt`) revealed two bugs:
  1. **Order vs `PLYEN`:** `cwm-audtest.sh` loaded `BIQUAD_CFG` (`0xFF6`) and the MPM biquad coefficients (`0xF9A/0xF9C/0xF9E`) while `PLYEN == 0` and then cleared `0x30800F60 = 0`, resetting the MPM block (`0xF9A` read back `0x0000` instead of `0x00F0`, `0xFF6` read back `0x9150` instead of `0xC880`). Linux explicitly enables `PLYEN = 1` **first**, then runs `client_SetMusicMode()` (PR IIR, `BIQUAD_CFG`, MPM biquads, mixer gains, MPM DGAs), and only then powers up the analog DAC (`auddrv_powerOnSpkr()`).
  2. **`PCOMPMOD` (IIR vs FIR):** `cwm-audtest.sh` wrote `0x30800F60 = 0x1401` (bit 2 = 0 = FIR mode, whose coefficients are never loaded on a fresh boot) instead of `0x1405` (bit 2 = 1 = IIR mode, matching Linux's `chal_audiopopath_SelectFilter(CHAL_AUDIO_IIR)` and ALSA's `0x5405`).
- **Verified on the handset (owner listening):**
  - Fresh CWM boot (`tools/totoro/audio/cwm-audtest.sh`, without ever running `alsatone`), both with `bq-mode4.bin` and with **pure identity mixer biquads** (`[0, 0, 0, 0, 0x00100000]` × 48, zero sysparm data): clean 1 kHz tone **heard** (`0x30800F9A = 0x00F0`, `0x30800FF6 = 0xC880`, 0 underflows).
  - Native Symbian (`baseport/totoro/specific/totoro_audio.cpp`, pure identity PR IIR / PR EQ / MPM biquads, no external blobs) on the Nokia 5800 S60 hybrid ROM (`audio.test=1`, 10 s after boot): two 0.8 s 1 kHz beeps **heard** directly from the Symbian kernel.
- Careful: PMU register 0x01 is INT1 (cleared by reading); keep it out of dumps. Next: **Sound, part B** (below).

## Sound, part B (2026-11-19): the 5800's own sound through the loudspeaker

Working on the phone (owner listening): game sound (Bounce), the dialler's key tones, the side volume keys.
Ringtones too (below). Not yet: the on-screen volume bar, the vibra motor.

- **Engine** (`baseport/totoro/specific/totoro_audio.cpp`): qembian's syborg-snd registers served natively
  (`TotoroSndRead/Write`, reached by `aamdaifdriver.ldd` through `qembian-patches/sybsnd-totoro.patch`; the
  shared ring is uncached, `aamdaif-totoro.patch`). The 1 ms tick ISR (`TotoroAudioTick`) mixes the running
  rings and the tone generator into the 128-frame AUDVOC FIFO; a DFC on DfcQue0 powers the part A path up on
  demand and down after ~2 s of silence. Ring pacing (F3 0x34/0x35) through the fake modem's snd hooks.
- **Ring format**: the profile's `audio.streams = "48000/2/24/240,..."` (the N8's measured format) is right
  for the 5800 too: Bounce plays cleanly. Its ring is 16 x 1920 bytes (positions wrap at 30720).
- **Dialler tones are not PCM**: the 5800 dialler sends PN_AUDIO_ROUTE `77 01` per key with the digit in a
  `11 01 0f 04 <digit>` block ('2' for key 2) and lets the modem's DSP play the DTMF. qembian's modem core
  now plays the DTMF pair through `snd_beep` (second frequency in bits 31..16; `audio.dtmf = "MS/GAIN"`,
  default 120 ms / 64), on the phone and in QEMU (`qembian-patches/modem-dtmf.patch`, with a regression
  test in qembian's `tests/modem_unit_test.py`, class `DialerDtmf`).
- **Kernel fault found on the way**: the first DTMF tone queued the engine's DFC (`TDfc::Add`) from inside the
  modem call, which runs on its private stack with interrupts off; the next tick IRQ faulted in
  `IrqDispatch` with the IRQ-mode sp at 0xc9105f90 (normally 0xc003xxxx) and r4-r11 overwritten. Now every
  caller only raises a flag and the tick ISR queues the DFC. No fault since (3 runs with tones and Bounce).
- **Volume**: the 5800 does not scale samples, so the side keys also step the engine's own gain
  (`TotoroSndVolumeStep`, ordinal 52, called by EINPUT): 11 levels about 3 dB apart, top -6 dB (unity was
  loud and distorted through the amplifier), lowest -33 dB. Bounce stops its stream at its own lowest volume.
  The ctl 10 reading here was wrong, and the gain drifted from the app's volume bar: see "Volume follows the
  app's bar" below.
- **Ringtones** (fixed, owner heard them 2026-11-19): AAC is decoded on the ARM (`MmfAacDec.dll` /
  `MmfAacCodec.dll`, ECom "AAC -> PCM16") and plays through the same ring. The preview hung because,
  with "Vibrating alert" on, it first asks the modem to start the vibra (SAServer, ch 35, PN_ACCESSORY
  `1C 67`, `67 40 00 03`; touch feedback sends `67 80 0a 0b 00 00 0f`) and waits for the answer. qembian's
  5800 reply table now has `reply 1C 67 68 00 00` (`qembian-patches/vibra-reply-5800.patch`; reply body
  inferred). Found in QEMU: without the reply no stream, with it the preview's ring writes start at once.
  The phone does not vibrate (the Galaxy Y motor is not driven).
- Logging: the F3 0x34/0x35 pacing lines (~100 a second while anything plays) are no longer logged on
  totoro (`iscpeer-quietlog-totoro.patch`); they flushed the 8 KB ring within a second.
- The first menu open after boot builds its cache ("precache loop" up to 275) with the CPU fully busy
  for a while: the menu shows title and softkeys only until it finishes. Not a hang.

## Longer sessions & cold boot (2026-11-19)

1. **Unlimited sessions (`totoro.run_s=0`) and hardware reboot chord.**
   - `specific/assp.cpp` / `specific/interrupts.cpp`: `totoro.run_s=0` now sets `RunTicks = 0`, keeping WDT2 kicked indefinitely (real kernel hangs still reset into CWM, default remains 120 s if omitted). `profile.toml` now defaults to `totoro.run_s=0`.
   - Verified on the handset: ran cleanly for **9 minutes 10 seconds** (`562,546` ticks, 85–94 % idle, zero crashes).
   - `input/totoro_input.cpp`: holding **`VolUp + VolDown + Home` for ~1.5 s** triggers `Kern::Restart(0)` for an immediate clean soft reset back into CWM with scratch RAM intact.
   - **Switch off (solved 2026-11-19, below).** Power → *Switch off!* used to stop on the Nokia shutdown screen.

## Switch off: the connection monitor blocked from boot (2026-11-19, solved)

*Switch off!* now powers the handset off (owner, 2026-11-19). Before, the phone sat on the Nokia shutdown
screen for minutes, 92 % idle, no modem traffic, `MTC_POWER_OFF_REQ` never sent.

- **Cause.** The connection monitor server (`CONNMONEXE.EXE`) was stuck **from boot**: at start-up
  `CONNMON.DLL+0x4280` calls `RMobilePhone::GetNetworkRegistrationStatus` (`etelmm.dll` ord 557, ETel IPC
  `0x4e47+15` = 20054) and waits with `User::WaitForRequest`. The TSY turns it into `PN_NETWORK` (0x0A)
  `NET_MODEM_REG_STATUS_GET_REQ` (00), which qembian's fake modem answered in C only with `sim.present`; the
  5800 profile has no SIM, so it was never answered. Every later request to the server only queued, and at
  Switch off SysAp's (function 15) waited on it forever, before ever handing over to Starter.
- **Why QEMU did not show it.** The same request is unanswered in QEMU, but there the connection monitor had
  finished its start-up first; the QEMU 5800 shutdown completes (trace boot: SysAp → StarterServer, system
  state 117, `MTC_POWER_OFF_REQ` 8.6 s later, QEMU off). A timing difference, so the handset is the reference.
- **Fix.** `tools/totoro/qembian-patches/switch-off-replies.patch` (shared BB5 reply table):
  `reply 0A 00 01 00 01 00 04 06 00` (OK, NOSERV_NOSIM, the same answer as the existing `C8 00`), and
  `reply 02 06 07 …` for the SMS PP-routing release that shutdown also sends unanswered (harmless, but it was
  the first suspect). The C handlers still run first when a SIM is configured. Regression tests:
  qembian `tests/isi_replies_test.py` (`NetRegStatusNoSim`, `SwitchOffSmsRouting`). The reply table is
  compiled into the variant (`gen_modem.py` → `modem_replies.inc`): a table change needs `tools/totoro/build.sh`
  and a full `hybrid.py`, not `--no-standins`.
- **Logs.** `docs/boot/logs/switchoff-run{1..5}*.log`, `idle-run{6,7,8}*.log`.

### Hang dump on the reboot chord

`input/totoro_input.cpp`: the reboot chord (`VolUp + VolDown + Home`, ~1.5 s) first prints who waits on whom
into the log ring, then restarts into CWM. Read it with `kexec_stub log` (lines `HD`, most decisive last):

| Line | Meaning |
|---|---|
| `HD A client>server fN` | accepted async request of SysAp / sysstart / akncapserver (8 at most; mostly idle notifications) |
| `HD W thread obj stN` | thread waiting on a semaphore / mutex / condition variable (`DThread::iMState`) |
| `HD Q client>server fN` | delivered but never received: **the server's thread is stuck** |
| `HD O server thread mM nN` | that stuck server's thread (`n2` = waiting on its request semaphore) and below it every request its process has outstanding (`Q`/`A`, 8 per session) |
| `HD P pc=… lr=… sp=…` / `HD P sp+OFF rom ADDR` | its saved user registers and the code addresses on its user stack; XIP ROM addresses are raw: name them with qembian `tools/syb_sym.py addr ADDR` and disassemble with `ARM_OBJDUMP=/usr/bin/arm-none-eabi-objdump tools/xipdis.py core-flat.img core.json MODULE.DLL` |
| `HD S client>server fN` | synchronous call accepted, not completed: the client is blocked on it |
| `BT R …` | after the dump: the Bluetooth probe's result again (`totoro_bt.cpp`, `bt.enable=1`): outcome and stage, HCI/LMP versions, BD_ADDR, the chip's name |
| `WF R …` | Wi-Fi (`totoro_wifi.cpp`): bring-up stages, frames and ioctls, then `wlanldd`'s counters, scan log, connect/keys/EAPOL/data, firmware events |
| `EV R` / `EV E` | kernel event recorder (`totoro_evtrace.cpp`, `ev.enable=1` by default): WLAN DLLs mapped (`C`/`D`), every LDD/PDD load (`L`/`P`), thread exits (`X`: WLAN processes and the first abnormal ones elsewhere); `EV E` = faults with pc, fault address and registers |
| `MD F` / `MD P` / `MD R` | fake modem: the first 48 distinct requests since boot, the product-profile reads and reply, the last 32 requests |

It found this hang in three runs without a debugger. Caveat: it waits on the kernel's container mutexes; if a
hang ever holds one, the chord does not restart (battery pull, log lost).

2. **SD self-loading `boot_stub.bin` (`STAGE_SD_BOOT = 0x21`).**
   - `assp-bcm21553/src/sd.c`: added read-only multi-block `CMD18` (auto-CMD12, up to 128 sectors/burst), `CMD6` 26 MHz high-speed switch (with MBR verification & default-speed fallback), and a read-only FAT32 cluster-chain root file lookup & streaming reader (`bcm_fat_find_root_file` / `bcm_fat_read_file`), mirrored and tested in `s5360/sd.py` & `tests/test_sd.py` (strictly read-only enforced).
   - `assp-bcm21553/src/boot_stub.c`: fast CPU setup (MMU + vectors + IRQ tick + caches in < 5 ms), then streams `SYMBIAN.IMG` from FAT32 p1 directly into `0x81800000` and optional `SYMBIAN.CFG` into `0x28006000` with a centered LCDC progress bar (`bcm_lcdc_fill_rect`), jumping to EKA2 via `bcm_chain_jump`. `kexec_stub chain` remains supported unchanged; falls back to diagnostic bars + recovery reset if `SYMBIAN.IMG` is absent.

3. **Cold-boot hardware initialization (removing Linux assumptions).**
   - Audited `~/linux-ref-kernel` (`board-totoro.c`, `i2c-bcm1161.c`, `max8986-regulator.c`, `bcm_keypad.c`, `silabs_f760_totoro.c`) against live CWM register dumps and added cold-boot init (read-first for PMU rails so kexec runs leave already-powered regulators untouched):
     - `assp-bcm21553/src/bcm21553.c` & `sd.c`: `IOCR3.TWIF_ENB` + `CLKPWR.HSBSC` + `I2C1` init, `SYSCFG_SDHC3` pinmux/pull-ups/6 mA drive, MAX8986 `DLDO1` (`sd_a_vdd`, 3.0 V) enable if off.
     - `baseport/totoro/medsd/totoro_medsd.cpp`: `SYSCFG_SDHC3` pinmux/pull-ups/6 mA drive.
     - `baseport/totoro/input/totoro_input.cpp`: `I2C1` cold init, MAX8986 `ALDO9` (`touch_vcc`, 2.9 V) enable if off, GPIO 30 pull-disable (`GPIPEN0`), keypad matrix `IOCR1`/`KPIOR`/`KPCR`/`KPICR` cold init.
     - `baseport/totoro/specific/totoro_accel.cpp`: `IOCR3` (`I2C3_EN = 0`) + `IOCR7` (`RFGPIO5_GPIO7_MUX`) pinmux for BMA222 GPIO 7/15.

4. **Hands-free cold boot via dual-boot `mtd6` (`tools/totoro/mkdualboot.py`).**
   - Built `rom/out/boot-dual-totoro.img` (`4,554,752` bytes, 688 KB free in 5 MiB `mtd6`, tested in `tests/test_dualboot.py`): preserves stock `mtd6.img`'s Linux kernel byte-for-byte, exact LZMA ramdisk header (`5d00008000ffffffffffffffff`), and all 293 original entries (`recovery.rc`, `/sbin/recovery`, charger mode) untouched; adds `/sbin/kexec_stub`, `/sbin/boot_stub.bin`, `/sbin/symbian_boot.sh`, and `start symbian_boot` under `init.gt-s5360board.rc`'s `on fs`.
   - Normal power-on with `SYMBIAN.IMG` on SD p1 (and no `NOSYMBIAN` flag file) auto-kexecs `/sbin/boot_stub.bin` (or `/BOOTSTUB.BIN` from SD if present) → Symbian. `VolUp + Home + Power` (`BOOT_MODE=4`) enters CWM Recovery + ADB; removing `SYMBIAN.IMG` or creating `NOSYMBIAN` boots Android normally.
   - Flashed to `mtd6` via `/sbin/flash_image boot`, read-back MD5 `ee9d7bd9de154172893abf4c81fc378b` matched byte-for-byte; verified both CWM (`adb reboot recovery`) and hands-free normal boot straight into Symbian S60 5th Edition on the handset!
   - `mkdualboot.py --bare-metal` is also ready whenever we want to test a ~20 KB zero-Linux `boot.img` on `mtd6`.


## Daily-driver hardware polish (2026-11-19 -> 2026-11-21): backlight/sleep, RTC, vibra, battery/charging, stereo headset

All five verified live on the Galaxy Y handset (owner testing):

1. **Backlight & display sleep (`totoro_backlight.cpp`, `syborg_fb.cpp`, `lightldd-totoro.patch`).**
   - AAT1401 single-wire (S2C) backlight on **GPIO 17** (`board-totoro.c` + `aat1401_bl.c`): 0% drives GPIO 17 low for >= 3 ms (off); 1..100% maps to `tune_level` 2..26 (`pulse = 33 - tune_level` = 7..31 pulses, 80 us low reset, 2 us/2 us pulses with IRQs masked, 500 us latch), serialized on `DfcQue0` (`TotoroBacklightSet` / `TotoroBacklightDisplay`, ordinals 53–54; `bl.enable=0` disables).
   - `lightldd-totoro.patch` hooks `LightDrv` requests `0x8` (set/on: `aArgs[1][0]` = intensity 0..100) and `0x9` (fade/off: `aArgs[1][4]` = intensity 0..100) for target `0x0d` (primary display), verified from `LightLdd.Ldd` disassembly.
   - `syborg_fb.cpp` now honors `DisplayOff()` / `DisplayOn()` (`lcd.sleep=1` default): pauses/resumes refresh DMA, sends DCS `0x28` (Display OFF) / `0x29` (Display ON), and gates the backlight. Verified: brightness slider, dim/sleep on Power lock, and wake all work cleanly.

2. **Shared atomic I2C1 + Real RTC (`totoro_pmu.cpp`, `assp.cpp`, `totoro_input.cpp`).**
   - Exported atomic `TotoroI2c1Read` / `TotoroI2c1Write` (ordinals 55–56) shared across PMU `0x08`, audio `0x4D`, and RTC `0x68` (`totoro_input.cpp` delegates `PmuRead`/`PmuWrite` to it).
   - **MAX8986 RTC** (I2C1 `0x68`, binary regs `0x10..0x16` + `UPDATE1 0x04 |= 0x01`, `rtc-max8986.c`), wired into `Syborg::SystemTimeInSecondsFrom2000` / `SetSystemTimeInSecondsFrom2000` (`rtc.enable=0` disables). Verified live: date and clock boot directly to real hardware time.

3. **Vibration motor (`totoro_pmu.cpp`, `totoro_modem.cpp`).**
   - **MAX8986 `AUXLDO1`** (`vib_vcc`, `AX1LDOCTRL 0xA8 = 0x15` 3.3 V, `AX1OPMODCTRL 0xA6`: `0x22` ON / `0xAA` OFF, `bcom_vibrator.c`), serialized on `DfcQue0` with an `NTimer` auto-off safety cap (`vibra.enable=0` disables).
   - Driven by sniffing `PN_ACCESSORY 0x1C 0x67` in `TotoroModemWrite`: `0x80` tactile taps -> 35 ms pulse; `0x40` continuous/lock/ringtone (`b[12] == 0x03` start, `0x04` stop; ringtone sends `67 40 00 03`) -> ON/OFF with 5 s cap. Verified live on touch taps and ringtone previews.

4. **Real battery & live charging (`totoro_pmu.cpp`, `totoro_modem.cpp`).**
   - Battery voltage read from **BCM21553 AUXADC ch 3** (`0x08830020`, same mapped page as GPT `0x08830100`, `CLKPWR + 0x140` bit 4 cleared, 10 ms conversion wait because `ready` bit 15 stays set from the prior conversion; `0x2BF` = 3400 mV .. `0x364` = 4200 mV, 20 mV hysteresis across 7 Nokia bars).
   - Charger presence read from **MAX8986 `ENV1` (`0x4C`)** bit 1 (`CGPD`, matching `max8986-power.c`: `0x8a` plugged in vs `0x08` unplugged).
   - Updates `PN_EM` canned replies (`17 0A -> 17 0B` sb `0x16` bars / sb `0x15` battery state; `17 08 -> 17 09` sb `0x13` charger state) and pushes live unsolicited **`0x17 0x21` (`EM_IND`)** indications (16-bit flags `0x000C` at `[10..11]`, 3 sub-blocks at offset 16, verified from `SAEmService.DLL 0x809779de`) every 5 s on change (`batt.enable=0` disables). Verified live: real bars and live charging animation on USB plug/unplug.

5. **3.5 mm stereo headset detection & automatic live routing (`totoro_audio.cpp`).**
   - Delegated MAX8986 audio amp (`0x4D`) I2C1 access to shared atomic `TotoroI2c1Read`/`TotoroI2c1Write`.
   - Polls `HEADSET_DET_GPIO` (**GPIO 33**, active-low in `GPIPS1` = `KHwBaseGpio + 0x1C` bit 1) every ~256 ms with 2-sample debounce in `TotoroAudioTick`, triggering a live route switch on `DfcQue0` (`audio.headset=0` disables).
   - **Headset path** (verified against `csl_aud_drv_hw.c`, `chal_audiomixer.c`, `chal_audiospeaker.c`, `max8986-audio.c`, `board-totoro.c`): routes AUDVOC Mixer **DAC3 (L) <- PL** (`0x8004`) and **DAC4 (R) <- PR** (`0xC008`) via two-step `SetMixerInput()` (`PATHSEL` then `PATHSEL | INPUT_TO_MIX`), powers up **`SYSCFG_ANACR10`** (`+0xA8` = `0x00000000`, clearing all 6 `SPKRB` power-down bits) while keeping **`SYSCFG_ANACR0.PWRDND2C`** (bit 0) = `0` (`0x240020FE`, shared D2C), and enables MAX8986 `0x4D` stereo headphones (`0x01=0x48` `HPL<-INB1 / HPR<-INB2`, `0x00=0x92`, `0x03=0xC0|0x16`, `0x04=0x16`, `0x08=0x86`). Unplugging switches cleanly back to DAC1 + `ANACR0` + loudspeaker (`0x08=0x90`, `ANACR10=0x3F`). Verified live during gameplay (Bounce): seamless stereo headset audio and live hot-plug switching.


## Volume follows the app's bar (2026-11-21)

Owner: the Music player's volume bar appears, but the loudness drifted from it and fast presses did not
show. Cause: two levels moved on the same keys. The app keeps its own (the bar); the variant stepped its
gain on every key press, including presses the app ignores (home screen, bar at an end) and not at all
for the app's auto-repeat.

Where the 5800's volume goes, found on the handset (logs `docs/boot/logs/volume-runs.log`):
- **Not in the samples** (owner listening, with the variant's key steps off: `audio.volkeys=0`, peak meter
  `audio.peak=1`).
- **Not in any message on this port.** During playback a volume step sends no ISI at all (no F3 to the DSP,
  no 0x0B to the audio manager); the 0x0B 0x14 "set parameters" at stream start are byte-identical with
  the bar at its lowest and near the top. A diff of the 1 MB DSP window at each step showed only the PCM
  ring changing.
- **ctl 10 is a play-position query, not volume.** `AAMdaifApi` ord 5 (0x8092e546) looks up a DSP
  parameter address by id in the ctl 2 table ({u16 count @4, 8-byte entries: id @+10, address @+12}); for
  id 2 it first calls ord 3 = ctl 10. `eapdsp` caches the address per stream type (id 2 for type 0, 3 for
  types 1/2; its ord 2 returns it), and `saaudioserver` subtracts eapdsp's bytes-written counter from it:
  a position. The audio server asks once after each step the app accepts (the app redraws).
- The audio-manager messages all come from `Lac.DLL` through `Aamm` ord 5 (0x0B 0x14 set, parameter blocks
  added with ord 4/6) and ord 3 (0x0B 0x19 get). Lac's parameter 0x0C on device 4/5 is picked from a
  per-stream-type table (`0x80927724`): an acoustic mode, not the level. Aamm takes values only from
  0x0B 0x16 / 0x67 indications (0x1A is just "done"), which the fake modem never sends: the likely reason
  the level never leaves the server. Open; tracing it needs QEMU with sydb's agent (S60 3rd FP1 SDK).

Fix (owner: "stays in sync"): **`audio.volkeys=2`** (new default). A key press only arms a step (EINPUT
calls `TotoroSndVolumeStep(+1/-1)` on down, `(0)` on up); `aamdaifdriver`'s ctl 10 calls
`TotoroSndVolumeConfirm` (ordinal 57, `qembian-patches/aamdaif-volconfirm-totoro.patch`), which applies
one armed step. Armed presses expire 1.5 s after the release; while a key is held every confirmation
steps (the app's auto-repeat). Presses the app ignores get no confirmation and no step; the ctl 10 calls at
stream start and stop find nothing armed. `audio.volkeys=1` is the old one-step-per-press, `0` leaves the
gain alone. A constant offset between the two levels can remain from boot (the gain starts at 10/10) and
goes away at either end of the bar.

Also found: the 5800 sends F3 0x51 (Aamm: parameter blocks {u32 @10, u16 count @14, blocks {u16 id,
u16 len, data}}; at each stream start one block, id 0x72 = 1), which nothing answered, so the request
stayed pending. Aamm's 0x52 handler (0x807fe02c) completes it by [8] when u16 @10 == 0:
`reply F3 51 52 00 00` for the 5800 (`qembian-patches/rapido-param-reply-5800.patch`). Music plays as before.

## Filtered downscale (2026-11-21): `lcd.filter=1`, off by default

Owner: performance first, so the default stays nearest-pixel; the filter is opt-in (`;lcd.filter=1` in
SYMBIAN.CFG). It reads every screen row (about 3x nearest's reads; frame buffer reads are bandwidth-bound,
~14 ms for a whole 360x640 frame), which matters in full-screen motion (kinetic scrolling, games). Not yet
measured on the handset. Cheaper variants if wanted later: columns-only (even rows, about half the data),
rows-only (two of three columns), UHADD8 for the averages, or filtering only while the screen is still.

The stretched 360x640 screen reached the panel by nearest pixel: rows 0,2,4.. and columns 0 and 2 of every
3. One-pixel strokes of small text on a dropped row or column vanished (the bar of the "e" in the menu's
"Calendar", the stem of an "l"), and thin lines flickered while scrolling. LCD.DLL now composes the panel
from 3x2 screen blocks (`baseport/totoro/fb/lcd_filter.h`): columns blended 5/8 + 3/8 (three chained SWAR
averages, no multiplies; within a level of the area-correct 2/3 + 1/3), then the two rows averaged; every
average rounds down per byte, as ARMv6 UHADD8 would. `ComposeFiltered` (syborg_fb.cpp) grows WSERV's dirty
box to whole blocks and walks it with one base address and two strides per rotation (a screen step is a
constant frame buffer step), along the picture's memory rows. It reads every screen row (nearest read half).

Comparison (QEMU screens, the same integer arithmetic on the host): `rom/out/lcd-filter/*-compare.png`
(nearest | 2/3+1/3 | 5/8+3/8) and `*-zoom.png` (4x). Small text keeps every stroke; bold text is slightly
softer; the two blends look the same. Tests: `tests/test_lcd_filter.py` (the header on the host, all four
rotations against a Python reference, thin lines on dropped rows/columns).

Measuring the cost: the 30 s `totoro LCD:` line's "read" time per check, filter on/off while scrolling a
list. Only for the stretched 360x640 screen (`lcd.stretch=1`); the boot log names the mode in use.

## Native 240x320 (2026-11-21): works, but opt-in (`hybrid.py --native`); the default stays stretched

Goal (owner): keep the aspect ratio without the black side bars. A 9:16 picture cannot fill the 3:4 panel
without stretching, bars or cropping, so the 5800 user side can draw a 240x320 (portrait) / 320x240
(landscape) screen itself, which LCD.DLL shows 1:1.

**Outcome.** On the handset the menu and icons were right; the dialler needed the overrides below. But apps
that hardcode 360x640 cannot follow: Bounce Touch draws straight into display memory (HAL frame buffer
address, its own scdv draw device) with its camera, HUD and touch logic fixed at 640x360, and showed only its
top-left quarter. Per-app screen modes (S60's compatibility-mode mechanism, in reverse) would need a list of
such apps, and nothing tells them apart in general. Owner: no app-specific solutions, keep the screen
stretched. So the default build is the 360x640 stretch again (`profile.toml`), and everything here is kept
behind `tools/totoro/hybrid.py --native` (`totoro-5800/native-240x320.toml` + `qvgafill.py`). LCD.DLL and
EINPUT handle both (the 1:1 maps only for a 240x320 screen).

**Dialler** (traced in QEMU with gdb on AknLayout2scalable.dll's decoder: API id at 0x810b7172, finished
window/text lines at 0x810b7154 / 0x810b762a). It uses the Qvga pack's own lines, never borrowed ones, and
those were sized for something else at the dialler's varieties: Apps 2935 (key cell) 76x14 px with a 224-px
number pane (2980), so the keypad rows sat on top of each other; Apps 4249 (key digit) 3 px with a 3-px font,
a dot. `qvgafill.py` OVERRIDE takes Apps 2927..2986 and 4245..4249 from Qhd_touch, scaled (key 116x70 ->
77x35). Borrowed lines scale by the screen ratio per axis (an earlier 0.79-for-small-values curve made sizes
outgrow their positions), fonts by 0.79 but never taller than the scaled line. In QEMU: 3x4 keypad with
digits and letters, keys type. Still off: the Time query's label overlaps its field (Qvga's own lines).

**Why 240x320 failed before.** [V QEMU, gdb on `User::Leave`] `akncapserver` loads the four layout packs
(10281fc6 Qvga, 10283389 Qhd_touch, 10285D7B/C UiAccel) and dies `Killed -20`: CdlEngine
(`cdlengine.dll` 0x815d6fda) leaves `KErrCorrupt` when a customisation instance is incomplete and has no lower
layer. The Qvga pack, there for the old-apps compatibility window, was built against older interfaces:

| CDL interface | Qvga pack | Qhd_touch / what the firmware needs |
|---|---|---|
| 1020384E AknLayoutScalable_Apps | 5219 APIs | 5317 (the leave's r3 = 0x14C5) |
| 1020384F AknLayoutScalable_Avkon | 5360 | 5527 |

The missing ones are the newest, touch-era layout lines. Second problem once it boots: the Qvga LayoutPack
instances layer the adaptation DLL's (101fe2aa) Layout_Meta_Data (10204FC6) **instance 12**, Qhd_touch
**instance 10**. With 12 the UI is a non-touch one (MSK-style "Select • Cancel" control pane) and every tap
is ignored. The LayoutPack's screen-style hash (996f7aa6 vs 35bdcd06) is not what decides (tried).

**Fix: `tools/totoro/qvgafill.py`** (run by `hybrid.py --native` after the compose):
- A ROM blob at 0x80100000, in the gap the firmware's own kernel side left (0x80002af0..0x80286dd0), with a
  full API table for each of the 24 Apps/Avkon instances: the Qvga entries, then the same instance's
  Qhd_touch entries. 44 patches (original bytes checked): 24 table pointers, the 2 API counts, and the
  18 LayoutPack contents refs 12 -> 10.
- Pack API functions are thumb thunks that pass the pack's data base (`{u16 index[api], u8 data[]}`, indexed by
  CdlEngine's last API id) to a decoder in `AknLayout2scalable.dll`. Values are byte tokens: 0x00..0xFA pixels,
  0xFF 16-bit, 0xFD/0xFC parent-relative (0x4000+n), 0xFE empty (0xC004), 0xFB a 32-bit font id (height in px in
  bits 21..27). Window lines are C l t r b W H, text lines C l t r b W H J Font, from +12 of the 32-byte result.
- Borrowed window and text lines (1836 entries, 96 thunks) go through an ARM thunk that calls the Qhd function
  and scales the result (`tools/totoro/qvgascale.c`); limits and variety counts (1344) point at Qhd as they are.
  Unscaled nHD lines were worse than missing ones: the touch find pane covered the region list and took every tap.
- Measured on ~25000 values both packs have: Qvga = **0.79 x** Qhd up to ~128 px (padding, icons, text) and
  for font heights; 256-400 px ~0.66; 400-700 px ~0.5. The scaler uses the screen ratio per axis (portrait
  2/3 across, 1/2 down; landscape swapped; orientation from the LayoutPack's size API) and 0.79 for fonts,
  capped at the scaled line height. Tests: `tests/test_qvgafill.py` (the scaler built for the host).

**Screen modes** (`H-wsini-240x320`, same-length UTF-16 edits of ROFS1's `Wsini.ini` in
`tools/totoro/totoro-5800/native-240x320.toml`): mode 1 240x320, mode 2 320x240, twips 1490x1987 (the S5360's
3.0"), compatibility mode 3 (QVGACOMPA 240x320) moved from x 60 to 0. `[board.display]` 240x320,
`line_pitch` 1280, `panel_rows` 240 (board config `lcd.width=240;lcd.height=320;d_display.pitch=1280;
d_display.rows=240`). LCD.DLL maps the screen 1:1 (`BuildMaps`); EINPUT maps touch over the whole width.

**QEMU runs** (`nokia-5800-exp240x320e` in `~/qembian/models`: the 5800 with these wsini edits; image =
`device.py build` + `qvgafill.py --apply`): no deaths beyond the stock 5800's, first-boot region/time queries
answered by taps, home screen (UI phase 104 at 60 s), main menu (3x4 grid), Settings, Calendar. Visible
rough edges, all in borrowed (scaled) lines: the Time query's "Time:" label overlaps its editor, Calendar's
week numbers sit beside the grid rows, the touch toolbar is large. Landscape was not tried in QEMU.

Switching builds on the card: the native build changes ROFS1 (Wsini.ini), so p2 must match the image
(`hybrid.img.rofs` of the same build, written at the start of p2, below the C: region at +128 MiB). The
stretched build's ROFS is byte-identical to `rom/out/hybrid-5800.rofs` (MD5 `429a5861…`).

## Background load on DFC thread 0 and the ROFS cache (2026-11-26): built, not yet run on the handset

Owner: the UI still does not feel fast or steady. A code audit found background work on `DfcQue0`
(priority 27, above every app, shared with LCD.DLL's pushes, EINPUT, audio and the backlight) and a small
ROFS cache. Three main changes, each switchable in the board config:

- **Touch reads only on data-ready (`touch.gate`, default 1).** EINPUT read the F760 over bit-banged I2C on
  every 20 ms poll, touched or not: ~18 bytes at a 3 us half period, roughly 1-2 ms of busy-waiting per poll
  (estimated, not measured). Linux takes a falling-edge IRQ on TSP_INT (GPIO 30) per report
  (`silabs_f760_totoro.c`, `IRQF_TRIGGER_FALLING`). EINPUT now only latches that edge in the GPIO block
  (`GPITR` falling, `GPIMR` bit 30 set, status `GPISR` 0x50, cleared through `GPICR` 0x38 as
  `gpio_irq_ack`; the INTC's GPIO lines stay masked, so no interrupt fires) and reads the report when the
  edge latched, the line is low, or a touch / touch key is in progress. A safety read every 25 polls
  (~0.5 s) checks the gate: three touches found only by safety reads turn it off (`totoro touch: gate off`).
  Every 30 s: `totoro touch: gate on, F760 read on N of 1500 polls, missed M`.
- **Battery sample without sleeping in the DFC.** `BattDfcFn` did two AUXADC conversions with
  `NKern::Sleep(10)` each, holding `DfcQue0` ~20 ms every 5 s (a periodic hitch in pushes and touch). It is
  now three short DFC steps 11 ms apart on an `NTimer` (start A; read A, start B; read B and sample). The boot
  sample still busy-waits once.
- **ROFS cache 4 MB (`sd.rofscache`: 0 off, 1 default, otherwise KB, 256 KB..8 MB).** Was 16 chunks
  (256 KB) of 16 KB. `Kern::Alloc` halves down to 256 KB if the kernel heap cannot grow; the boot line
  `totoro SD: ROFS cache N KB on` gives the size in use, the 30 s `totoro SD:` line the hits/misses.

Two smaller ones in the same build:

- **Wi-Fi poll backs off when idle (`wifi.idlepoll`, default 100 ms; 0 = always 20 ms).** While the transport
  is open the poller read the BCM4330 every 20 ms, traffic or not. It now polls every 20 ms while frames
  move (any host interrupt status, or a send, in the last ~1 s) and every 100 ms otherwise. A send while idle
  brings the next poll forward to one tick, so replies come back at the active pace. Ioctls are unchanged
  (they poll for their own reply). The boot line gives both intervals.
- **No log line per tap (`touch.trace=1` brings them back).** `totoro touch down/up` went to the log ring and
  UART on every tap; crumbs 44/45 still count touch events. Touch-key and hardware-key lines stay.

Handset results (2026-11-26, logs `docs/boot/logs/perf-1126-run{1,2,3}.log`): touch gate on, `missed 0`
(F760 read on 736 of 1500 polls in a window with touching). The ROFS and perf lines were overwritten in the ring
(see the log flood below). Wi-Fi did not connect in any run, but the 23 November image fails the same way
(`wifi-1126-oldimg.log`) and so does `wifi.idlepoll=0`, so these changes are not the cause: the AP sends EAPOL
message 1, we answer, the AP deauths (reason 2), no keys. The AP advertises plain WPA2-PSK CCMP without PMF (dir
RSN `30 14 01 00 00 0f ac 04 01 00 00 0f ac 04 01 00 00 0f ac 02 0c 00`). Open: most likely the saved passphrase
(on C:); re-enter it, or test against a WPA2 hotspot.

To check on the handset: touch, taps and the Menu/Back touch keys as before; Wi-Fi browsing speed and a
page load after a minute idle (the first request wakes the poller); the `touch:` 30 s line (reads
should be few while idle, missed 0); the `totoro perf:` idle % against earlier runs; the ROFS hit rate.

## Unlock brightness, Java sound, and records that survive the log ring (2026-11-26)

**Records on the reboot chord.** The 8 KB log ring held only a few seconds while apps ran, so start-up and
event lines were lost before the owner reached CWM. Two in-memory histories are now printed last by the chord
(from `TotoroWifiReport`), like `WF R` / `MD R`:
- `AU R` (`totoro_audio.cpp`, `TotoroAudioReport`): the last 12 stream starts: time, slot, rate, channels,
  format, class, gain, bytes written, frames played, loudest sample, stopped/playing. Each start also logs
  `totoro audio: slot N start ...`.
- `BL R` (`totoro_backlight.cpp`, `TotoroBacklightReport`): the last 16 backlight events with ms since boot:
  `R` S60 request (%), `I` ignored (below), `D` display on/off, `A` level applied (0..26).
- Log flood: qembian's display stub logged every ctl 11/26/31 (caps, rotation, pitch: many a second while apps
  draw). `qembian-patches/d_display-quietctl-totoro.patch` answers them without a line on totoro (errors still
  logged). The ISI traffic lines (`ISCPEER: ch 35 ...`) still fill the ring.

**Unlock brightness (fixed, owner 2026-11-26).** After unlocking, the screen stayed dim for ~5 s. `BL R`:
display on, S60 requests the user's 30 %, then 7 % about 9 ms later, then 30 % again exactly 5.0 s later. A code
read of the 5800 firmware (salightsservice.tube.DLL, light_sensor_service.integrated_als.DLL,
lightsadaptation.DLL) ruled out the light sensor: the ALS service loads an `als` LDD the 5800 ROM does not have
and goes inert; the PN_LIGHT (0x3A) replies are only checked for status byte [10]; and the 7 travels in the
outgoing 0x20 request (`12 04 02 bc` = intensity x 100, command 0x0002 = on with explicit intensity, no fade).
So some HWRM client asks for 7 % for 5 s at unlock; which one is not identified (lead: SysAp's 5000 ms timer
path at 0x81d9f22c). The pair comes at the unlock, not the display-on: a key can wake the display seconds
earlier. Fix in the backlight driver (`bl.unlockdim`, default 1): a request lower than the current level
within 50 ms of the previous accepted request is ignored (`I7` in `BL R`); 0 (off) always applies. Not
covered, left alone: woken by a key while still locked, S60 asks for 7 % alone (no preceding 30 %), so the
lock screen is dim until the unlock (`bl-1126-run5.log`). Logs: `java-bl-1126-run{2,3}.log`,
`bl-1126-run{4,5}.log`.

**Java sound (open).** No Java game makes sound. In Tower Bloxx Revolution the MIDI pipeline loads on every
sound (`BAEMmfMidiController` -> `BAEMmfCodec` -> `mmfaudiooutput` -> `RawHwDevice` in the audio server; WAV
effects through `mmfaudiocontroller` / `mmfwavformat`). The 5800 mixes all apps into one 48 kHz stereo stream
(slot 0, format 5, class 4); `AU R` showed one stream for the whole session, 88 s played, **peak 1**: the game's
sound reaches the driver as silence. So the cause is in the user side (Beatnik `mobileBAE.dll` rendering nothing,
or a zero volume on the Java path), not the kernel. Also changed on the way: the tick mixer now mixes all 16 slots
(it mixed only 0..3; not the cause here). Next: trace it in qembian's QEMU 5800 with a Java game.

**Java sound, narrowed (2026-11-27, still open).** New diagnostics: `AU R` prints a per-second loudness timeline
of the mixed output for the last 120 s (`.` output off, `0` silent, `1`..`f` = bit length of the peak), and
`MD A` (`totoro_modem.cpp`) the last 64 requests to the fake modem for resources 0B (audio manager), 77 (audio
route) and F3 (DSP, without the 0x34 pacing), repeats collapsed. A test MIDlet, `tools/totoro/sndtest/mkmidlet.py`
(class files assembled directly, version 45.3, no branches so no StackMap needed; verified by a desktop JVM
against stub classes), plays a WAV and a MIDI file through MMAPI and shows the player state.

Ruled out, each by a handset test or a code read of the 5800 firmware:
- the kernel and the speaker path: Bounce and the Java game share the one EAP output stream (slot 0, 48 kHz
  stereo, fmt 5, class 4); Bounce peaks ~20000 in it, Java seconds are 0 (`java-1126-run4.log`);
- Beatnik and the WAV path: a native `.mid` and `.wav` opened from File manager play;
- the profile's Warning tones (CenRep 0x101F8798 / 0x7E000020, which j9_23_multimedia11.dll multiplies into every
  Java player's level): on, still silent;
- Java's starting volume: DevSound starts at MaxVolume/2 = 5 of 10; SndTest reads level 90, not muted, Nokia's
  external volume 100; AMMS adds no level for a plain MIDlet;
- routing to another output: silent with the headset too;
- the start-up tone hack (H-startuptone-none): with the tone restored (one ROFS byte on p2, reverted) the tone was
  silent too and the output stream opened only at 52 s (`tone-1127-run1.log`);
- key and touch tones: off in the profile, SndTest run right after boot, still silent;
- the audio policy's mixing-rule mute (audiopolicyserver.dll 0x80809d16..24, tried as a core-ROM code patch,
  removed again): no change (`java-1127-run8.log`).

What is known: Java's players open, are consumed at exactly real time and reach end of media (SndTest: 3.000 s /
3.999 s), and once (`java-1127-run6.log`) the first second of the WAV reached the mix loud (`d`) before going
silent. About 0.1 s after each stream start the audio server sends DSP gain commands `F3 41 ... 70 00 ff f4 00 70
00 00 ff f4` in pairs (stream ids 2/3, 4/5, ...): the "mute" encoding of saaudioserver's 0x80947e38, sent for
stream type 4 when its dominant stream's volume is 0. They still appear with the policy patch, so either the zero
volume comes from elsewhere (saaudioserver's mute flag, update-mask bit 5, at 0x809502c2) or these commands are
not about the Java client. Next: dynamic tracing (qembian's QEMU 5800 with sydb, or a kernel-side watch on the
audio server's stream volume), not more static reading.

Update 2026-11-29 (owner): Java game sound and the boot animation's beeps play since the modem/RIL work
(`3c36689`, `8440dcd`, `656329e`), with no audio change; the mute above most likely came from modem state the old
fake modem reported (RF, registration), not from the audio stack.

## FM Radio and the 3.5 mm headset (2026-11-29): S60 sees the headset, but audio and the radio don't follow (off by default)

FM Radio (`TubeFMRadio.exe`) asks for headphones even with them plugged in. The kernel already sees the plug
(GPIO 33, `totoro_audio.cpp`, route switching), but S60 never learnt of it: the 5800's accessory state comes
from the modem's PN_ACCESSORY (resource `0x1C`), and the shared reply table answers the start-up query with
"nothing connected". Owner's handset test with the first attempt (reply rewritten to "in"): still "connect
headset", no headset icon. The log showed `1C 38` asked twice: at 2.6 s and at 101.6 s, when RadioServer loaded
`fmpm.dll`, so the radio's check runs through this path.

**The protocol** (5800 31.0.101, objdump of `SAAccessoryService.DLL` 0x80973be0 and `AccessoryAdaptation.DLL`
0x80972360 (the ASY, in AccServer's ASYThread); `build/research-5800acc/*.dis` in `~/qembian`):
- SAServer channel 35 subscribes `09 ef 08 10 17 21 1c 37 1c 42 3e 48`; the audio server's channel 36 subscribes
  `1c 37` too (and sends an unanswered `1C 3A 01 01` at boot, unexplained).
- Request `1C 38 {01 ff}` -> `1C 39`; indication `1C 37`; the same body from `[10]`: `[10]` type, `[11]`, u32 BE
  `[12..15]`, `[16]`, `[17]` must be 1, `[19]` sub-block count (parsers 0x8097527c / 0x8097535a, decoder 0x80975106).
- Decoder: u32 1 -> state 1, code 11 ("nothing"); u32 2 -> state 3, code 11; any other u32 -> state 2 (`[16]` 0)
  or 4, and `[10]` picks the code: 0 -> 2, 1 -> 4, 2 -> 3, 3 -> 8, 4 -> 9, 6 -> 5, 0x80 -> 10 (u32 4 / 8 force 7 / 6).
- ASY 0x8097277a, switch on code - 2: code 2 -> device type 1 = KDTHeadset (code 3 -> 2 car kit, code 10 ->
  0x200 AV device). So a wired headset is `00 00 00 00 00 00 00 01 00 00` (u32 0, `[10]` 0).
- **Only a `1C 37` reaches the accessory framework.** SAAccessoryService's dispatcher sends a 37 to 0x809748ee,
  which stores the state and, unless it is 1, compares the data with what it holds and on a change posts
  SAServer event 0x10007 to the ASY. A `39` reply only stores (0x809748b0): no event. The ASY handles event
  0x101 (connect: 0x80972bc2 -> 0x80972b34 -> generic ID -> `AccControl` #46), 0x102 (update, `AccControl` #35)
  and 0x100 (disconnect, `AccControl` #10 at 0x80972d94 / 0x80972e1c).

**Verified in qembian's 5800 under gdb** (`tools/syb_gdb.py brk`, no sydb agent needed; the boot-time `1C 38`
exercises the path without launching the radio):
1. `39` "in" alone: the decoder runs with u32 0 / `[10]` 0, the ASY gets only its init events (0x10006: 2, then 8
   with payload 0) and never connects. This is what the first handset image did.
2. A 37 that carries the request's transaction id never reaches SAAccessoryService (treated as a stray
   response); a real indication has tid 0.
3. `39` "in" followed by a tid-0 `37` "in": 0x809748ee runs (state 2) but sees no change, so no event.
4. **`39` "nothing" followed by a tid-0 `37` "in": the ASY's connect handler runs, its type switch takes index
   0 (KDTHeadset) and it calls `AccControl` #46.** No screenshot (syb_run wrote none), so the headset icon and the
   radio itself are not yet seen.

How the emulator was made to send the indication (temporary, all reverted): QEMU builds its own older copy of the
core (`build/qemu-modern/qemu-11.1.3/hw/arm/syborg_modem_core.c`, not `src/`), and the tools run
`build/qemu-modern/install/bin/qemu-system-arm`, not the build output; the reply loop got an extra
`modem_reply(s, ch, 0x1c, 0x00, 0x37, ...)` after a `1C 38`, and `models/nokia-5800-rm356/isi-replies.txt` a
`reply 1C 38 39 ...` override. sydb itself needs the S60 3rd FP1 SDK and GCC 14 for its agent, not on this machine.

**Kernel side** (`totoro_modem.cpp`; since the handset tests below, behind board config **`acc.headset`**, default
**0 = off**): the `39` reply stays the table's
"nothing connected"; every `1C 38` (sniffed in `TotoroModemWrite`, channel from TX register 0x04, since the
frame's own objects are `00 00`) is followed by a tid-0 `1C 37` with the live GPIO 33 state to the asking channel
and to subscribers; a plug change sends one to subscribers (`totoro_audio.cpp` queues the DFC on every change now,
not only while audio runs). The reboot chord prints `AC R: headset now .., 1C 38 asks .., 1C 37 sent ..`.

Also fixed on the way: `zz-modem-live-net.patch` (in `656329e`) had been regenerated over a tree that already
had it, so applying it to a clean qembian added a second `sybmodem_net_fire` and the kernel did not build.
Regenerated against pristine + the earlier modem patches; all 18 patches reverse-apply.

**Handset tests (2026-11-29, `acc.headset` on).** A trap first: `hybrid.py --no-standins` keeps the previously
composed kernel side, so the first test image had none of this code; build with plain `hybrid.py` and
`grep -a` the image for a new log string before pushing.
1. S60 sees the headset (owner: "it recognizes the headphones"; `AC R`: 6 plug changes, 10 `1C 37` sent). But
   music through the headphones went silent, and FM Radio still says "connect headset".
2. With the headset connected, the audio server sends `1C 3A {01 01}` on channel 36: `Lac.DLL` through
   `Aamm.DLL` ord 60 (0x807fb8ea: res 1C, id 3A, `[10]`/`[11]` from its arguments) when the output device becomes
   0x20, the wired accessory, and `{00 01}` when it leaves (Lac 0x809273aa / 0x809273f4). Aamm's PN_ACCESSORY
   dispatcher (0x807fb9c6) takes `3B` (`[10]` to its observer, vtable +12), `37`/`39` (`[17]` 1, then "u32 bit 0x10"
   to vtable +0) and `51` (`[10]` to vtable +8). Nothing answered it; the kernel now replies `1C 3B` echoing
   the request (sniffed like `1C 38`, with the request's tid). Answered (3 asks), no change: Lac does not
   wait for it.
3. What stays: with the headset in, one music stream plays ~3 s of real audio and then the audio server
   writes zeros (`AU R` loudness `0bca00.cdd000000`): the server itself silences the accessory output (a
   per-output volume or mute nobody sets, like the Java "volume 0" before), not the kernel route (it follows
   GPIO 33 only; the sybsnd route register is unused). FM Radio's own check at start (`1C 38` on channel 36
   right after `fmpm.dll` loads) gets a `1C 37` "in" and it still refuses, so it wants more than a connected
   KDTHeadset (an antenna or audio-out capability in the generic ID, or the audio path above).

So `acc.headset` is off by default: the headphones work as before through the kernel's routing, S60 shows no
headset. Set `acc.headset=1` in `SYMBIAN.CFG` to continue.

Open:
- **Why the audio server silences the accessory output**, and **what FM Radio checks** beyond the connected
  headset: needs dynamic tracing (sydb's agent: S60 3rd FP1 SDK + GCC 14, not on this machine), not more
  static reading.
- **Unplug**: 0x809748ee drops a 37 with state 1, so a 37 "nothing" (u32 1) probably disconnects nothing. Which
  body makes SAAccessoryService post event 0x100 (u32 2 = state 3 is the candidate) is untested; next emulator run:
  37 "in" then 37 with u32 2, break on 0x80972d94 / 0x80972e1c.
- **The tuner**: on the Galaxy Y the FM receiver is in the BCM4330 (Bluetooth's chip, driven over its HCI); the
  5800 side is `FmRadioTunerControl.dll` / RadioServer `fmpm.dll`. Not started.
- The `1C 3B` body is a guess (an echo); what Aamm's observer expects in `[10]` is not decoded.