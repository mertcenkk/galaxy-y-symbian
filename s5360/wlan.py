"""wlanldd.ldd stand-in: host model of baseport/totoro/wlan/wlanldd_fw.cpp (scan path).

escan request bytes, event frame parsing (BDC + bcm_event), wl_bss_info v109 -> 802.11 probe response for the
5800 engine, RCPI, and the scan-completed ordering rule. Layouts: docs/drivers/bcm4330-scan.md.
"""

import struct

WLC_SET_VAR = 263
EVENT_SCAN_COMPLETE, EVENT_ESCAN_RESULT = 26, 69
ESCAN_PARTIAL, ESCAN_SUCCESS, ESCAN_ABORT = 8, 0, 4
ETHERTYPE_BRCM = 0x886C
EVENT_MASK = bytes([0x6B, 0x1F, 0xBF, 0x04, 0x10, 0x40, 0x00, 0x00, 0x20, 0x00, 0x60]) + bytes(5)
BI = {"version": 0x00, "length": 0x04, "bssid": 0x08, "beacon_period": 0x0E, "capability": 0x10,
      "ssid_len": 0x12, "ssid": 0x13, "chanspec": 0x48, "rssi": 0x4E, "ctl_ch": 0x58,
      "ie_offset": 0x74, "ie_length": 0x78, "min_len": 0x7C}
EV = {"ether_type": 12, "version": 24, "type": 28, "status": 32, "datalen": 44, "data": 72}
IND_SCAN_COMPLETED = 11
FRAME_DOT11 = 2
BUF_DATA_MAX = 1514


def event_bit(mask: bytes, event: int) -> bool:
    return bool(mask[event >> 3] & (1 << (event & 7)))


def escan_params(sync_id: int, mode: int = 0, ssid: bytes = b"", channels=()) -> bytes:
    """wl_escan_params_t (version 1, action START) + wl_scan_params_t, naturally aligned."""
    p = bytearray(72 + 2 * len(channels))
    struct.pack_into("<IHH", p, 0, 1, 1, sync_id)
    struct.pack_into("<I", p, 8, len(ssid))
    p[12:12 + len(ssid)] = ssid
    p[0x2C:0x32] = b"\xff" * 6
    p[0x32], p[0x33] = 2, 1 if mode == 1 else 0
    struct.pack_into("<iiiiI", p, 0x34, -1, -1, -1, -1, len(channels))
    for i, ch in enumerate(channels):
        struct.pack_into("<H", p, 0x48 + 2 * i, 0x2B00 | ch)
    return bytes(p)


def scan_channels(chanset: bytes):
    """the Scan OID's channel set (+0x30): byte 0 bit 0 = 2.4 GHz, bytes 1-2 bitmap, bit n-1 = channel n"""
    if not chanset[0] & 1:
        return []
    bits = chanset[1] | chanset[2] << 8
    return [ch for ch in range(1, 15) if bits & (1 << (ch - 1))]


def rcpi(rssi_dbm: int) -> int:
    return max(0, min(220, 2 * (rssi_dbm + 110)))


def bss_info(bssid: bytes, ssid: bytes, channel: int, rssi: int, ies: bytes = b"",
             beacon_period: int = 100, capability: int = 0x0411, version: int = 109) -> bytes:
    """a synthetic wl_bss_info v109 (128-byte fixed part, IEs after it)"""
    b = bytearray(128)
    struct.pack_into("<II", b, 0, version, 128 + len(ies))
    b[0x08:0x0E] = bssid
    struct.pack_into("<HH", b, 0x0E, beacon_period, capability)
    b[0x12] = len(ssid)
    b[0x13:0x13 + len(ssid)] = ssid
    struct.pack_into("<H", b, 0x48, 0x2B00 | channel)
    struct.pack_into("<h", b, 0x4E, rssi)
    b[0x58] = channel
    struct.pack_into("<H", b, 0x74, 128)        # ie_offset (u16)
    struct.pack_into("<I", b, 0x78, len(ies))   # ie_length (u32, naturally aligned: not at 0x76)
    return bytes(b) + ies


