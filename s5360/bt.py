"""BCM4330 Bluetooth phase 1: host model of baseport/totoro/specific/totoro_bt.cpp.

Power sequence (bcm_rfkill.c), UART-B divisor (clock-21553.c), H4 HCI framing,
Command Complete parsing and the breadcrumb word 53 packing.
"""

from dataclasses import dataclass

from .hw import GPIO_BT_N_RESET, GPIO_BT_VREG, PHYS

UART_B = PHYS["uart_b"]
UART_PLL_HZ = 156_000_000
BT_BAUD = 115_200
IOCR3_UARTB_OFF = 0x1000  # 8250.c uart_syscfg_mask[1]

OP_RESET = 0x0C03
OP_READ_LOCAL_NAME = 0x0C14
OP_READ_LOCAL_VERSION = 0x1001
OP_READ_BD_ADDR = 0x1009
MANUFACTURER_BROADCOM = 0x000F

OP_DOWNLOAD_MINIDRIVER = 0xFC2E
OP_WRITE_RAM = 0xFC4C
OP_LAUNCH_RAM = 0xFC4E
OP_WRITE_BD_ADDR = 0xFC01

# boot stub staging (assp-bcm21553/include/bcm21553.h BCM_BT_PATCH_*)
PATCH_ADDR = 0x81700000
PATCH_MAGIC = 0x31505442  # "BTP1"
PATCH_ADDR_OFF = 0x10
PATCH_ADDR_MAX = 0x20
PATCH_DATA_OFF = 0x40
PATCH_DATA_MAX = 0x00080000 - PATCH_DATA_OFF
WIFI_STAGE = 0x81780000  # s5360.wifi STAGE_ADDR: the Wi-Fi staging follows the Bluetooth area
VECTOR_PAGE = 0x817F0000

CRUMB_BT = 53
CRUMB_MAGIC = 0xB7
STAGES = ("none", "mapped", "powered", "uart", "reset", "patched", "version", "addr", "name")
ERRORS = ("none", "map", "uart-power", "timeout", "status", "short", "patch")


def power_sequence(on: bool) -> list:
    """(gpio, level) writes in order; N_RESET goes low first both ways."""
    seq = [(GPIO_BT_N_RESET, 0)]
    if on:
        seq += [(GPIO_BT_VREG, 1), (GPIO_BT_N_RESET, 1)]
    else:
        seq += [(GPIO_BT_VREG, 0)]
    return seq


