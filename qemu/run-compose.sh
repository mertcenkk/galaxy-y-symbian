#!/usr/bin/env bash
# Compose the Nokia 5800 RM-356 hybrid ROM on Linux/WSL using qembian's real
# pipeline (device model v2). This wraps the steps that work with just git +
# python3 stdlib; the kernel-side build + QEMU are separate (see
# docs/qemu/wsl-build.md).
#
# Usage:
#   qemu/run-compose.sh               import donor flash + extract + identify
#   DEVICE=nokia-5800-rm356 qemu/run-compose.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
Q="$ROOT/qembian"
DEVICE="${DEVICE:-nokia-5800-rm356}"
# The donor unpack folder; override with DONOR_DIR=... if yours differs.
DONOR_DIR="${DONOR_DIR:-$ROOT/rom/donor/RM-356 v.31.01 5800}"

if [[ ! -d "$Q/.git" ]]; then
  echo ">> cloning qembian"
  git clone --depth 1 https://github.com/emgfc/qembian.git "$Q"
fi
cd "$Q"

echo ">> import donor flash into the ROM store"
python3 tools/fw/store.py import "$DONOR_DIR"

echo ">> extract partitions + identify against $DEVICE"
python3 tools/fw/inventory.py --device "$DEVICE" --no-abi

echo
echo "Firmware is imported and extracted. To compose + boot, set up the build"
echo "environment and run (see docs/qemu/wsl-build.md):"
echo "   scripts/fetch.sh"
echo "   scripts/build-all.sh udeb            # inside a podman/docker container"
echo "   python3 tools/device.py build $DEVICE"
echo "   scripts/run-modern.sh                # boot QEMU"
