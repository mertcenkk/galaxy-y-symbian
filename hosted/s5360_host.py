#!/usr/bin/env python3
"""Hosted bring-up helper: fake Avkon on a QVGA framebuffer + SD layout."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from s5360.hosted import HostedMachine
from s5360.hw import SCREEN_H, SCREEN_W


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--c", type=Path, default=ROOT / "rom" / "out" / "c")
    p.add_argument("--e", type=Path, default=ROOT / "rom" / "out" / "e")
    p.add_argument("--fb", type=Path, default=ROOT / "rom" / "out" / "fb.rgb565")
    args = p.parse_args(argv)
    m = HostedMachine(c_drive=args.c, e_drive=args.e, fb_path=args.fb)
    panel = m.boot()
    print(f"panel {SCREEN_W}x{SCREEN_H} bytes={len(panel)} fb={args.fb}")
    print(f"C: {args.c}  E: {args.e}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