def uart_divisor(n: int, m: int, baud: int = BT_BAUD) -> int:
    if not n or not m or not baud:
        return 0
    clk = (UART_PLL_HZ // m) * n
    return (clk + 8 * baud) // (16 * baud)


def hci_command(opcode: int, params: bytes = b"") -> bytes:
    return bytes([0x01, opcode & 0xFF, opcode >> 8, len(params)]) + params


@dataclass
class CommandComplete:
    opcode: int
    status: int
    ret: bytes  # return parameters, status first


def parse_command_complete(stream: bytes, opcode: int):
    """First Command Complete for `opcode` in an H4 byte stream (skips noise and other events)."""
    i = 0
    while i < len(stream):
        if stream[i] != 0x04:
            i += 1
            continue
        if i + 3 > len(stream):
            return None
        code, plen = stream[i + 1], stream[i + 2]
        p = stream[i + 3:i + 3 + plen]
        if len(p) < plen:
            return None
        i += 3 + plen
        if code == 0x0E and plen >= 4 and (p[1] | p[2] << 8) == opcode:
            return CommandComplete(opcode, p[3], bytes(p[3:]))
    return None


def parse_version(ret: bytes) -> dict:
    return {
        "hci_version": ret[1],
        "hci_revision": ret[2] | ret[3] << 8,
        "lmp_version": ret[4],
        "manufacturer": ret[5] | ret[6] << 8,
        "lmp_subversion": ret[7] | ret[8] << 8,
    }


def parse_bd_addr(ret: bytes) -> str:
    return ":".join(f"{b:02x}" for b in reversed(ret[1:7]))


def hcd_records(hcd: bytes) -> list:
    """(opcode, params) per HCD record; ValueError on a truncated file (nothing is sent then)."""
    out, off = [], 0
    while off < len(hcd):
        if off + 3 > len(hcd) or off + 3 + hcd[off + 2] > len(hcd):
            raise ValueError(f"record {len(out)} truncated at {off}")
        plen = hcd[off + 2]
        out.append((hcd[off] | hcd[off + 1] << 8, bytes(hcd[off + 3:off + 3 + plen])))
        off += 3 + plen
    return out


def patchram_commands(hcd: bytes) -> list:
    """Every H4 command the probe sends for a patch, in order (before the post-patch HCI_Reset)."""
    return [hci_command(OP_DOWNLOAD_MINIDRIVER)] + [hci_command(op, p) for op, p in hcd_records(hcd)]


def parse_bd_addr_text(text: bytes):
    """BTADDR.TXT ("00:11:22:AA:BB:CC", separators optional) -> 6 bytes in HCI (little-endian) order."""
    digits = [c for c in text.decode("ascii", "replace") if c in "0123456789abcdefABCDEF"]
    if len(digits) < 12:
        return None
    be = bytes(int("".join(digits[i:i + 2]), 16) for i in range(0, 12, 2))
    return be[::-1]


def stage_area(hcd: bytes = b"", addr_text: bytes = b"") -> bytes:
    """What the boot stub writes at PATCH_ADDR (header, address text, HCD)."""
    if len(hcd) > PATCH_DATA_MAX or len(addr_text) > PATCH_ADDR_MAX:
        hcd = hcd if len(hcd) <= PATCH_DATA_MAX else b""
        addr_text = addr_text if len(addr_text) <= PATCH_ADDR_MAX else b""
    hdr = b"".join(x.to_bytes(4, "little") for x in (PATCH_MAGIC, len(hcd), sum(hcd) & 0xFFFFFFFF, len(addr_text)))
    return hdr + addr_text.ljust(PATCH_DATA_OFF - PATCH_ADDR_OFF, b"\0") + hcd


def read_stage_area(area: bytes) -> dict:
    """The kernel's view: valid only with the magic and a matching sum."""
    w = [int.from_bytes(area[i:i + 4], "little") for i in range(0, 16, 4)]
    if w[0] != PATCH_MAGIC:
        return {"patch": "none"}
    hcd = area[PATCH_DATA_OFF:PATCH_DATA_OFF + w[1]]
    if w[1] > PATCH_DATA_MAX or len(hcd) != w[1] or sum(hcd) & 0xFFFFFFFF != w[2]:
        return {"patch": "bad"}
    addr = parse_bd_addr_text(area[PATCH_ADDR_OFF:PATCH_ADDR_OFF + w[3]]) if 0 < w[3] <= PATCH_ADDR_MAX else None
    return {"patch": "staged" if w[1] else "none", "hcd": bytes(hcd), "addr": addr}


# ---- BC02.LDD stand-in (baseport/totoro/bt/bc02ldd.cpp): what Hci.dll sees ----------------------
H4P_MAN_ID = 0x04  # BCM2048 in Nokia H4+
H4P_VER_ID = 0x12  # A1
MAX_PACKET = 1100


def h4_split(stream: bytes):
    """Chip bytes -> (packets, bad bytes skipped, leftover partial packet). Types 2/3/4 only."""
    out, bad, i = [], 0, 0
    while i < len(stream):
        t = stream[i]
        hdr = {2: 5, 3: 4, 4: 3}.get(t)
        if hdr is None:
            bad += 1
            i += 1
            continue
        if i + hdr > len(stream):
            break
        p = stream[i:]
        total = 5 + (p[3] | p[4] << 8) if t == 2 else 4 + p[3] if t == 3 else 3 + p[2]
        if total > MAX_PACKET:
            bad += 1
            i += hdr
            continue
        if i + total > len(stream):
            break
        out.append(bytes(stream[i:i + total]))
        i += total
    return out, bad, bytes(stream[i:])


def is_vendor(opcode: int) -> bool:
    return opcode >> 10 == 0x3F


def ldd_host_packet(pkt: bytes):
    """What the LDD does with one Hci.dll write: ('reply', packet) answered locally, or ('chip', bytes)."""
    t = pkt[0]
    if t == 6:
        g = lambda i, d=0: pkt[i] if len(pkt) > i else d  # noqa: E731
        return "reply", bytes([0x06, 0x0C, 0x20, g(3), g(4), 0, 0, g(7, ord("L")), g(8), g(9), 0, 0,
                               H4P_MAN_ID, H4P_VER_ID])
    if t == 7:
        return "reply", bytes([0x07, 0x02, 0xCC, 0x00])
    if t == 1:
        op = pkt[1] | pkt[2] << 8
        if is_vendor(op):
            return "reply", bytes([0x04, 0x0E, 0x04, 0x01, op & 0xFF, op >> 8, 0x00])
        return "chip", pkt
    if t in (2, 3):
        return "chip", pkt
    return "drop", b""


BT_HISTORY = 64
_STATUS_EVENTS = {0x03, 0x05, 0x06, 0x07, 0x08, 0x0B, 0x0C, 0x1C, 0x1D}
_DETAIL = {0x05: (3, 4), 0x08: (3, 4), 0x18: (22, 23), 0x04: (9, 10), 0x03: (9, 10)}  # code: (index, min len)


def event_item(pkt: bytes) -> int:
    """The LDD's history word for an H4 event (bc02ldd.cpp EventItem)."""
    code, p = pkt[1], pkt[3:]
    if code == 0x0E and len(p) >= 3:
        low = p[1] | p[2] << 8
    elif code == 0x0F and len(p) >= 4:
        low = p[2] | p[3] << 8
    else:
        idx, need = _DETAIL.get(code, (None, 0))
        detail = p[idx] if idx is not None and len(p) >= need else 0
        status = p[0] if p and code in _STATUS_EVENTS else 0
        low = status << 8 | detail
    return 0x04 << 24 | code << 16 | low


def history_text(item: int) -> str:
    """As TotoroBtReport prints it: C/V + opcode, E + code + low 16 bits, N, A."""
    k = item >> 24
    tag = {1: "C", 2: "V", 4: "E", 6: "N", 7: "A"}.get(k, "?")
    return tag + (f"{item & 0xFFFFFF:06x}" if k == 4 else f"{item & 0xFFFF:04x}")


def neg_ack_ids(reply: bytes):
    """Hci.dll's view of a negotiation reply (0x804e3f54): payload[0] 0x20, 12 bytes, man/ver at 10/11."""
    payload = reply[2:2 + reply[1]]
    if reply[0] != 6 or len(payload) != 12 or payload[0] != 0x20:
        return None
    return payload[10], payload[11]


def crumb_pack(stage: int, error: int, manufacturer: int) -> int:
    return CRUMB_MAGIC << 24 | stage << 16 | error << 12 | (manufacturer & 0xFFF)


def crumb_unpack(word: int) -> dict:
    if word >> 24 != CRUMB_MAGIC:
        return {"valid": False}
    return {
        "valid": True,
        "stage": STAGES[(word >> 16) & 0xFF],
        "error": ERRORS[(word >> 12) & 0xF],
        "manufacturer": word & 0xFFF,
    }
