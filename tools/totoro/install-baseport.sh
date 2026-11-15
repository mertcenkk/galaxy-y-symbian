#!/usr/bin/env bash
# Install the totoro baseport into qembian's epocroot: clone the (patched)
# Syborg baseport as .../baseport/totoro, then lay this repo's overlay
# (baseport/totoro) on top. qembian's setup-epocroot.sh regenerates the
# epocroot, so run this again after it.
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
Q="${QEMBIAN:-$HOME/qembian}"
BP="$Q/build/epocroot/sf/adapt/qemu/baseport"
[ -d "$BP/syborg" ] || { echo "no Syborg baseport at $BP/syborg (run qembian setup first)"; exit 1; }
rm -rf "$BP/totoro"
cp -a "$BP/syborg" "$BP/totoro"
cp -a "$REPO/baseport/totoro/." "$BP/totoro/"
echo "installed $BP/totoro"
