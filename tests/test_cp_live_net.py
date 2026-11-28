"""The modem CPU's network mapped onto the fake modem's PN_NETWORK values (s5360.cp, totoro_cp.cpp, the patch)."""

import pathlib
import re
import unittest

from s5360 import cp

REPO = pathlib.Path(__file__).resolve().parents[1]
SRC = REPO / "baseport" / "totoro" / "specific" / "totoro_cp.cpp"
PATCH = REPO / "tools" / "totoro" / "qembian-patches" / "zz-modem-live-net.patch"


class TestMapping(unittest.TestCase):
    def test_registration_states(self):
        self.assertEqual(cp.reg_isi(1), 0x00)        # home
        self.assertEqual(cp.reg_isi(5), 0x01)        # roaming
        self.assertEqual(cp.reg_isi(2), 0x04)        # searching
        for st in (0, 3, 4):
            self.assertEqual(cp.reg_isi(st), 0x03)   # none, limited, other: no service
        self.assertIsNone(cp.reg_isi(6))             # "no change" keeps the last state

    def test_plmn_from_handset_run6(self):
        # cp-1128-run6.log: REG_GSM w20/w21 = 62f2 / 20
        self.assertEqual(cp.plmn_digits(0x62F2, 0x20), "26202")
        self.assertEqual(cp.plmn_bytes(0x62F2, 0x20), bytes((0x62, 0xF2, 0x20)))

    def test_plmn_three_digit_mnc(self):
        # KRIL's source comment: raw mcc 13F0 -> 310; n1 = 0 with raw mnc 71 -> MNC 170
        self.assertEqual(cp.plmn_digits(0x1300, 0x71), "310170")
        self.assertEqual(cp.plmn_digits(0x13F0, 0x71)[:3], "310")

    def test_plmn_bytes_match_the_core_sim_plmn_layout(self):
        # the core's sim_plmn: {(mcc[1] << 4) | mcc[0], (mnc[2] or F) << 4 | mcc[2], (mnc[1] << 4) | mnc[0]}
        mcc, mnc = "262", "02"
        core = bytes(((int(mcc[1]) << 4) | int(mcc[0]), (0xF << 4) | int(mcc[2]), (int(mnc[1]) << 4) | int(mnc[0])))
        self.assertEqual(cp.plmn_bytes(0x62F2, 0x20), core)

    def test_operator_name(self):
        self.assertEqual(cp.numeric_name(0x62F2, 0x20), "262 02")
        self.assertEqual(cp.numeric_name(0x1300, 0x71), "310 170")
        self.assertEqual(cp.name_from_plmn_name_rsp(0, b"Vodafone.de"), "Vodafone.de")
        self.assertEqual(cp.name_from_plmn_name_rsp(0x80, "Telekom".encode("utf-16-be")), "Telekom")
        self.assertEqual(cp.name_from_plmn_name_rsp(0, b"A" * 40), "A" * 16)

    def test_unknown_rxlev_keeps_the_last_level(self):
        # Regression (2026-11-28, cp-1128-run12.log): a momentary RXLEV 0xFF ("not measured") from the RX level poll
        # or an RSSI indication became 0 %: NET_RSSI_IND 00 00 at 236 s, the bars vanished until the next update
        src = SRC.read_text(encoding="utf-8")
        self.assertIn("Be(data + 4 * 16) <= 63)", src)
        self.assertIn("RadioStep == ERsRxLevel && st.iW15 <= 63", src)
        self.assertNotIn("st.iW15 == 0xFF))", src)

    def test_rssi(self):
        self.assertEqual(cp.rssi(54), (85, 56))      # run6: RXLEV 0x36, about -56 dBm
        self.assertEqual(cp.rssi(0xFF), (0, 0))      # unknown
        self.assertEqual(cp.rssi(63), (100, 47))
        self.assertEqual(cp.rssi(0), (0, 110))
        self.assertEqual(cp.bars(cp.rssi(54)[0]), 6)
        self.assertEqual(cp.bars(100), 7)
        self.assertEqual(cp.bars(0), 0)


