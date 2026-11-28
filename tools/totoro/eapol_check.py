#!/usr/bin/env python3
"""Check a WPA2-PSK 4-way handshake captured on the handset (the reboot chord's "WF H" lines).

Usage: python3 -I tools/totoro/eapol_check.py LOGFILE
The passphrase is asked for interactively (getpass) and never stored or printed.

From the log: the SSID, message 1 (AP -> phone, ANonce) and message 2 (phone -> AP, SNonce, MIC, RSN IE),
and the RSN IE the engine asked for and the one the firmware put in the association request. Prints:
- whether message 2's MIC matches the passphrase (PMK = PBKDF2-SHA1(passphrase, SSID, 4096), PTK by the
  802.11i PRF, KCK = PTK[0:16], MIC = HMAC-SHA1 (key descriptor version 2) or HMAC-MD5 (version 1));
- whether message 2's RSN IE equals the association request's (an AP that compares them deauths with
  reason 2 when they differ).
"""
import getpass
import hashlib
import hmac
import re
import sys


def parse_log(text: str) -> dict:
    parts: dict = {}
    for m in re.finditer(r"WF H: (ssid|ie engine|ie assoc|m1|m2) \+(\d+): ([0-9a-f]*)", text):
        parts.setdefault(m.group(1), {})[int(m.group(2))] = bytes.fromhex(m.group(3))
    out = {k: b"".join(v[o] for o in sorted(v)) for k, v in parts.items()}
    lens = re.search(r"WF H: m1 (\d+) bytes, m2 (\d+) bytes", text)
    if lens:
        out["m1_len"], out["m2_len"] = int(lens.group(1)), int(lens.group(2))
    return out


def prf512(key: bytes, label: bytes, data: bytes) -> bytes:
    r = b""
    for i in range(4):
        r += hmac.new(key, label + b"\0" + data + bytes([i]), hashlib.sha1).digest()
    return r[:64]


def eapol_fields(frame: bytes) -> dict:
    """An Ethernet frame with an EAPOL-Key body -> its parts (offsets from the 802.1X header)."""
    da, sa, e = frame[0:6], frame[6:12], frame[14:]
    body_len = int.from_bytes(e[2:4], "big")
    eapol = e[:4 + body_len]
    info = int.from_bytes(eapol[5:7], "big")
    kd_len = int.from_bytes(eapol[97:99], "big")
    return {"da": da, "sa": sa, "eapol": eapol, "info": info, "ver": info & 7,
            "nonce": eapol[17:49], "mic": eapol[81:97], "key_data": eapol[99:99 + kd_len]}


def mic_for(kck: bytes, eapol: bytes, ver: int) -> bytes:
    zeroed = eapol[:81] + bytes(16) + eapol[97:]
    if ver == 1:
        return hmac.new(kck, zeroed, hashlib.md5).digest()
    if ver == 2:
        return hmac.new(kck, zeroed, hashlib.sha1).digest()[:16]
    raise ValueError(f"key descriptor version {ver} (AES-CMAC / SAE) not handled")


def check(m1: bytes, m2: bytes, ssid: bytes, passphrase: str) -> dict:
    f1, f2 = eapol_fields(m1), eapol_fields(m2)
    aa, spa = f1["sa"], f1["da"]
    pmk = hashlib.pbkdf2_hmac("sha1", passphrase.encode("utf-8"), ssid, 4096, 32)
    an, sn = f1["nonce"], f2["nonce"]
    ptk = prf512(pmk, b"Pairwise key expansion", min(aa, spa) + max(aa, spa) + min(an, sn) + max(an, sn))
    want = mic_for(ptk[:16], f2["eapol"], f2["ver"])
    return {"aa": aa, "spa": spa, "m2_sa": f2["sa"], "m2_da": f2["da"], "ver": f2["ver"],
            "mic_ok": hmac.compare_digest(want, f2["mic"]), "m2_ie": f2["key_data"],
            "replay_m1": f1["eapol"][9:17], "replay_m2": f2["eapol"][9:17]}


def mac(b: bytes) -> str:
    return ":".join(f"{x:02x}" for x in b)


def main(argv) -> int:
    if len(argv) != 2:
        print(__doc__)
        return 2
    with open(argv[1], encoding="utf-8", errors="replace") as fh:
        log = parse_log(fh.read())
    missing = [k for k in ("ssid", "m1", "m2") if not log.get(k)]
    if missing:
        print(f"log has no WF H {', '.join(missing)} lines (no connect, or message 2 never sent)")
        return 1
    if log.get("m2_len", 0) > len(log["m2"]):
        print(f"note: message 2 captured {len(log['m2'])} of {log['m2_len']} bytes")
    print(f"SSID {log['ssid']!r}")
    r = check(log["m1"], log["m2"], log["ssid"], getpass.getpass("WLAN passphrase (not echoed): "))
    print(f"AP {mac(r['aa'])}, phone {mac(r['spa'])}; message 2 from {mac(r['m2_sa'])} to {mac(r['m2_da'])}")
    if r["m2_sa"] != r["spa"] or r["m2_da"] != r["aa"]:
        print("  message 2's addresses do not match message 1's")
    print(f"replay counter m1 {r['replay_m1'].hex()} m2 {r['replay_m2'].hex()}"
          + ("" if r["replay_m1"] == r["replay_m2"] else "  <- differ"))
    print(f"key descriptor version {r['ver']}: MIC " + ("MATCHES this passphrase" if r["mic_ok"] else
          "does NOT match this passphrase (or SSID / addresses)"))
    ies = {"engine": log.get("ie engine", b""), "assoc req": log.get("ie assoc", b""), "message 2": r["m2_ie"]}
    for k, v in ies.items():
        print(f"RSN IE {k:9}: {v.hex() or '(none)'}")
    if ies["assoc req"] and ies["assoc req"] != ies["message 2"]:
        print("  association request and message 2 IEs DIFFER: the AP deauths (reason 2)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