def event_frame(event: int, status: int, data: bytes, bdc_offset_words: int = 0) -> bytes:
    """channel-1 payload: BDC header, Ethernet header, bcmeth, wl_event_msg_t v2 (big-endian), data"""
    bdc = bytes([0x20, 0, 0, bdc_offset_words]) + bytes(4 * bdc_offset_words)
    eth = b"\xff" * 6 + b"\x00\x11\x22\x33\x44\x55" + struct.pack(">H", ETHERTYPE_BRCM)
    bcmeth = struct.pack(">HHB3sH", 0x8001, 0, 0, b"\x00\x10\x18", 1)
    msg = struct.pack(">HHIIIII6s16sBB", 2, 0, event, status, 0, 0, len(data), bytes(6), bytes(16), 0, 0)
    return bdc + eth + bcmeth + msg + data


def escan_result(sync_id: int, bi: bytes) -> bytes:
    return struct.pack("<IIHH", 12 + len(bi), 109, sync_id, 1) + bi


def parse_event(payload: bytes):
    """(type, status, data) of a channel-1 payload, or None (bad BDC version / not a Broadcom event)"""
    if len(payload) < 4 or payload[0] >> 4 != 2:
        return None
    e = payload[4 + 4 * payload[3]:]
    if len(e) < EV["data"] or struct.unpack_from(">H", e, EV["ether_type"])[0] != ETHERTYPE_BRCM:
        return None
    etype, status = struct.unpack_from(">II", e, EV["type"])
    dlen = min(struct.unpack_from(">I", e, EV["datalen"])[0], len(e) - EV["data"])
    return etype, status, e[EV["data"]:EV["data"] + dlen]


def bss_to_frame(bi: bytes, scan_ssid: bytes = b""):
    """wl_bss_info -> (802.11 probe response, RCPI), as ScanResult; None if malformed"""
    length = struct.unpack_from("<I", bi, BI["length"])[0]
    if length < BI["min_len"] or length > len(bi):
        return None
    bssid = bi[BI["bssid"]:BI["bssid"] + 6]
    ch = bi[BI["ctl_ch"]] or bi[BI["chanspec"]]
    rssi = struct.unpack_from("<h", bi, BI["rssi"])[0]
    f = bytearray(b"\x50\x00\x00\x00" + b"\xff" * 6 + bssid + bssid + b"\x00\x00" + bytes(8))
    f += bi[BI["beacon_period"]:BI["beacon_period"] + 2] + bi[BI["capability"]:BI["capability"] + 2]
    ssid = bi[BI["ssid"]:BI["ssid"] + min(bi[BI["ssid_len"]], 32)]
    if not ssid and scan_ssid:
        ssid = scan_ssid
    f += bytes([0, len(ssid)]) + ssid
    ie_off, ie_len = struct.unpack_from("<H", bi, BI["ie_offset"])[0], struct.unpack_from("<I", bi, BI["ie_length"])[0]
    have_ds = False
    if ie_off >= BI["min_len"] and ie_off + ie_len <= length:
        ie, o = bi[ie_off:ie_off + ie_len], 0
        while o + 2 <= len(ie):
            iid, ln = ie[o], ie[o + 1]
            if o + 2 + ln > len(ie) or len(f) + 2 + ln > BUF_DATA_MAX - 3:
                break
            if iid != 0:
                have_ds |= iid == 3 and ln == 1
                f += ie[o:o + 2 + ln]
            o += 2 + ln
    if not have_ds:
        f += bytes([3, 1, ch])
    return bytes(f), rcpi(rssi)


def parse_beacon(frame: bytes) -> dict:
    """what the 5800 engine reads back: FC, BSSID (addr3), interval, capability, IEs"""
    ies, o = {}, 36
    while o + 2 <= len(frame) and o + 2 + frame[o + 1] <= len(frame):
        ies.setdefault(frame[o], frame[o + 2:o + 2 + frame[o + 1]])
        o += 2 + frame[o + 1]
    return {"fc": frame[0:2], "bssid": frame[16:22], "interval": struct.unpack_from("<H", frame, 32)[0],
            "capability": struct.unpack_from("<H", frame, 34)[0], "ssid": ies.get(0), "channel": ies.get(3, b"\0")[0],
            "ies": ies}


def indicate_scan_completed(done_pending: bool, rx_armed: bool, frames_waiting: int) -> bool:
    """MaybeScanCompleted: 11 only once the engine re-armed RX with nothing left to deliver"""
    return done_pending and rx_armed and frames_waiting == 0
