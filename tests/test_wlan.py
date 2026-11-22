"""wlanldd.ldd stand-in: scan-path model (s5360.wlan) and its link to the C++ sources."""

import pathlib
import re
import struct
import unittest

from s5360 import wlan

WLAN = pathlib.Path(__file__).resolve().parents[1] / "baseport" / "totoro" / "wlan"
BSSID = bytes.fromhex("001122334455")


class TestEscan(unittest.TestCase):
    def test_params_layout(self):
        p = wlan.escan_params(0x1234, mode=0, channels=[1, 6, 11])
        self.assertEqual(len(p), 72 + 6)
        self.assertEqual(struct.unpack_from("<IHH", p, 0), (1, 1, 0x1234))
        self.assertEqual(p[0x2C:0x32], b"\xff" * 6)
        self.assertEqual((p[0x32], p[0x33]), (2, 0))
        self.assertEqual(struct.unpack_from("<iiiiI", p, 0x34), (-1, -1, -1, -1, 3))
        self.assertEqual(struct.unpack_from("<HHH", p, 0x48), (0x2B01, 0x2B06, 0x2B0B))
        self.assertEqual(wlan.escan_params(1, mode=1, ssid=b"net")[0x33], 1)

    def test_scan_oid_channels(self):
        self.assertEqual(wlan.scan_channels(bytes([1, 0xFF, 0x1F])), list(range(1, 14)))
        self.assertEqual(wlan.scan_channels(bytes([0, 0xFF, 0x1F])), [])

    def test_event_mask_has_scan_events(self):
        self.assertTrue(wlan.event_bit(wlan.EVENT_MASK, wlan.EVENT_ESCAN_RESULT))
        self.assertTrue(wlan.event_bit(wlan.EVENT_MASK, wlan.EVENT_SCAN_COMPLETE))


class TestEventsAndFrames(unittest.TestCase):
    def test_event_round_trip_with_bdc_offset(self):
        bi = wlan.bss_info(BSSID, b"HomeNet", 6, -55)
        for words in (0, 2):
            ev = wlan.parse_event(wlan.event_frame(wlan.EVENT_ESCAN_RESULT, wlan.ESCAN_PARTIAL,
                                                   wlan.escan_result(7, bi), words))
            self.assertEqual(ev[:2], (wlan.EVENT_ESCAN_RESULT, wlan.ESCAN_PARTIAL))
            self.assertEqual(struct.unpack_from("<H", ev[2], 8)[0], 7)    # sync id
            self.assertEqual(ev[2][12:], bi)
        self.assertIsNone(wlan.parse_event(b"\x10\x00\x00\x00" + bytes(80)))  # BDC version 1

    def test_probe_response_for_the_engine(self):
        rates = bytes([1, 4, 0x82, 0x84, 0x8B, 0x96])
        ies = bytes([0, 7]) + b"HomeNet" + rates
        f, r = wlan.bss_to_frame(wlan.bss_info(BSSID, b"HomeNet", 6, -55, ies))
        b = wlan.parse_beacon(f)
        self.assertEqual(b["fc"], b"\x50\x00")          # probe response: one of the two the engine accepts
        self.assertEqual(b["bssid"], BSSID)
        self.assertEqual((b["ssid"], b["channel"], b["interval"]), (b"HomeNet", 6, 100))
        self.assertIn(1, b["ies"])                        # the firmware's rates IE is kept
        self.assertEqual(list(f[36:]).count(0) >= 1, True)
        self.assertEqual(r, 110)                           # 2 * (-55 + 110)
        self.assertGreaterEqual(len(f), 36)

    def test_ds_ie_kept_not_doubled_and_hidden_ssid(self):
        ies = bytes([3, 1, 11])
        f, _ = wlan.bss_to_frame(wlan.bss_info(BSSID, b"", 6, -70, ies), scan_ssid=b"Hidden")
        b = wlan.parse_beacon(f)
        self.assertEqual((b["channel"], b["ssid"]), (11, b"Hidden"))
        self.assertEqual(f.count(bytes([3, 1])), 1)

    def test_malformed_ie_tail_is_cut(self):
        ies = bytes([1, 2, 0x82, 0x84]) + bytes([0xDD, 200, 1, 2])   # vendor IE claims 200 bytes
        f, _ = wlan.bss_to_frame(wlan.bss_info(BSSID, b"x", 1, -60, ies))
        b = wlan.parse_beacon(f)
        self.assertNotIn(0xDD, b["ies"])
        self.assertEqual(b["channel"], 1)

    def test_rcpi_clamp(self):
        self.assertEqual((wlan.rcpi(-120), wlan.rcpi(-30), wlan.rcpi(20)), (0, 160, 220))

    def test_scan_completed_rule(self):
        self.assertFalse(wlan.indicate_scan_completed(True, False, 0))   # engine not re-armed yet
        self.assertFalse(wlan.indicate_scan_completed(True, True, 3))    # frames still to deliver
        self.assertTrue(wlan.indicate_scan_completed(True, True, 0))


class TestSourcesMatchModel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fw = (WLAN / "wlanldd_fw.cpp").read_text(encoding="utf-8")
        cls.ldd = (WLAN / "wlanldd.cpp").read_text(encoding="utf-8")
        cls.hdr = (WLAN / "wlanldd.h").read_text(encoding="utf-8")

    def const(self, src, name):
        m = re.search(rf"\b{name}\s*=\s*(0x[0-9A-Fa-f]+|\d+)", src)
        self.assertIsNotNone(m, name)
        return int(m.group(1), 0)

    def test_bss_and_event_offsets(self):
        for name, key in (("KBiBssid", "bssid"), ("KBiRssi", "rssi"), ("KBiCtlCh", "ctl_ch"), ("KBiIeOffset", "ie_offset"),
                          ("KBiIeLength", "ie_length"), ("KBiSsidLen", "ssid_len"), ("KBiMinLen", "min_len")):
            self.assertEqual(self.const(self.fw, name), wlan.BI[key], name)
        for name, key in (("KEvType", "type"), ("KEvStatus", "status"), ("KEvDataLen", "datalen"), ("KEvData", "data")):
            self.assertEqual(self.const(self.fw, name), wlan.EV[key], name)
        self.assertEqual(self.const(self.fw, "KEventEscanResult"), wlan.EVENT_ESCAN_RESULT)
        self.assertEqual(self.const(self.fw, "KEscanPartial"), wlan.ESCAN_PARTIAL)

    def test_event_mask_matches(self):
        m = re.search(r"KEventMask\[16\] = \{([^}]*)\}", self.fw)
        vals = [int(v.strip(), 0) for v in m.group(1).split(",")]
        self.assertEqual(bytes(vals), wlan.EVENT_MASK)

    def test_names_block_and_completion_rule(self):
        self.assertIn('_LIT(KWlanName, "wlan")', self.ldd)
        self.assertIn('"wlan.phys"', (WLAN / "wlanpdd.cpp").read_text(encoding="utf-8"))
        self.assertEqual(self.const(self.hdr, "KBlockSize"), 0xBAB4)
        self.assertEqual(self.const(self.hdr, "KBlkRxBufs") + 30 * self.const(self.hdr, "KBufSize"), 0xBAB4)
        self.assertEqual(self.const(self.hdr, "KBufRcpi"), 0x600)
        self.assertIn("if (iScanDonePending && iRxStatus && iRxReadyCount == 0)", self.fw)
        self.assertIn("MaybeScanCompleted();", self.ldd)          # re-arming RX can release it
        self.assertIn("f[len++] = 0x50;", self.fw)                # probe response FC


if __name__ == "__main__":
    unittest.main()
