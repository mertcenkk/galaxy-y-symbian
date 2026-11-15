#!/usr/bin/env python3
"""Confirm boot/flash prerequisites for the GT-S5360 (docs/boot/cwm-odin.md).

Without a device attached this records **not attached**; that is the expected
result on a development PC. On-device, ``adb getprop ro.product.device`` must
return ``totoro`` (or ``GT-S5360``).

Usage:
    python tools/boot_check.py --mode lab
    python tools/boot_check.py --mode device --json
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys

EXPECTED_PRODUCT = ("totoro", "GT-S5360")


def adb(*args: str) -> tuple[str | None, str]:
    exe = shutil.which("adb")
    if not exe:
        return None, "adb not installed"
    try:
        r = subprocess.run([exe, *args], capture_output=True, text=True,
                           timeout=20)
        return r.stdout.strip(), r.stderr.strip()
    except (subprocess.TimeoutExpired, OSError) as exc:
        return None, str(exc)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--mode", choices=["lab", "device"], default="lab",
                   help="lab = report offline state; device = require a unit")
    p.add_argument("--json", action="store_true", help="emit JSON")
    args = p.parse_args(argv)

    state, err = adb("get-state")
    attached = state == "device"
    product: str | None = None
    if attached:
        product, _ = adb("shell", "getprop", "ro.product.device")

    report = {
        "mode": args.mode,
        "adb_available": shutil.which("adb") is not None,
        "attached": attached,
        "ro.product.device": product or None,
        "expected_product": EXPECTED_PRODUCT,
        "product_ok": product in EXPECTED_PRODUCT,
        "note": "" if attached else "not attached (expected on a dev PC)",
        "error": err or None,
    }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        status = "OK" if report["product_ok"] else "CHECK"
        print(f"mode              : {report['mode']}")
        print(f"adb               : {'yes' if report['adb_available'] else 'no'}")
        print(f"device attached   : {report['attached']}")
        print(f"ro.product.device : {report['ro.product.device']}")
        print(f"expected          : {', '.join(EXPECTED_PRODUCT)}")
        print(f"status            : {status}")
        if report["note"]:
            print(f"note              : {report['note']}")
        if report["error"]:
            print(f"adb error         : {report['error']}")

    if args.mode == "device" and not report["product_ok"]:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
