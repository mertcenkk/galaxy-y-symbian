"""BCM4330 Wi-Fi phase 1 model (s5360.wifi) and its link to totoro_wifi.cpp."""

import pathlib
import re
import unittest

from s5360 import wifi

SRC = pathlib.Path(__file__).resolve().parents[1] / "baseport" / "totoro" / "specific" / "totoro_wifi.cpp"


class TestWifiModel(unittest.TestCase):
    def test_power_order(self):
        self.assertEqual(wifi.power_sequence(True), [(24, 0, 10), (24, 1, 150)])
        self.assertEqual(wifi.power_sequence(False)[0], (21, 1, 50))

    def test_cmd52(self):
        # read CCCR 0x09 (CIS pointer), write F1 ChipClockCSR = 0x28
        self.assertEqual(wifi.cmd52_arg(0, 0x09), 0x00001200)
        self.assertEqual(wifi.cmd52_arg(1, wifi.F1_CHIPCLKCSR, True, 0x28), (1 << 31) | (1 << 28) | (0x1000E << 9) | 0x28)

    def test_chip_id_window_and_cmd53(self):
        (lo, mid, hi), off = wifi.sb_window(wifi.SI_ENUM_BASE)
        self.assertEqual((lo, mid, hi, off), (0x00, 0x00, 0x18, 0x8000))
        self.assertEqual(wifi.cmd53_read_arg(1, off, 4), (1 << 28) | (1 << 26) | (0x8000 << 9) | 4)

    def test_cis_walk(self):
        cis = bytes.fromhex("21020c00" "2004d0023043" "ff")  # FUNCID, MANFID 02d0/4330 (LE), END
        self.assertEqual(wifi.cis_manfid(cis), (0x02D0, 0x4330))
        self.assertIsNone(wifi.cis_manfid(bytes.fromhex("21020c00ff")))

    def test_chip_id_decode(self):
        self.assertEqual(wifi.chip_id(wifi.HANDSET_CHIP_ID),
                         {"chip": 0x4330, "rev": 3, "package": 4, "cores": 6, "type": 1})


class TestPhase2Model(unittest.TestCase):
    def test_nvram_processing(self):
        text = b"# comment\r\n\r\nboardtype=0x0f\r\n#x\r\nsromrev=3\r\n"
        out = wifi.process_nvram(text)
        # 15 + 10 = 25 bytes, padded to 28, then the 4-byte terminator
        self.assertEqual(out, b"boardtype=0x0f\0sromrev=3\0" + b"\0" * 3 + b"\0" * 4)
        self.assertEqual(len(out) % 4, 0)

    def test_spec_worked_example(self):
        # docs/drivers/bcm4330-download.md section 5: 732 processed bytes -> 736, RAM 0x48000
        addr, token = wifi.nvram_placement(0x48000, 732 + 4)
        self.assertEqual((addr, token), (0x47D1C, 0xFF4700B8))
        self.assertFalse(wifi.is_shared_pointer(token, token, 0x48000))
        self.assertFalse(wifi.is_shared_pointer(0, token, 0x48000))
        self.assertTrue(wifi.is_shared_pointer(0x3F4A0, token, 0x48000))

    def test_socram_size(self):
        # rev 3..7/12 with lss: (nb - 1) banks of 2^(bsz+14) plus 2^(lss-1+14)
        self.assertEqual(wifi.socram_size(4, (1 << 20) | (5 << 4) | 1), 4 * 0x8000 + 0x4000)
        self.assertEqual(wifi.socram_size(8, 3 << 4, [7, 7, 15, 0]), 8192 * (8 + 8 + 16))

    def test_handset_nvram_if_present(self):
        p = SRC.parents[3] / "rom" / "donor" / "nvram.txt"
        if not p.exists():
            self.skipTest("rom/donor/nvram.txt (gitignored) not present")
        self.assertEqual(len(wifi.process_nvram(p.read_bytes())), 736)


