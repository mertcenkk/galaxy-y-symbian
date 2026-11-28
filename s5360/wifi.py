"""BCM4330 Wi-Fi phase 1: host model of baseport/totoro/specific/totoro_wifi.cpp.

SDIO argument encodings (CMD52 / CMD53), the CIS walk for CISTPL_MANFID, the backplane address window,
the chipcommon chip-ID decode, and the power order (bcm_wlan_power_on).
"""

from .hw import GPIO_BT_VREG, GPIO_WL_REG_ON, PHYS

SDIO1 = PHYS["sdio1"]
BROADCOM_MANFID = 0x02D0
BCM4330 = 0x4330
SI_ENUM_BASE = 0x18000000
F1_SBADDR_LOW, F1_SBADDR_MID, F1_SBADDR_HIGH, F1_CHIPCLKCSR = 0x1000A, 0x1000B, 0x1000C, 0x1000E
CLKCSR_INIT, CLKCSR_ALP_AVAIL = 0x28, 0x40
CLKCSR_FORCE_ALP = 0x21  # needed before the first backplane read (handset runs 1-4, 2026-11-22)
HANDSET_CHIP_ID = 0x16434330  # the Galaxy Y's BCM4330 (rev 3, package 4, 6 cores, AI backplane)
SB_4BYTE_FLAG, SB_OFFSET_MASK = 0x8000, 0x7FFF
R5_ERROR_BITS = 0xCB00
STAGES = ("none", "mapped", "powered", "host", "idle", "ocr", "rca", "selected", "cis", "f1", "alp", "chipid",
          "erom", "arm-halted", "ram", "fw", "verified", "nvram", "arm-run", "ht", "shared", "f2-ready",
          "frames", "ver-sent", "ver")
WLC_GET_VAR = 262
CDCF_IOC_ERROR = 0x01


def ver_request(seq: int = 0, reqid: int = 1) -> bytes:
    """GET "ver" as one SDPCM control frame, padded to 32 (docs/drivers/bcm4330-download.md section 7)."""
    body = (WLC_GET_VAR.to_bytes(4, "little") + (256).to_bytes(4, "little") + (reqid << 16).to_bytes(4, "little")
            + bytes(4) + b"ver".ljust(256, b"\0"))
    n = 12 + len(body)
    hdr = n.to_bytes(2, "little") + (~n & 0xFFFF).to_bytes(2, "little") + bytes([seq & 0xFF, 0, 0, 12]) + bytes(4)
    frame = hdr + body
    return frame + bytes(-len(frame) % 32)


def parse_sdpcm(frame: bytes):
    """(len, seq, channel, doff, window) of a received frame, or None for 'FIFO empty' / a bad header."""
    n, check = int.from_bytes(frame[0:2], "little"), int.from_bytes(frame[2:4], "little")
    if not (n | check) or (n ^ check) & 0xFFFF != 0xFFFF or n < 12:
        return None
    return n, frame[4], frame[5] & 0xF, frame[7], frame[9]


def credit_ok(tx_max: int, tx_seq: int) -> bool:
    """dhd's TXCTLOK: a non-zero, non-negative window."""
    w = (tx_max - tx_seq) & 0xFF
    return w != 0 and not w & 0x80


def parse_cdc_reply(frame: bytes, doff: int):
    """(id, status, error flag, data) of a control frame's CDC payload"""
    cdc = frame[doff:doff + 16]
    flags = int.from_bytes(cdc[8:12], "little")
    return flags >> 16, int.from_bytes(cdc[12:16], "little", signed=True), bool(flags & CDCF_IOC_ERROR), frame[doff + 16:]
CORE_IDS = {"cc": 0x800, "socram": 0x80E, "sdiod": 0x829, "arm-cm3": 0x82A}
HOSTINTMASK = 0x200000F0
SHARED_TRAP = 0x400


def process_nvram(text: bytes) -> bytes:
    """bcmutils.c process_nvram_vars + dhd's terminating NUL: what goes below the top of RAM."""
    out, column, skip = bytearray(), 0, False
    for c in text:
        if c == 0x0D:
            continue
        if skip and c != 0x0A:
            continue
        skip = False
        if c == ord("#"):
            skip = True
            continue
        if c == 0x0A:
            if column == 0:
                continue
            out.append(0)
            column = 0
            continue
        out.append(c)
        column += 1
    while len(out) % 4:
        out.append(0)
    return bytes(out) + b"\0" * 4


def nvram_placement(ramsize: int, var_len: int):
    """(address of the vars, length token for the last RAM word) as dhdsdio_write_vars."""
    words = var_len // 4
    return ramsize - 4 - var_len, ((~words << 16) | (words & 0xFFFF)) & 0xFFFFFFFF


def is_shared_pointer(v: int, token: int, ramsize: int) -> bool:
    """dhdsdio_readshared: the firmware replaced the token with its sdpcm_shared address."""
    return bool(v) and v != token and ((~v >> 16) & 0xFFFF) != (v & 0xFFFF) and v < ramsize