class TestSourceMatchesModel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = SRC.read_text(encoding="utf-8")

    def test_formulas(self):
        self.assertIn("NetRxLev * 100 / 63", self.src)
        self.assertIn("110 - NetRxLev", self.src)
        self.assertIn("NetPlmn[0] = (TUint8)(aMcc >> 8);", self.src)
        self.assertIn("NetPlmn[2] = (TUint8)aMnc;", self.src)

    def test_state_table(self):
        body = re.search(r"static void NetRegUpdate\(.*?\n\t\}", self.src, re.S).group(0)
        for state, isi in ((1, 0x00), (5, 0x01), (2, 0x04)):
            self.assertRegex(body, r"case %d: NetReg = 0x%02X;" % (state, isi))
        self.assertIn("case 6: return;", body)


class TestPatch(unittest.TestCase):
    def test_patch_sorts_last_and_touches_only_the_core(self):
        names = sorted(p.name for p in PATCH.parent.glob("*.patch"))
        self.assertEqual(names[-1], PATCH.name)      # applied after every other patch it was made against
        files = re.findall(r"^\+\+\+ b/(\S+)", PATCH.read_text(encoding="utf-8"), re.M)
        self.assertEqual(sorted(files), ["src/qemu-syborg/hw/arm/syborg_modem_core.c",
                                         "src/qemu-syborg/hw/arm/syborg_modem_core.h"])

    def test_registered_reg_status_has_a_12_byte_reg_info_common(self):
        # Regression (2026-11-28, cp-1128-run10/11.log): the first NET_REG_STATUS_IND (0A 02) with a registered status
        # killed the 5800's CTelServer 36 ms later with "IsiMessage OFFSET Invalid". For status 00/01 its nokiatsy
        # reads NET_REG_INFO_COMMON (sub-block 00) sb+4 and sb+7 = operator name length n and then GetData(sb+8, 2n)
        # unchecked (0x80998708..24). With a 4-byte sub-block 00, sb+7 was the LAC's low byte (0x34): 104 bytes asked
        # of a 52-byte message. Sub-block 00 is 12 bytes with n = 0 now; 09 follows it.
        text = PATCH.read_text(encoding="utf-8")
        self.assertIn("+    const int l00 = (8 + 2 * nl + 4 + 3) & ~3;", text)       # 12 bytes with no name
        self.assertIn("+    uint8_t b[2 + 48 + 0x24] = { 0x00, 0x02, 0x00, (uint8_t)l00, 0x00, 0x02 };", text)
        self.assertIn("+    b[2 + 7] = nl;", text)
        self.assertIn("+    uint8_t *g = b + 2 + l00;", text)
        self.assertIn("+    g[0] = 0x09; g[1] = 0x24;", text)
        self.assertIn("+    const int nl = live && n.name_len <= 16 ? n.name_len : 0;", text)
        # the old fixed indices (sub-block 09 at b[6]) must not survive in the live overrides
        added = [l for l in text.splitlines() if l.startswith("+")]
        self.assertFalse([l for l in added if re.search(r"\bb\[(8|10|14)\] = n\.", l)])
        self.assertFalse([l for l in added if "uint8_t d[32];" in l or "uint8_t d[48];" in l])
        sizes = [int(m) for m in re.findall(r"^\+\s+uint8_t d\[(\d+)\];", text, re.M)]
        longest = 2 + ((8 + 2 * 16 + 4 + 3) & ~3) + 0x24              # a 16-character name
        self.assertTrue(sizes and all(n >= longest for n in sizes), (sizes, longest))

    def test_reg_status_layout_model(self):
        # the bytes the 5800 TSY reads for a registered status: sb00+7 (name length) must be 0, sb09 after it
        lac, ci, plmn = 0x0134, 0x73F3, bytes((0x62, 0xF2, 0x20))
        sb00 = bytes((0x00, 0x0C, 0x01, 0x02)) + bytes(8)
        sb09 = bytes((0x09, 0x24, lac >> 8, lac & 0xFF)) + ci.to_bytes(4, "big") + plmn + bytes(0x24 - 11)
        payload = bytes((0x00, 0x02)) + sb00 + sb09
        msg = bytes(10) + payload
        sb = 12                                          # sub-block 00 at message offset 12
        n = msg[sb + 7]
        self.assertEqual(n, 0)
        self.assertLessEqual(sb + 8 + 2 * n, len(msg))
        self.assertEqual(msg[sb + 12], 0x09)             # 09 right after the 12-byte 00
        self.assertLessEqual(sb + 12 + 0x14, len(msg) - 1)   # 09 read up to sb+0x14
        self.assertEqual(len(payload), 50)

    def test_reg_status_layout_with_a_name(self):
        name = "Vodafone.de"
        nl = len(name)
        l00 = (8 + 2 * nl + 4 + 3) & ~3
        sb00 = bytes((0x00, l00, 0x01, 0x02, 0, 0, 0, nl)) + name.encode("utf-16-be")
        sb00 += bytes(l00 - len(sb00))
        msg = bytes(10) + bytes((0x00, 0x02)) + sb00 + bytes((0x09, 0x24)) + bytes(0x22)
        sb = 12
        n = msg[sb + 7]
        self.assertEqual(msg[sb + 8:sb + 8 + 2 * n].decode("utf-16-be"), name)   # what GetData(sb+8, 2n) gets
        self.assertEqual(l00 % 4, 0)
        self.assertGreaterEqual(l00, 8 + 2 * n)
        self.assertEqual(msg[sb + l00], 0x09)

    def test_registration_is_refreshed_for_late_notify_requests(self):
        # Regression (2026-11-28, cp-1128-run13/15.log; QEMU 5800 with the virtual SIM): Settings froze on exit and
        # "cell info display" lagged: CbsServer waited on SatServer, which waits for ETel 20092
        # (NotifyNetworkRegistrationStatusChange) to complete with Home/Roaming. nokiatsy completes it on every
        # 0A 01/02 with sub-block 00, but only for a notify already pending; the fake sent 0A 02 only on a change,
        # before SatServer armed its notify. The registration now goes out every 15th net_fire (30 s).
        text = PATCH.read_text(encoding="utf-8")
        self.assertIn("+    bool refresh = (++s->net_ticks % 15) == 0;", text)
        self.assertRegex(text, r"\+    bool reg = !s->net_sent_valid \|\| refresh \|\|")
        self.assertIn("+    uint32_t net_ticks;", text)

    def test_live_hook_stays_out_of_dtmf_context(self):
        # Regression (2026-11-28): live_net first went at the tail of SybModemHost, right after the snd_beep line that
        # modem-dtmf.patch adds; that changed dtmf's context, hybrid.py's reverse dry run no longer saw dtmf as
        # applied, re-applied it and failed, and the image was not rebuilt. The hook lives in SyborgModemState.
        text = PATCH.read_text(encoding="utf-8")
        self.assertNotIn("} SybModemHost;", "".join(l for l in text.splitlines(True) if l.startswith(("+", "-"))))
        self.assertRegex(text, r"\+    bool \(\*live_net\)\(void \*ctx, SybModemLiveNet \*n\);")
        dtmf = (PATCH.parent / "modem-dtmf.patch").read_text(encoding="utf-8")
        hunk = dtmf[dtmf.index("syborg_modem_core.h"):]
        hunk = hunk[:hunk.index("\n--- a/")]
        for line in hunk.splitlines()[3:]:             # dtmf's header context must survive our patch unchanged
            if line.startswith(" ") and line.strip():
                self.assertNotIn("-" + line[1:] + "\n", text)

    def test_net_settings_and_rf_on_patch(self):
        mns = (PATCH.parent / "modem-net-settings.patch").read_text(encoding="utf-8")
        self.assertIn("case 0x21:", mns)
        self.assertIn("case 0xbe:", mns)
        self.assertIn("case 0x0e:", mns)
        self.assertIn("case 0x16:", mns)

    def test_ussd_hooks_in_patch_and_cp(self):
        text = PATCH.read_text(encoding="utf-8")
        self.assertIn("s->ussd_send", text)
        self.assertIn("s->ussd_take", text)
        src = SRC.read_text(encoding="utf-8")
        self.assertIn("KMsgUssdConnect = 0x3B22", src)
        self.assertIn("TotoroCpUssdSend", src)
        self.assertIn("TotoroCpUssdTake", src)


if __name__ == "__main__":
    unittest.main()
