#!/usr/bin/env bash
# Build qembian's fake modem core (src/qemu-syborg/hw/arm/syborg_modem_core.c)
# plus baseport/totoro/modem/modem_env.c into the kernel-side static library
# _totoro_modemcore.lib, which the variant (kasyborg.mmp) links.
# Run inside qembian's container (tools/totoro/build.sh does). Not an .mmp:
# this sbs drops OPTION GCCE, and the core is C99. Flags = sbs's own GCCE
# kernel-side compile line for this baseport, plus -std=gnu99.
#   build-modemcore.sh udeb|urel
set -euo pipefail
VAR="${1:-udeb}"
E=/work/build/epocroot
BP=$E/sf/adapt/qemu/baseport/totoro
OUT=$E/epoc32/build/totoro/modemcore/$VAR
LIB=$E/epoc32/release/armv5/$VAR/_totoro_modemcore.lib
mkdir -p "$OUT" "$(dirname "$LIB")"
if [ "$VAR" = udeb ]; then OPT="-O0 -g -gdwarf-2 -D_DEBUG"; else OPT="-O2 -g -gdwarf-2 -DNDEBUG"; fi
INC=""
for d in $BP/modem /work/src/qemu-syborg/hw/arm $BP/specific \
         $E/epoc32/include $E/epoc32/include/platform \
         $E/epoc32/include/platform/kernel $E/epoc32/include/platform/kernel/arm \
         $E/epoc32/include/platform/nkern $E/epoc32/include/platform/nkern/arm \
         $E/epoc32/include/platform/memmodel/epoc \
         $E/epoc32/include/platform/memmodel/epoc/multiple \
         $E/epoc32/include/platform/memmodel/epoc/multiple/arm; do
  INC="$INC -I$d"
done
CFLAGS="$OPT -std=gnu99 -fno-exceptions -Wall -Wno-unknown-pragmas -Wno-attributes -Wno-unused-function \
  -march=armv5t -mapcs-frame -mthumb-interwork -marm -mfloat-abi=soft -x c \
  -D__MARM_INTERWORK__ -D_UNICODE -D__SYMBIAN32__ -D__EPOC32__ -D__MARM__ -D__EABI__ \
  -D__PRODUCT_INCLUDE__=\"$E/epoc32/include/bldvariant.hrh\" -D__CPU_ARM1136__ -D__SYBORG__ -D__TOTORO__ \
  -D__MEMMODEL_MULTIPLE__ -D__KERNEL_MODE__ -DSYBMODEM_HOSTED -D__MARM_ARMV5__ -D__GCCE_4__ -D__GCCE_4_4__ \
  -D__GCCE__ -include $E/epoc32/include/gcce/gcce.h"
OBJS=""
for src in /work/src/qemu-syborg/hw/arm/syborg_modem_core.c $BP/modem/modem_env.c; do
  o="$OUT/$(basename "${src%.c}").o"
  # shellcheck disable=SC2086
  arm-none-symbianelf-g++ $CFLAGS $INC -c -o "$o" "$src"
  OBJS="$OBJS $o"
done
rm -f "$LIB"
# shellcheck disable=SC2086
arm-none-symbianelf-ar cr "$LIB" $OBJS
echo "modemcore: $LIB ($(stat -c %s "$LIB") bytes)"
