"""Parse qembian-style exec.map files (sym94)."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MAP = ROOT / "qemu" / "personality" / "sym94" / "exec.map"

REGISTRY = {
    "native": 0,
    "sym92": 1,
    "sym93": 2,
    "sym94": 3,
    "symbian3": 4,
    "sym91": 5,
    "sym101": 6,
    "sym102": 7,
    "sym92l91": 8,
}


def parse_exec_map(path: Path | None = None) -> dict[str, str]:
    path = path or DEFAULT_MAP
    mapping: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        ident, rest = line.split(None, 1)
        name = rest.split("#", 1)[0].strip().split(":")[-1].strip()
        mapping[ident] = name
    return mapping


def validate_sym94(mapping: dict[str, str] | None = None) -> list[str]:
    mapping = mapping or parse_exec_map()
    errors = []
    if mapping.get("S44") != "TimeNow":
        errors.append("S44 must remain TimeNow")
    if mapping.get("S45") != "TimeNowSecure":
        errors.append("S45 must be TimeNowSecure (9.4 insertion)")
    if mapping.get("S46") != "SetUTCTimeAndOffset":
        errors.append("S46 shifted after TimeNowSecure")
    if mapping.get("S4f") != "HalFunction":
        errors.append("HalFunction must be S4f after the +1 shift")
    if mapping.get("See") != "SetWin32RuntimeHook":
        errors.append("SEE append missing")
    if mapping.get("Sf2") != "NotifyObjectDestruction":
        errors.append("SF2 append missing")
    if "S00" not in mapping or mapping.get("F00") != "WaitForAnyRequest":
        errors.append("fast/slow tables truncated")
    return errors
