# Composing + booting the 5800 on Linux/WSL

**Status (2026-11-15): end-to-end verified.** The RM-356 donor firmware was
imported, extracted, identity-matched; the EKA2 kernel + Syborg baseport +
stand-ins were built; `hybrid.img` (+ `.rofs`) composed with the `sym94`
personality; modern QEMU built; and the ROM booted to the S60 5th home screen
(`Mediabar::MainL`, `CToolbarNotifier::ConstructL`, rendered framebuffer).

The offline gate in `docs/qemu/hybrid-rom.md` is just the first half. The real
compose runs inside [qembian](https://github.com/emgfc/qembian) (already cloned
to `qembian/`), which has a ready **`nokia-5800-rm356`** device model at
**L1** (home screen, menu, touch). `qemu/run-compose.sh` wraps the firmware
steps below; this file is the full, verified flow.

## Verified steps (git + python3 stdlib only)

```text
cd qembian
python3 tools/fw/store.py import "$ROOT/rom/donor/RM-356 v.31.01 5800"
python3 tools/fw/inventory.py --device nokia-5800-rm356 --no-abi
```

Result (recorded 2026-11-13):

- `store.py import` → `stored RM-356/31.0.101 (vpl, 40 files)`.
- `inventory.py` unpacks `core.C00` / `rofs2.V05` / `rofs3.fpsx` / `uda.fpsx`
  into `build/firmware/RM-356/31.0.101/05+C01.01/` (`core-flat.img`,
  `rofs*.img`, `core.json`, `uda-c.img`), all `sha256 ok`.
- `identity: sw.txt V 31.0.101 16-09-2009 RM-356` → **MATCH `nokia-5800-rm356`**.
- `tools/device.py check nokia-5800-rm356` → `ok`.

The donor hash gate in this repo (`python tools/lock_donor.py --verify`) and
qembian's own identity check now agree: this is exactly the firmware the 5800
profile was written against.

## Gotchas hit on WSL (2026-11-14)

- **Run the build on a native Linux filesystem, not the Windows mount.** WSL
  exposes `C:` as a 9p mount whose inode numbers are 64-bit; the 32-bit Symbian
  tools (`arm-none-symbianelf-gcc` -> `cc1`, and every other i686 tool) call
  32-bit `stat()`, which overflows with `EOVERFLOW` ("Value too large for
  defined data type"). Symptom: `cc1: error ... include: Value too large for
  defined data type`, or `gcc: error trying to exec 'cc1'`. Fix: copy `qembian/`
  to the distro's own filesystem (e.g. `~/qembian` on ext4) and build there.
- **A few recent qemu-baseport patches are LF-only and carry a stale
  `syborg-pg:` comment marker** (the rest use CRLF content + `qembian:`), so
  `patch` rejects them against the CRLF Symbian source. Normalise before
  building: strip any prose header, rename `syborg-pg:` -> `qembian:`, and make
  content lines CRLF (headers `---`/`+++`/`@@` stay LF).
- **`execpers_map.h` must be regenerated before the kernel build.** The kernel
  compiles `sexecpers.cpp`, which needs the per-personality exec tables
  (`KExec91Fast`, `KExec94Fast`, `EXEC92_MAX_FAST`, ...). Regenerate it from the
  personality `exec.map` files first, or the kernel build fails at the very end:
  ```text
  python3 -I tools/personality/gen_exec_map.py \
    build/epocroot/sf/os/kernelhwsrv/kernel/eka/kernel/execs.txt \
    build/epocroot/sf/os/kernelhwsrv/kernel/eka/kernel/execpers_map.h \
    $(for p in personalities/*/exec.map; do echo "$(basename $(dirname $p))=$p"; done)
  ```
- **Modern QEMU host deps** (Fedora): `xz`, `ninja-build`, `meson`,
  `glib2-devel pixman-devel zlib-devel libslirp-devel libepoxy-devel
  ffmpeg-free-devel gcc-c++ mesa-libEGL-devel mesa-libGL-devel` (note:
  `ffmpeg-free-devel`, not `ffmpeg-devel`).

## Build environment (the heavy part)

qembian composes our donor's user side with an open EKA2 kernel side. The
kernel side must be built first — it needs the Symbian Foundation sources, the
Symbian PDK, a cross toolchain, and QEMU. All of it is pinned in
`qembian/sources.lock` and orchestrated by:

```text
cd qembian
scripts/fetch.sh                                        # clone kernelhwsrv etc + download PDK/QEMU/toolchains
scripts/setup-epocroot.sh                               # legacy container: unpack PDK, patch sources, GCCE toolchain
# regenerate execpers_map.h (see gotchas) then build the kernel side:
scripts/build-kernel.sh udeb                            # EKA2 kernel
scripts/build-syborg.sh udeb                            # Syborg baseport ROM
scripts/build-standins.sh udeb nokia-5800-rm356         # stand-ins + kernel-side.img
scripts/build-qemu-modern.sh                            # modern QEMU (host build)
python3 tools/device.py build nokia-5800-rm356          # compose hybrid.img (+ .rofs)
scripts/run-modern.sh --device nokia-5800-rm356 ...     # boot QEMU
```

The build scripts expect a container runtime. On this WSL host there is no
`podman`/`docker` inside the distro, but Docker Desktop is installed on
Windows (`docker` resolves via interop); either run with `ENGINE=docker`, or
install `podman` in the distro:

```text
sudo dnf install -y podman        # Fedora
```

The legacy image (`container/Containerfile`, Debian squeeze i386) holds the
GCCE 4.4 Symbian toolchain; the modern image (`container/Containerfile.modern`,
Debian trixie + GCC 14 + elf2e32_next) is for modern QEMU / sygl / apps.
`scripts/build-all.sh` is the one-shot entry (`podman` or `ENGINE=docker`).

## Why not just `romcompose.py` directly

`tools/romcompose.py` needs `--ours kernel-side.img` (our built kernel side),
`--n95 core-flat.img`, `--rofs ...` and `--exec-personality sym94`.
`tools/device.py build` drives all of that from the profile, so it is the
correct entry point, not a hand-written `romcompose.py` invocation.
