#!/usr/bin/env python3
"""Derive the totoro E1 kernel ROM .oby from Syborg's generated tshell .oby.

Variant-specific binaries we build for totoro are renamed _syborg_ -> _totoro_;
every Syborg hardware driver (and what only it uses) is dropped; kernel trace
is raised to KHARDWARE|KBOOT so the boot is visible in the log ring.
"""
import re
import sys

KEEP = {"ekern.exe", "btracex.ldd", "kasyborg.dll", "exmoncommon.dll",
        "exmondebug.dll", "medint.pdd", "euser.dll", "hal.dll",
        "e32strt.exe", "lcd.dll"}
# Syborg variant binaries that touch no hardware: kept as they are (not rebuilt)
KEEP_SYBORG = {"ekdata.dll"}
DROP_FILES = {"svphostfsy.fsy", "svphostfs.exe", "snapapp.exe",
              "webcamera_app.exe"}


def convert(lines, var):
    out, dropped = [], []
    for line in lines:
        low = line.lower()
        if low.startswith("romname="):
            out.append(f"romname=totoro_e1_ARMV5_{var}.img\n")
            continue
        if low.startswith("kerneltrace"):
            # KPANIC | KPROC | KHARDWARE. Not KBOOT: with KBOOT (or KDLL) set,
            # the udeb file server turns on its own tracing (sf_main.cpp) and
            # floods the 8 KB log ring.
            out.append("kerneltrace 0x80000041\n")
            continue
        if low.startswith("data=") and "estart.txt" in low:
            out.append(line.replace("/epoc32/rom/syborg/estart.txt", "/epoc32/rom/totoro/estart.txt"))
            continue
        if low.startswith("bootbinary="):
            out.append(line.replace("_syborg_bootloader", "_totoro_bootloader"))
            continue
        if "_syborg_medint.pdd" in low:
            out.append(line.replace("_syborg_", "_totoro_"))
            # totoro SD card media driver (local drive 1), right after the RAM drive
            out.append(line.replace("_syborg_medint.pdd", "_totoro_medsd.pdd").replace("MEDINT.PDD", "MEDSD.PDD"))
            continue
        if "_syborg_lcd.dll" in low:
            out.append(line.replace("_syborg_", "_totoro_"))
            # totoro-only extension, right after the display driver
            out.append(line.replace("_syborg_lcd.dll", "_totoro_einput.dll").replace("LCD.DLL", "EINPUT.DLL"))
            continue
        m = re.search(r"_syborg_([A-Za-z0-9_]+\.[A-Za-z0-9]+)", line)
        if m:
            if m.group(1).lower() in KEEP:
                out.append(line.replace("_syborg_", "_totoro_"))
            elif m.group(1).lower() in KEEP_SYBORG:
                out.append(line)
            else:
                dropped.append(line.strip())
            continue
        if "efat32.fsy" in low:
            out.append(line)
            # E6a test: the ROFS file system, to mount the SD card's ROFS image (Y:)
            out.append(line.replace("efat32.fsy", "erofs.fsy").replace("elocal.fsy", "erofs.fsy"))
            continue
        if any(f in low for f in DROP_FILES):
            dropped.append(line.strip())
            continue
        out.append(line)
        if low.startswith("device[") and "ecomm.ldd" in low:
            # BCM4330 Bluetooth for the 5800's Hci.dll (baseport/totoro/bt): loaded on demand by name
            out.append(line.replace("ecomm.ldd", "_totoro_bc02.ldd").replace("ECOMM.LDD", "BC02.LDD"))
            out.append(line.replace("ecomm.ldd", "_totoro_bc02_uart1.pdd").replace("ECOMM.LDD", "BC02_UART1.PDD"))
            # BCM4330 Wi-Fi for the 5800's WLAN engine (baseport/totoro/wlan)
            out.append(line.replace("ecomm.ldd", "_totoro_wlanldd.ldd").replace("ECOMM.LDD", "wlanldd.ldd"))
            out.append(line.replace("ecomm.ldd", "_totoro_wlanpdd.pdd").replace("ECOMM.LDD", "wlanpdd.pdd"))
    return out, dropped


def main():
    src, dst, var = sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else "udeb"
    out, dropped = convert(open(src).readlines(), var)
    open(dst, "w").writelines(out)
    print(f"wrote {dst}: {len(out)} lines, dropped {len(dropped)}:")
    for d in dropped:
        print("  -", d[:110])


if __name__ == "__main__":
    main()
