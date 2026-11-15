#!/system/bin/sh
# Run on a rooted GT-S5360. 32-bit eka2-hosted is built from qembian.
set -e
C=/data/symbian/c
E=/mnt/sdcard
FB=/dev/graphics/fb0
mkdir -p "$C/sys" "$E/install" /data/symbian/unbrick
# Keep a copy of the current Android boot image if the user placed one.
# exec /data/local/eka2-hosted --fb "$FB" --c "$C" --e "$E"
echo "totoro hosted stub: fb=$FB c=$C e=$E"
echo "replace this script with the qembian hosted binary on ARM."
