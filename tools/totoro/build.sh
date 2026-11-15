#!/usr/bin/env bash
# Build the totoro E1 kernel ROM in qembian's legacy container.
#   tools/totoro/build.sh [udeb|urel]
# Output: $QEMBIAN/build/epocroot/epoc32/rom/totoro/totoro_e1_ARMV5_<var>.img
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
Q="${QEMBIAN:-$HOME/qembian}"
VAR="${1:-udeb}"
"$REPO/tools/totoro/install-baseport.sh"
ROMDIR="$Q/build/epocroot/epoc32/rom/totoro"
mkdir -p "$ROMDIR"
cp "$REPO/baseport/totoro/estart.txt" "$ROMDIR/estart.txt"
python3 -I "$REPO/tools/totoro/mkoby.py" \
  "$Q/build/epocroot/epoc32/rom/syborg/syborg_tshell_ARMV5_${VAR}_rom.oby" \
  "$ROMDIR/totoro_e1_ARMV5_${VAR}.oby" "$VAR"
cd "$Q"
CONTAINER_ARGS="${CONTAINER_ARGS:-}" scripts/in-container.sh bash -c "
  set -e
  source /work/scripts/env.sh
  cd \${EPOCROOT}sf/adapt/qemu/baseport/totoro
  sbs -c arm.v5.${VAR}.gcce4_4_1.surge -j \$(nproc) -f \$LOGS/totoro-${VAR}.log > /dev/null 2>&1 || true
  grep -E '^sbs : (errors|warnings)' \$LOGS/totoro-${VAR}.log || true
  cd \${EPOCROOT}epoc32/rom/totoro
  rombuild totoro_e1_ARMV5_${VAR}.oby > rombuild.log 2>&1 || { tail -30 rombuild.log; exit 1; }
  grep -iE 'error|warning' rombuild.log | head -20 || true
  ls -la totoro_e1_ARMV5_${VAR}.img
"