class TestPhase2bModel(unittest.TestCase):
    def test_ver_request_matches_spec(self):
        req = wifi.ver_request()
        self.assertEqual(len(req), 288)
        # docs/drivers/bcm4330-download.md section 7, "Exact request"
        self.assertEqual(req[:32], bytes.fromhex("1c01e3fe0000000c00000000" "06010000" "00010000" "00000100"
                                                 "00000000" "76657200"))
        self.assertEqual(req[284:], bytes(4))
        self.assertEqual(wifi.parse_sdpcm(req), (284, 0, 0, 12, 0))

    def test_rx_header_rules(self):
        self.assertIsNone(wifi.parse_sdpcm(bytes(32)))                           # FIFO empty
        self.assertIsNone(wifi.parse_sdpcm(bytes.fromhex("1c01e3ff") + bytes(28)))  # bad check
        credit = bytes.fromhex("0c00f3ff" "05000c0c" "00080400")                 # header-only, window 8
        self.assertEqual(wifi.parse_sdpcm(credit), (12, 5, 0, 12, 8))
        self.assertTrue(wifi.credit_ok(8, 0))
        self.assertFalse(wifi.credit_ok(0, 0))
        self.assertFalse(wifi.credit_ok(0, 1))                                   # window "negative"

    def test_cdc_reply(self):
        payload = (wifi.WLC_GET_VAR.to_bytes(4, "little") + (256).to_bytes(4, "little")
                   + (1 << 16).to_bytes(4, "little") + bytes(4) + b"wl0: version 5.90.100.250\0")
        frame = bytes(12) + payload
        rid, status, err, data = wifi.parse_cdc_reply(frame, 12)
        self.assertEqual((rid, status, err), (1, 0, False))
        self.assertTrue(data.startswith(b"wl0: version"))
        bad = frame[:20] + (1 << 16 | 1).to_bytes(4, "little") + (-23 & 0xFFFFFFFF).to_bytes(4, "little") + frame[28:]
        self.assertEqual(wifi.parse_cdc_reply(bad, 12)[1:3], (-23, True))


class TestWifiStaging(unittest.TestCase):
    def test_round_trip_and_corruption(self):
        fw, nv = bytes(range(256)) * 10, b"boardtype=0x0f\nsromrev=3\n"
        area = wifi.stage_area(fw, nv)
        got = wifi.read_stage_area(area)
        self.assertTrue(got["ok"])
        self.assertEqual((got["fw"], got["nv"]), (fw, nv))
        bad = bytearray(area)
        bad[wifi.FW_OFF + 5] ^= 1
        self.assertFalse(wifi.read_stage_area(bytes(bad))["ok"])
        self.assertFalse(wifi.read_stage_area(bytes(64))["staged"])

    def test_mac_staging(self):
        # the handset's /data/misc/wifi/.nvmac.info form: 17 chars and a newline
        area = wifi.stage_area(b"fw", b"nv", b"02:00:00:00:00:5A\n")
        self.assertEqual(wifi.read_stage_area(area)["mac"], bytes.fromhex("02000000005a"))
        self.assertTrue(wifi.read_stage_area(area)["ok"])
        self.assertIsNone(wifi.read_stage_area(wifi.stage_area(b"fw", b"nv"))["mac"])
        self.assertIsNone(wifi.parse_mac(b"00:00:00:00:00:00"))     # dhd falls back on zeros too
        self.assertIsNone(wifi.parse_mac(b"01:00:5E:00:00:01"))     # multicast
        self.assertIsNone(wifi.parse_mac(b"02:00:00"))
        self.assertLessEqual(wifi.MAC_OFF + wifi.MAC_MAX, wifi.FW_OFF)
        # an older stub wrote no MAC words: whatever is there without the marker is ignored
        old = bytearray(area)
        old[24:28] = bytes(4)
        self.assertIsNone(wifi.read_stage_area(bytes(old))["mac"])

    def test_layout_fits_handset_files_and_memory(self):
        self.assertLessEqual(212209, wifi.FW_MAX)       # bcm4330_sta.bin
        self.assertLessEqual(1229, wifi.NV_MAX)         # nvram.txt
        self.assertLessEqual(wifi.STAGE_ADDR + wifi.NV_OFF + wifi.NV_MAX, wifi.VECTOR_PAGE)

    def test_stub_header_matches_model(self):
        hdr = (SRC.parents[3] / "assp-bcm21553" / "include" / "bcm21553.h").read_text(encoding="utf-8")
        for name, val in (("BCM_WIFI_STAGE_ADDR", wifi.STAGE_ADDR), ("BCM_WIFI_STAGE_MAGIC", wifi.STAGE_MAGIC),
                          ("BCM_WIFI_FW_OFF", wifi.FW_OFF), ("BCM_WIFI_NV_OFF", wifi.NV_OFF),
                          ("BCM_WIFI_NV_MAX", wifi.NV_MAX), ("BCM_WIFI_MAC_MAGIC", wifi.MAC_MAGIC),
                          ("BCM_WIFI_MAC_OFF", wifi.MAC_OFF), ("BCM_WIFI_MAC_MAX", wifi.MAC_MAX)):
            m = re.search(rf"#define {name}\s+(0x[0-9A-Fa-f]+)u", hdr)
            self.assertIsNotNone(m, name)
            self.assertEqual(int(m.group(1), 16), val, name)


