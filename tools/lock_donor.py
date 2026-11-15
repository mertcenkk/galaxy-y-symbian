#!/usr/bin/env python3
"""Lock the donor manifest: SHA-256 every file under rom/donor/ into
rom/donor/manifest.json.

Firmware itself stays out of git; this records hashes so ``qemu/compose.py``
and ``--verify`` can confirm a set you own matches the documented donors.

Usage:
    python tools/lock_donor.py --scan rom/donor
    python tools/lock_donor.py --verify
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from s5360.romcompose import KNOWN_5800  # noqa: E402

DONOR_DIR = ROOT / "rom" / "donor"
DEFAULT_MANIFEST = DONOR_DIR / "manifest.json"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def scan(root: Path) -> dict[str, str]:
    """Relative path -> sha256, skipping this tree's own metadata files."""
    if not root.is_dir():
        return {}
    out: dict[str, str] = {}
    for p in sorted(root.rglob("*")):
        if p.is_file() and p.name not in ("README.md", "manifest.json"):
            out[str(p.relative_to(root))] = sha256_file(p)
    return out


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scan", type=Path, default=DONOR_DIR,
                   help="directory to hash (default rom/donor)")
    p.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST,
                   help="output manifest (default rom/donor/manifest.json)")
    p.add_argument("--verify", action="store_true",
                   help="compare against the documented 5800 hashes")
    args = p.parse_args(argv)

    files = scan(args.scan)
    by_name = {Path(k).name: v for k, v in files.items()}

    if args.verify:
        problems = []
        for name, digest in KNOWN_5800.items():
            if name not in by_name:
                problems.append(f"{name}: MISSING")
            elif by_name[name] != digest:
                problems.append(f"{name}: HASH MISMATCH")
        matched = sum(1 for n, d in KNOWN_5800.items()
                      if by_name.get(n) == d)
        print(f"verified {matched}/{len(KNOWN_5800)} documented 5800 files")
        for line in problems:
            print("  ", line)
        return 1 if problems else 0

    args.manifest.parent.mkdir(parents=True, exist_ok=True)
    payload = {"files": files, "count": len(files)}
    args.manifest.write_text(json.dumps(payload, indent=2) + "\n",
                             encoding="utf-8")
    print(f"wrote {args.manifest} ({len(files)} files)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
