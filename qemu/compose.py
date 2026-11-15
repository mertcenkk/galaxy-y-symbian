#!/usr/bin/env python3
"""Clone qembian (optional) and emit a hybrid-ROM compose plan."""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from s5360.personality import validate_sym94
from s5360.romcompose import compose_plan


def clone_qembian(dest: Path) -> int:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if (dest / ".git").exists() or (dest / "tools" / "romcompose.py").exists():
        print(f"qembian already present at {dest}")
        return 0
    cmd = ["git", "clone", "--depth", "1", "https://github.com/emgfc/qembian.git", str(dest)]
    try:
        return subprocess.call(cmd)
    except FileNotFoundError:
        print("git is not installed; clone qembian manually into ./qembian")
        return 1


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--donor", default="x6", choices=["x6", "5800", "n95"])
    p.add_argument("--clone", action="store_true")
    args = p.parse_args(argv)

    errs = validate_sym94()
    if errs:
        print("personality errors:", *errs, sep="\n  ")
        return 2

    if args.clone:
        rc = clone_qembian(ROOT / "qembian")
        if rc != 0:
            print("continuing without qembian clone")

    plan = compose_plan(ROOT, args.donor)
    print(plan)
    if not plan["ready"]:
        print("firmware not present — wrote rom/out/compose-plan.json only")
        return 0
    q = ROOT / "qembian" / "tools" / "romcompose.py"
    if not q.exists():
        print("qembian missing; plan is ready for when it is cloned")
        return 0
    cmd = ["python", str(q), "--exec-personality", plan["personality"]]
    print("run:", " ".join(cmd))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
