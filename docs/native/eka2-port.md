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
| **E1 boot to supervisor** | bootstrap banner, `Variant installed`, `MM::Init1`, `NTimerQ::Init1`, `K::Init3`, extension loading in the ring log; tick IRQs counting |
| E2 crash monitor + reboot | a forced `Kern::Fault` produces an EXMON dump in the ring and a reset into CWM |
| E3 file server | EFILE + ESTART with Z: from the core ROM; a text `eshell` or a log line from user side |
| E4 screen | minimal LCD PDD on the LCDC PIO path (`bcm_lcdc_*`); EWSRV text shell visible |
| E5 SD as a drive | `sd.c` as a media driver (read-only first), the 5800 ROFS from a file on SD |
| E6 5800 user side | hybrid ROM (sym94 personality) on the phone; touch, keys, GPIO |
| E7 cold boot | stub flashed as `boot`, ROM loaded from SD, PMU + pinmux init without Linux |

## E1 work list

- [ ] `kexec_stub`: multi-segment load (stub + ROM + chain descriptor), large buffers (mmap)
- [ ] boot stub: chain mode (descriptor at `0x816FF000`), log ring, MMU/caches off, jump
- [ ] `baseport/totoro`: bootstrap `totoro.{s,inc}` (banks above, DoWriteC → UART-A + ring,
      RestartEntry → soft reset)
- [ ] `specific/`: `TotoroInterrupt` (BCM INTC), GPT ch1 1 ms tick, WDT kick, CP15 WFI idle,
      debug output, `StartupReason`, `VariantHal`
- [ ] kernel-only ROM (`header.iby`/`kernel.iby` trimmed: EKERN, KATOTORO, EXMON, KDEBUG)
- [ ] build with `SYBORG_BASEPORT=totoro scripts/build-syborg.sh udeb`, then kexec it on the phone