class TestWifiSourceMatchesModel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.src = SRC.read_text(encoding="utf-8")

    def const(self, name):
        m = re.search(rf"\b{name}\s*=\s*(0x[0-9A-Fa-f]+|\d+)", self.src)
        self.assertIsNotNone(m, name)
        return int(m.group(1), 0)

    def test_constants(self):
        self.assertEqual(self.const("KSdio1Phys"), wifi.SDIO1)
        self.assertEqual(self.const("KF1ChipClkCsr"), wifi.F1_CHIPCLKCSR)
        self.assertEqual(self.const("KF1SbAddrLow"), wifi.F1_SBADDR_LOW)
        self.assertEqual(self.const("KClkCsrInit"), wifi.CLKCSR_INIT)
        self.assertEqual(self.const("KClkCsrAlpAvail"), wifi.CLKCSR_ALP_AVAIL)
        self.assertEqual(self.const("KSiEnumBase"), wifi.SI_ENUM_BASE)
        self.assertEqual(self.const("KBroadcomManfid"), wifi.BROADCOM_MANFID)
        self.assertEqual(self.const("KR5ErrorBits"), wifi.R5_ERROR_BITS)
        self.assertEqual(self.const("KWlRegOnGpio"), 24)
        self.assertEqual(self.const("KBtVregGpio"), 21)

    def test_stages(self):
        m = re.search(r"enum TWfStage \{([^}]*)\}", self.src)
        body = re.sub(r"//[^\n]*", "", m.group(1))  # comments may contain commas
        self.assertEqual(len([s for s in body.split(",") if s.strip()]), len(wifi.STAGES))

    def test_argument_encodings_in_source(self):
        self.assertIn("((aFn & 7) << 28) | ((aAddr & 0x1FFFF) << 9) | aData", self.src)
        self.assertIn("((aFn & 7) << 28) | (1u << 26) | ((aAddr & 0x1FFFF) << 9) | (aLen & 0x1FF)", self.src)

    def test_phase2_constants(self):
        for name, val in (("KCoreCc", 0x800), ("KCoreSocram", 0x80E), ("KCoreSdiod", 0x829), ("KCoreArmCm3", 0x82A),
                          ("KHostIntMask", wifi.HOSTINTMASK), ("KSharedTrap", wifi.SHARED_TRAP),
                          ("KWfStageMagic", wifi.STAGE_MAGIC), ("KWfNvOff", wifi.NV_OFF), ("KWfNvMax", wifi.NV_MAX),
                          ("KWfMacMagic", wifi.MAC_MAGIC), ("KWfMacOff", wifi.MAC_OFF), ("KWfMacMax", wifi.MAC_MAX),
                          ("KWlcSetVar", 263)):
            self.assertEqual(self.const(name), val, name)
        self.assertIn("WfToken = (~words << 16) | (words & 0xFFFF);", self.src)
        self.assertEqual(self.const("KWlcGetVar"), wifi.WLC_GET_VAR)
        self.assertEqual(self.const("KCdcIocSet"), 0x02)
        # the generic ioctl builds the same frame as the model (id << 16 | set bit; channel 0, doff 12)
        self.assertIn("PutLe32(WfReq + 20, ((TUint32)WfReqId << 16) | (aSet ? KCdcIocSet : 0));", self.src)
        self.assertIn("WfReq[7] = (TUint8)KSdpcmHdr;", self.src)
        self.assertIn("send = (aLen + 31) & ~31u;", self.src)

    def test_f2_block_size_512(self):
        self.assertIn("Cmd52(0, 0x210, ETrue, 0x00) < 0 || Cmd52(0, 0x211, ETrue, 0x02) < 0", self.src)
        self.assertIn("WfVarAddr = WfRamSize - 4 - WfVarLen;", self.src)

    def test_force_alp_before_backplane_read(self):
        self.assertEqual(self.const("KClkCsrForceAlp"), wifi.CLKCSR_FORCE_ALP)
        force = self.src.index("ETrue, KClkCsrForceAlp")
        read = self.src.index("Cmd53Read(1, (KSiEnumBase")
        self.assertLess(force, read)

    def test_probe_is_opt_in_and_bt_regulator_kept(self):
        self.assertIn('BoardConfigIntValue("wifi.enable", 0)', self.src)
        self.assertNotIn("GpioOut(KBtVregGpio, EFalse)", self.src)


if __name__ == "__main__":
    unittest.main()
