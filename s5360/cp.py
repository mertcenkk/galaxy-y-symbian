"""The BCM21553 modem CPU (CP) as seen through CAPI2, mapped onto the fake modem's ISI PN_NETWORK values.

Model of baseport/totoro/specific/totoro_cp.cpp (NetRegUpdate, TotoroCpNetState); spec in docs/drivers/cp-ipc.md.
"""

# MSG_REG_GSM_IND gsm state -> ISI NET_REG_STATUS (00 home, 01 roaming, 03 no service, 04 searching)
_REG = {1: 0x00, 5: 0x01, 2: 0x04}
NO_CHANGE = 6


def reg_isi(cp_state: int):
    """ISI registration status for a CP state, or None for 'no change' (6)."""
    if cp_state == NO_CHANGE:
        return None
    return _REG.get(cp_state, 0x03)


def plmn_bytes(raw_mcc: int, raw_mnc: int) -> bytes:
    """The CP's raw MCC/MNC words are already the 3GPP BCD bytes ISI carries (the core's sim_plmn layout)."""
    return bytes(((raw_mcc >> 8) & 0xFF, raw_mcc & 0xFF, raw_mnc & 0xFF))


def plmn_digits(raw_mcc: int, raw_mnc: int) -> str:
    """'MCCMNC' as KRIL prints it: MCC = nibbles n2 n3 n0 of raw mcc (n3 top); n1 = MNC digit 3 (F: 2 digits);
    MNC digits 1/2 = low/high nibble of raw mnc. (KRIL's North-American 3-digit exception is not modelled.)"""
    n = [(raw_mcc >> s) & 0xF for s in (0, 4, 8, 12)]
    mcc = '%d%d%d' % (n[2], n[3], n[0])
    mnc = '%d%d' % (raw_mnc & 0xF, (raw_mnc >> 4) & 0xF)
    if n[1] != 0xF:
        mnc += '%d' % n[1]
    return mcc + mnc


def numeric_name(raw_mcc: int, raw_mnc: int) -> str:
    """The operator text when the CP has no name (totoro_cp.cpp NumericName): 'MCC MNC'."""
    d = plmn_digits(raw_mcc, raw_mnc)
    return d[:3] + ' ' + d[3:]


def name_from_plmn_name_rsp(coding: int, raw: bytes) -> str:
    """MSG_MS_PLMN_NAME_RSP long name: coding 0 GSM alphabet (plain ASCII letters), 0x80..0x82 UCS-2 (big-endian:
    every second byte); printable characters only, at most 16 (totoro_cp.cpp NameResponse)."""
    ucs2 = 0x80 <= coding <= 0x82
    chars = raw[1::2] if ucs2 else raw
    return ''.join(chr(c) for c in chars if 0x20 <= c < 0x7F)[:16]


def rssi(rxlev: int):
    """RXLEV (0..63, 0xFF unknown) -> (percent, minus dBm) for NET_RSSI_CURRENT."""
    if rxlev > 63:
        return 0, 0
    return rxlev * 100 // 63, 110 - rxlev


def bars(pct: int) -> int:
    """The 5800/N95 NOKIATSY's bars from the percent (n95-isc-isi-protocol-2.md 3.1.2)."""
    return max(0, (pct * 8 - 1) // 100)
