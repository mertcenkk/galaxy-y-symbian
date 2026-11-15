"""Plan a qembian hybrid ROM without shipping firmware."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path

from .personality import REGISTRY, validate_sym94

KNOWN_5800 = {
    "RM-356_31.0.101_prd.core.C00":
        "bffaa4b9fb0e727934aa1ffb55ed48f98403f767227f4c746dc27cfe5ea834fb",
    "RM-356_31.0.101_prd.rofs2.V05":
        "671054fe238ca5634b493f898ad1e415760c5b3b0fdc148c67af61c3fcb23812",
    "RM-356_31.0.101_C01_prd.rofs3.fpsx":
        "1ce5ca18b5f923b64d10318a52fc61999e338f525d781692ea5611fff7407c1e",
}

DONORS = {
    "x6": {"dir": "x6", "personality": "sym94", "product": ["RM-559", "RM-627"]},
    "5800": {"dir": "rm356", "personality": "sym94", "product": ["RM-356"]},
    "n95": {"dir": "rm320", "personality": "sym92", "product": ["RM-320"]},
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_donor_files(root: Path) -> dict[str, Path]:
    """Map each file basename -> path under ``root``, recursively.

    Donor dumps are often nested (e.g. a Phoenix/JAF unpack folder), so we
    walk subdirectories and key by basename for the compose lookups.
    """
    found: dict[str, Path] = {}
    if not root.is_dir():
        return found
    for p in root.rglob("*"):
        if p.is_file() and p.name not in ("README.md", "manifest.json"):
            found[p.name] = p
    return found


def compose_plan(repo: Path, donor: str = "x6") -> dict:
    spec = DONORS[donor]
    donor_dir = repo / "rom" / "donor" / spec["dir"]
    # Search the whole donor tree (recursive) so nested unpack folders work;
    # filename keys are unique across the known donors.
    files = find_donor_files(repo / "rom" / "donor")
    errors = validate_sym94() if spec["personality"] == "sym94" else []
    missing = []
    hashes = {}
    if donor == "5800":
        for name, digest in KNOWN_5800.items():
            path = files.get(name)
            if path is None:
                missing.append(name)
            else:
                hashes[name] = sha256_file(path)
                if hashes[name] != digest:
                    errors.append(f"hash mismatch {name}")
    elif not find_donor_files(donor_dir):
        missing.append(f"{donor_dir} (CORE + ROFS)")

    plan = {
        "donor": donor,
        "personality": spec["personality"],
        "personality_id": REGISTRY[spec["personality"]],
        "qembian_cmd": [
            "python3",
            "tools/romcompose.py",
            "--exec-personality",
            spec["personality"],
            "--hal-width",
            "240",
            "--hal-height",
            "320",
        ],
        "files_present": sorted(files),
        "missing": missing,
        "hashes": hashes,
        "ready": not missing and not errors,
        "errors": errors,
    }
    out = repo / "rom" / "out"
    out.mkdir(parents=True, exist_ok=True)
    (out / "compose-plan.json").write_text(json.dumps(plan, indent=2), encoding="utf-8")
    return plan