def socram_size(rev: int, coreinfo: int, bankinfo=()) -> int:
    """si_socram_size; bankinfo: the per-bank values for revisions 8-11 and 13+."""
    nb, bsz, lss = (coreinfo >> 4) & 0xF, coreinfo & 0xF, (coreinfo >> 20) & 0xF
    if rev == 0:
        return 1 << (16 + bsz)
    if rev < 3:
        return (1 << (14 + bsz)) * nb
    if rev < 8 or rev == 12:
        if lss:
            nb -= 1
        size = nb * (1 << (bsz + 14))
        return size + (1 << ((lss - 1) + 14)) if lss else size
    return sum(8192 * ((b & 0x3F) + 1) for b in bankinfo[:nb])


# boot stub staging (assp-bcm21553/include/bcm21553.h BCM_WIFI_*)
STAGE_ADDR = 0x81780000
STAGE_MAGIC = 0x31504657  # "WFP1"
MAC_MAGIC = 0x31434D57  # "WMC1": words 5/6 (WLANMAC.TXT length, this) written by the stub
MAC_OFF = 0x20
MAC_MAX = 0x20
FW_OFF = 0x40
FW_MAX = 0x0006C000 - FW_OFF
NV_OFF = 0x0006C000  # nvram ends exactly at the vector page
NV_MAX = 0x00004000
VECTOR_PAGE = 0x817F0000


def stage_area(fw: bytes = b"", nv: bytes = b"", mac_text: bytes = b"") -> bytes:
    """What the boot stub writes at STAGE_ADDR (a file over its maximum stages as absent)."""
    fw = fw if len(fw) <= FW_MAX else b""
    nv = nv if len(nv) <= NV_MAX else b""
    mac_text = mac_text if len(mac_text) <= MAC_MAX else b""
    words = (STAGE_MAGIC, len(fw), sum(fw) & 0xFFFFFFFF, len(nv), sum(nv) & 0xFFFFFFFF, len(mac_text), MAC_MAGIC)
    hdr = b"".join(w.to_bytes(4, "little") for w in words).ljust(MAC_OFF, b"\0")
    hdr = (hdr + mac_text).ljust(FW_OFF, b"\0")
    return (hdr + fw).ljust(NV_OFF, b"\0") + nv


def parse_mac(text: bytes):
    """WLANMAC.TXT ("02:00:00:00:00:5A", separators optional) -> 6 bytes in normal order, or None, as
    totoro_wifi.cpp TotoroWifiStagedMac: 12 hex digits, not all zero, not multicast."""
    digits = [c for c in text.decode("latin-1") if c in "0123456789abcdefABCDEF"][:12]
    if len(digits) != 12:
        return None
    mac = bytes.fromhex("".join(digits))
    if not any(mac) or mac[0] & 1:
        return None
    return mac


def read_stage_area(area: bytes) -> dict:
    w = [int.from_bytes(area[i:i + 4], "little") for i in range(0, 28, 4)]
    if w[0] != STAGE_MAGIC:
        return {"staged": False}
    fw, nv = area[FW_OFF:FW_OFF + w[1]], area[NV_OFF:NV_OFF + w[3]]
    ok = (w[1] <= FW_MAX and len(fw) == w[1] and sum(fw) & 0xFFFFFFFF == w[2]
          and w[3] <= NV_MAX and len(nv) == w[3] and sum(nv) & 0xFFFFFFFF == w[4])
    mac = None
    if w[6] == MAC_MAGIC and 0 < w[5] <= MAC_MAX:
        mac = parse_mac(area[MAC_OFF:MAC_OFF + w[5]])
    return {"staged": True, "ok": ok, "fw": bytes(fw), "nv": bytes(nv), "mac": mac}


def power_sequence(vreg_on: bool) -> list:
    """(gpio, level, wait ms) in order: BT_VREG only if it was low (Bluetooth keeps it on)."""
    seq = [] if vreg_on else [(GPIO_BT_VREG, 1, 50)]
    return seq + [(GPIO_WL_REG_ON, 0, 10), (GPIO_WL_REG_ON, 1, 150)]


def cmd52_arg(fn: int, addr: int, write: bool = False, data: int = 0) -> int:
    return (1 << 31 if write else 0) | (fn & 7) << 28 | (addr & 0x1FFFF) << 9 | (data & 0xFF)


def cmd53_read_arg(fn: int, addr: int, count: int) -> int:
    """byte mode, incrementing address"""
    return (fn & 7) << 28 | 1 << 26 | (addr & 0x1FFFF) << 9 | (count & 0x1FF)


def sb_window(addr: int):
    """(low, mid, high) bytes for F1 0x1000A..C and the F1 offset of a 32-bit access"""
    return ((addr >> 8) & 0x80, (addr >> 16) & 0xFF, (addr >> 24) & 0xFF), (addr & SB_OFFSET_MASK) | SB_4BYTE_FLAG


def cis_manfid(cis: bytes, start: int = 0):
    """Walk CIS tuples from `start`: (manf, card) from CISTPL_MANFID (0x20), or None."""
    p, n = start, 0
    while p + 1 < len(cis) and n < 32:
        code = cis[p]
        if code == 0xFF:
            return None
        link = cis[p + 1]
        if code == 0x20 and link >= 4 and p + 5 < len(cis):
            return cis[p + 2] | cis[p + 3] << 8, cis[p + 4] | cis[p + 5] << 8
        p += 2 + link
        n += 1
    return None


def chip_id(word: int) -> dict:
    return {"chip": word & 0xFFFF, "rev": (word >> 16) & 0xF, "package": (word >> 20) & 0xF,
            "cores": (word >> 24) & 0xF, "type": (word >> 28) & 0xF}
