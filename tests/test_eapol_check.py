"""tools/totoro/eapol_check.py: offline check of a handset 4-way handshake (WF H lines)."""

import hashlib
import importlib.util
import pathlib
import unittest

TOOL = pathlib.Path(__file__).resolve().parents[1] / "tools" / "totoro" / "eapol_check.py"
_spec = importlib.util.spec_from_file_location("eapol_check", TOOL)
ec = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ec)

AP = bytes.fromhex("001122334455")
PHONE = bytes.fromhex("02000000005a")
SSID = b"TestNetwork"
RSN = bytes.fromhex("30140100000fac040100000fac040100000fac020000")


def key_frame(da, sa, info, nonce, key_data=b"", mic=bytes(16)):
    body = (bytes([2]) + info.to_bytes(2, "big") + (16).to_bytes(2, "big") + (1).to_bytes(8, "big") + nonce
            + bytes(16) + bytes(8) + bytes(8) + mic + len(key_data).to_bytes(2, "big") + key_data)
    eapol = bytes([2, 3]) + len(body).to_bytes(2, "big") + body
    return da + sa + b"\x88\x8e" + eapol


def handshake(passphrase):
    anonce, snonce = bytes(range(32)), bytes(range(32, 64))
    m1 = key_frame(PHONE, AP, 0x008A, anonce)
    m2 = key_frame(AP, PHONE, 0x010A, snonce, RSN)
    pmk = hashlib.pbkdf2_hmac("sha1", passphrase.encode(), SSID, 4096, 32)
    ptk = ec.prf512(pmk, b"Pairwise key expansion", min(AP, PHONE) + max(AP, PHONE) + anonce + snonce)
    mic = ec.mic_for(ptk[:16], m2[14:], 2)
    return m1, m2[:14 + 81] + mic + m2[14 + 97:]


def wf_h_lines(tag, data):
    return "".join(f"WF H: {tag} +{o}: {data[o:o + 32].hex()}\n" for o in range(0, len(data), 32))


class TestEapolCheck(unittest.TestCase):
    def test_pmk_matches_ieee_80211i_annex_h(self):
        # IEEE 802.11i-2004 H.4.1: passphrase "password", SSID "IEEE"
        self.assertEqual(hashlib.pbkdf2_hmac("sha1", b"password", b"IEEE", 4096, 32).hex(),
                         "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e")

    def test_mic_matches_only_the_right_passphrase(self):
        m1, m2 = handshake("correct horse")
        self.assertTrue(ec.check(m1, m2, SSID, "correct horse")["mic_ok"])
        self.assertFalse(ec.check(m1, m2, SSID, "wrong horse")["mic_ok"])
        self.assertFalse(ec.check(m1, m2, b"OtherNet", "correct horse")["mic_ok"])

    def test_log_round_trip(self):
        m1, m2 = handshake("pw12345678")
        text = ("noise\n" + wf_h_lines("ssid", SSID) + wf_h_lines("ie assoc", RSN)
                + f"WF H: m1 {len(m1)} bytes, m2 {len(m2)} bytes\n" + wf_h_lines("m1", m1) + wf_h_lines("m2", m2))
        log = ec.parse_log(text)
        self.assertEqual((log["ssid"], log["m1"], log["m2"], log["ie assoc"]), (SSID, m1, m2, RSN))
        r = ec.check(log["m1"], log["m2"], log["ssid"], "pw12345678")
        self.assertTrue(r["mic_ok"])
        self.assertEqual((r["aa"], r["spa"], r["m2_ie"]), (AP, PHONE, RSN))


if __name__ == "__main__":
    unittest.main()
