# Hybrid ROM (qembian + sym94)

The phone's user-side stays at original addresses. Open EKA2 + Syborg /
totoro stand-ins replace the kernel side. Personality **sym94** (registry
id 3) inserts `TimeNowSecure` as S45 and appends SEE..SF2.

> The real compose now runs inside qembian via `tools/device.py build
> nokia-5800-rm356`; the firmware import/extract/identify steps and the
> build environment are documented in `docs/qemu/wsl-build.md` (verified
> 2026-11-13: donor firmware identity **MATCH nokia-5800-rm356**).

## Reproduce on Linux amd64

1. Clone [qembian](https://github.com/emgfc/qembian) into `qembian/`
   (`python qemu/compose.py --clone` attempts this).
2. Copy `qemu/personality/sym94/exec.map` only if upstream drifts;
   it is the 5800/X6 map.
3. Place donor files in `rom/donor/rm356/` or `rom/donor/x6/`.
4. `python qemu/compose.py --donor 5800` wraps:

```text
python3 tools/romcompose.py --exec-personality sym94 ...
```

qembian already lists Nokia 5800 RM-356 as home-screen capable. X6 uses
the same personality; add a device model that sets HAL size 240×320 for
the S5360 panel when composing for the phone (not for QEMU window).

## Without firmware

`compose.py` still validates the personality map (S45 = TimeNowSecure,
Sf2 present) and writes `rom/out/compose-plan.json`. That is the
offline gate for this repository.
