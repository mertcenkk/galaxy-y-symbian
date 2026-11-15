#!/usr/bin/env bash
# Build the totoro E1 kernel ROM in qembian's legacy container.
#   tools/totoro/build.sh [udeb|urel]
# Output: $QEMBIAN/build/epocroot/epoc32/rom/totoro/totoro_e1_ARMV5_<var>.img
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
Q="${QEMBIAN:-$HOME/qembian}"
VAR="${1:-udeb}"
"$REPO/tools/totoro/install-baseport.sh"
# the fake modem's reply table for the variant (E6b), from the 5800 profile
DEVICE="${TOTORO_DEVICE:-nokia-5800-rm356}"
python3 -I "$REPO/tools/totoro/gen_modem.py" "$DEVICE" \
  "$Q/build/epocroot/sf/adapt/qemu/baseport/totoro/modem/modem_replies.inc"
cp "$REPO/tools/totoro/build-modemcore.sh" "$Q/build/epocroot/sf/adapt/qemu/baseport/totoro/modem/"
ROMDIR="$Q/build/epocroot/epoc32/rom/totoro"
mkdir -p "$ROMDIR"
cp "$REPO/baseport/totoro/estart.txt" "$ROMDIR/estart.txt"
python3 -I "$REPO/tools/totoro/mkoby.py" \
  "$Q/build/epocroot/epoc32/rom/syborg/syborg_tshell_ARMV5_${VAR}_rom.oby" \
  "$ROMDIR/totoro_e1_ARMV5_${VAR}.oby" "$VAR"
# the hybrid's kernel side starts from the same obey file (tools/totoro/hybrid.py, qembian's
# build-standins.sh reads epoc32/rom/<baseport>/<baseport>_tshell_ARMV5_<var>_rom.oby)
cp "$ROMDIR/totoro_e1_ARMV5_${VAR}.oby" "$ROMDIR/totoro_tshell_ARMV5_${VAR}_rom.oby"
cd "$Q"
CONTAINER_ARGS="${CONTAINER_ARGS:-}" scripts/in-container.sh bash -c "
  set -e
  source /work/scripts/env.sh
  cd \${EPOCROOT}sf/adapt/qemu/baseport/totoro
  bash modem/build-modemcore.sh ${VAR}
  sbs -c arm.v5.${VAR}.gcce4_4_1.surge -j \$(nproc) -f \$LOGS/totoro-${VAR}.log > /dev/null 2>&1 || true
  grep -E '^sbs : (errors|warnings)' \$LOGS/totoro-${VAR}.log || true
  if grep -qE '<error|: error' \$LOGS/totoro-${VAR}.log; then grep -E '<error|: error' \$LOGS/totoro-${VAR}.log | sed 's/&quot;/\"/g' | head -20; exit 1; fi
  cd \${EPOCROOT}epoc32/rom/totoro
  rombuild totoro_e1_ARMV5_${VAR}.oby > rombuild.log 2>&1 || { tail -30 rombuild.log; exit 1; }
  grep -iE 'error|warning' rombuild.log | head -20 || true
  ls -la totoro_e1_ARMV5_${VAR}.img
"
