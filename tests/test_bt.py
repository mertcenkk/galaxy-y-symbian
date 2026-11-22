"""BCM4330 Bluetooth phase 1 model (s5360.bt) and its link to totoro_bt.cpp."""

import pathlib
import re
import unittest

from s5360 import bt

SRC = pathlib.Path(__file__).resolve().parents[1] / "baseport" / "totoro" / "specific" / "totoro_bt.cpp"


class TestBtModel(unittest.TestCase):
    def test_power_sequence_reset_first(self):
        self.assertEqual(bt.power_sequence(True), [(20, 0), (21, 1), (20, 1)])
        self.assertEqual(bt.power_sequence(False), [(20, 0), (21, 0)])

    def test_divisor_from_uart_a_rate(self):
        # UART-A on the handset: N/M 0x3B/0x9C -> 59 MHz -> divisor 32 at 115200
        self.assertEqual(bt.uart_divisor(0x3B, 0x9C), 32)
        self.assertEqual(bt.uart_divisor(0, 0x9C), 0)

    def test_hci_command_bytes(self):
        self.assertEqual(bt.hci_command(bt.OP_RESET), bytes.fromhex("01030c00"))
        self.assertEqual(bt.hci_command(bt.OP_READ_BD_ADDR), bytes.fromhex("01091000"))

    def test_command_complete_skips_noise_and_other_events(self):
        stream = bytes.fromhex(
            "00ff"                      # line noise after power-up
            "040e0401030c00"            # Reset complete (not the one we want)
            "040e0c01011000" "06" "0001" "06" "0f00" "0e41"  # Read_Local_Version
        )
        cc = bt.parse_command_complete(stream, bt.OP_READ_LOCAL_VERSION)
        self.assertIsNotNone(cc)
        self.assertEqual(cc.status, 0)
        v = bt.parse_version(cc.ret)
        self.assertEqual(v["manufacturer"], bt.MANUFACTURER_BROADCOM)
        self.assertEqual(v["lmp_subversion"], 0x410E)
        self.assertIsNone(bt.parse_command_complete(stream[:-3], bt.OP_READ_LOCAL_VERSION))

    def test_bd_addr_is_little_endian(self):
        cc = bt.parse_command_complete(bytes.fromhex("040e0a01091000" "554433221100"), bt.OP_READ_BD_ADDR)
        self.assertEqual(bt.parse_bd_addr(cc.ret), "00:11:22:33:44:55")

    def test_crumb_round_trip(self):
        w = bt.crumb_pack(8, 0, 0x000F)
        self.assertEqual(w, 0xB708000F)
        self.assertEqual(bt.crumb_unpack(w), {"valid": True, "stage": "name", "error": "none", "manufacturer": 15})
        self.assertEqual(bt.crumb_unpack(bt.crumb_pack(4, 6, 0xF))["error"], "patch")
        self.assertFalse(bt.crumb_unpack(0)["valid"])


# a tiny made-up HCD: two Write_RAM records and Launch_RAM (real ones are ~52 KB, never in git)
FAKE_HCD = (bytes.fromhex("4cfc06") + bytes.fromhex("00002000aabb")
            + bytes.fromhex("4cfc05") + bytes.fromhex("0600200011")
            + bytes.fromhex("4efc04") + bytes.fromhex("ffffffff"))


class TestPatchram(unittest.TestCase):
    def test_records(self):
        recs = bt.hcd_records(FAKE_HCD)
        self.assertEqual([op for op, _ in recs], [bt.OP_WRITE_RAM, bt.OP_WRITE_RAM, bt.OP_LAUNCH_RAM])
        self.assertEqual(recs[1][1], bytes.fromhex("0600200011"))
        with self.assertRaises(ValueError):
            bt.hcd_records(FAKE_HCD[:-1])

    def test_commands_start_with_minidriver(self):
        cmds = bt.patchram_commands(FAKE_HCD)
        self.assertEqual(cmds[0], bytes.fromhex("012efc00"))
        self.assertEqual(cmds[-1], bytes.fromhex("014efc04ffffffff"))
        self.assertEqual(len(cmds), 4)

    def test_bd_addr_text(self):
        le = bytes.fromhex("cc bb aa 22 11 00")
        self.assertEqual(bt.parse_bd_addr_text(b"00:11:22:AA:BB:CC\n"), le)
        self.assertEqual(bt.parse_bd_addr_text(b"001122aabbcc"), le)
        self.assertIsNone(bt.parse_bd_addr_text(b"00:11:22"))

    def test_stage_area_round_trip(self):
        area = bt.stage_area(FAKE_HCD, b"00:11:22:AA:BB:CC\n")
        got = bt.read_stage_area(area)
        self.assertEqual(got["patch"], "staged")
        self.assertEqual(got["hcd"], FAKE_HCD)
        self.assertEqual(got["addr"], bytes.fromhex("ccbbaa221100"))

    def test_stage_area_rejects_corruption_and_absence(self):
        area = bytearray(bt.stage_area(FAKE_HCD))
        area[bt.PATCH_DATA_OFF] ^= 1
        self.assertEqual(bt.read_stage_area(bytes(area))["patch"], "bad")
        self.assertEqual(bt.read_stage_area(bytes(64))["patch"], "none")
        empty = bt.read_stage_area(bt.stage_area())
        self.assertEqual((empty["patch"], empty["addr"]), ("none", None))

    def test_stage_area_stays_below_wifi_staging(self):
        self.assertLessEqual(bt.PATCH_ADDR + bt.PATCH_DATA_OFF + bt.PATCH_DATA_MAX, bt.WIFI_STAGE)
        self.assertLess(bt.WIFI_STAGE, bt.VECTOR_PAGE)


class TestBc02Shim(unittest.TestCase):
    # Hci.dll's own negotiation request (docs/drivers/bt-bc02-interface.md 5.1): 115200 -> 384e6/115200 = 3333
    NEG = bytes.fromhex("060a00050d00004c" "2c01ffff")

    def test_negotiation_ack_claims_bcm2048_a1(self):
        kind, reply = bt.ldd_host_packet(self.NEG)
        self.assertEqual(kind, "reply")
        self.assertEqual(len(reply), 14)  # even, as H4+ wants
        self.assertEqual(bt.neg_ack_ids(reply), (0x04, 0x12))
        self.assertEqual(reply[3:5], self.NEG[3:5])  # baud field echoed
        self.assertEqual(reply[7], ord("L"))

    def test_alive(self):
        self.assertEqual(bt.ldd_host_packet(bytes.fromhex("07025500")), ("reply", bytes.fromhex("0702cc00")))

    def test_vendor_commands_answered_locally(self):
        for op in (0xFC4C, 0xFC4E, 0xFC01, 0xFC18, 0xFC61, 0xFF05, 0xFE21):
            kind, reply = bt.ldd_host_packet(bt.hci_command(op, b"\x00" * 6))
            self.assertEqual(kind, "reply", hex(op))
            cc = bt.parse_command_complete(reply, op)
            self.assertEqual(cc.status, 0)

    def test_standard_commands_and_data_go_to_chip(self):
        for op in (0x0C03, 0x0C24, 0x0C1E, 0x1009, 0x0401):
            cmd = bt.hci_command(op, b"\x01")
            self.assertEqual(bt.ldd_host_packet(cmd), ("chip", cmd))
        acl = bytes.fromhex("020120030001020304"[:18])
        self.assertEqual(bt.ldd_host_packet(acl)[0], "chip")
        self.assertEqual(bt.ldd_host_packet(b"\x09\x00")[0], "drop")

    def test_h4_split(self):
        ev = bytes.fromhex("040e0401030c00")
        acl = bytes.fromhex("0201200400" "aabbccdd")
        pkts, bad, rest = bt.h4_split(b"\x00" + ev + acl + ev[:3])
        self.assertEqual(pkts, [ev, acl])
        self.assertEqual(bad, 1)
        self.assertEqual(rest, ev[:3])

    def test_h4_split_resyncs_on_oversize(self):
        bogus = bytes.fromhex("0201200000ff")  # ACL length 0xff00 > MAX_PACKET
        ev = bytes.fromhex("040e0401030c00")
        pkts, bad, _ = bt.h4_split(bogus + ev)
        self.assertIn(ev, pkts)
        self.assertGreaterEqual(bad, 1)


class TestHistory(unittest.TestCase):
    def test_command_complete_and_status_keep_opcode(self):
        self.assertEqual(bt.history_text(bt.event_item(bytes.fromhex("040e0401030c00"))), "E0e0c03")
        self.assertEqual(bt.history_text(bt.event_item(bytes.fromhex("040f0400011904"))), "E0f0419")

    def test_disconnect_keeps_status_and_reason(self):
        # Disconnection Complete: status 0, handle 0x000b, reason 0x13 (remote user terminated)
        self.assertEqual(bt.history_text(bt.event_item(bytes.fromhex("040504" "00" "0b00" "13"))), "E050013")
        # Authentication Complete: status 0x05 (authentication failure), handle 0x000b
        self.assertEqual(bt.history_text(bt.event_item(bytes.fromhex("040603" "05" "0b00"))), "E060500")

    def test_connection_events(self):
        addr = bytes.fromhex("595a5b5c5d5e")
        req = b"\x04\x04\x0a" + addr + bytes.fromhex("0c0102") + b"\x01"  # ACL request
        self.assertEqual(bt.history_text(bt.event_item(req)), "E040001")
        done = b"\x04\x03\x0b" + bytes.fromhex("000b00") + addr + b"\x01\x00"
        self.assertEqual(bt.history_text(bt.event_item(done)), "E030001")
        key = b"\x04\x18\x17" + addr + bytes(16) + b"\x04"  # unauthenticated combination key (SSP)
        self.assertEqual(bt.history_text(bt.event_item(key)), "E180004")
        self.assertEqual(bt.history_text(bt.event_item(b"\x04\x16\x06" + addr)), "E160000")  # PIN request

    def test_host_items(self):
        self.assertEqual(bt.history_text(0x0100040D), "C040d")
        self.assertEqual(bt.history_text(0x0200FC4C), "Vfc4c")


class TestBc02SourceMatchesModel(unittest.TestCase):
    SRC = SRC.parents[1] / "bt" / "bc02ldd.cpp"

    @classmethod
    def setUpClass(cls):
        cls.src = cls.SRC.read_text(encoding="utf-8")

    def const(self, name):
        m = re.search(rf"\b{name}\s*=\s*(0x[0-9A-Fa-f]+|\d+)", self.src)
        self.assertIsNotNone(m, name)
        return int(m.group(1), 0)

    def test_history_size_and_detail_offsets(self):
        h = (self.SRC.parents[1] / "specific" / "syborg.h").read_text(encoding="utf-8")
        self.assertIn(f"const TInt KBtHistory = {bt.BT_HISTORY};", h)
        for code, (idx, need) in bt._DETAIL.items():
            self.assertRegex(self.src, rf"code == 0x{code:02X} && n >= {need}\)[^\n]*\n\s*detail = p\[{idx}\]")

    def test_ids_and_limits(self):
        self.assertEqual(self.const("KManId"), bt.H4P_MAN_ID)
        self.assertEqual(self.const("KVerId"), bt.H4P_VER_ID)
        self.assertEqual(self.const("KMaxPacket"), bt.MAX_PACKET)

    def test_vendor_rule_and_names(self):
        self.assertIn("(op >> 10) == 0x3F", self.src)
        self.assertIn('_LIT(KBc02Name, "BC02")', self.src)
        self.assertIn("KBc02Major = 1, KBc02Minor = 1, KBc02Build = 541", self.src)
        pdd = (self.SRC.parent / "bc02pdd.cpp").read_text(encoding="utf-8")
        self.assertIn('"BC02.Rap"', pdd)

    def test_obey_lines(self):
        mkoby = (SRC.parents[3] / "tools" / "totoro" / "mkoby.py").read_text(encoding="utf-8")
        self.assertIn('"BC02.LDD"', mkoby)
        self.assertIn('"BC02_UART1.PDD"', mkoby)


class TestBtSourceMatchesModel(unittest.TestCase):
    """The C++ driver and the model must agree on pins, registers and opcodes."""

    @classmethod
    def setUpClass(cls):
        cls.src = SRC.read_text(encoding="utf-8")

    def const(self, name):
        m = re.search(rf"\b{name}\s*=\s*(0x[0-9A-Fa-f]+|\d+)", self.src)
        self.assertIsNotNone(m, name)
        return int(m.group(1), 0)

    def test_pins_and_base(self):
        self.assertEqual(self.const("KBtVregGpio"), bt.GPIO_BT_VREG)
        self.assertEqual(self.const("KBtNResetGpio"), bt.GPIO_BT_N_RESET)
        self.assertEqual(self.const("KUartBPhys"), bt.UART_B)
        self.assertEqual(self.const("KIocr3UartBOff"), bt.IOCR3_UARTB_OFF)
        self.assertEqual(self.const("KCrumbBt"), bt.CRUMB_BT)

    def test_opcodes(self):
        for op in (bt.OP_RESET, bt.OP_READ_LOCAL_VERSION, bt.OP_READ_BD_ADDR, bt.OP_READ_LOCAL_NAME,
                   bt.OP_DOWNLOAD_MINIDRIVER, bt.OP_LAUNCH_RAM, bt.OP_WRITE_BD_ADDR):
            self.assertIn(f"0x{op:04X}", self.src)

    def test_staging_matches_stub_header(self):
        self.assertEqual(self.const("KBtPatchPhys"), bt.PATCH_ADDR)
        self.assertEqual(self.const("KBtPatchMagic"), bt.PATCH_MAGIC)
        self.assertEqual(self.const("KBtPatchAddrOff"), bt.PATCH_ADDR_OFF)
        self.assertEqual(self.const("KBtPatchDataOff"), bt.PATCH_DATA_OFF)
        hdr = (SRC.parents[3] / "assp-bcm21553" / "include" / "bcm21553.h").read_text(encoding="utf-8")
        for name, val in (("BCM_BT_PATCH_ADDR", bt.PATCH_ADDR), ("BCM_BT_PATCH_MAGIC", bt.PATCH_MAGIC),
                          ("BCM_BT_PATCH_ADDR_OFF", bt.PATCH_ADDR_OFF), ("BCM_BT_PATCH_ADDR_MAX", bt.PATCH_ADDR_MAX),
                          ("BCM_BT_PATCH_DATA_OFF", bt.PATCH_DATA_OFF)):
            m = re.search(rf"#define {name}\s+(0x[0-9A-Fa-f]+)u", hdr)
            self.assertIsNotNone(m, name)
            self.assertEqual(int(m.group(1), 16), val, name)

    def test_stage_names_match_enum(self):
        m = re.search(r"enum TBtStage \{([^}]*)\}", self.src)
        self.assertEqual(len([s for s in m.group(1).split(",") if s.strip()]), len(bt.STAGES))

    def test_probe_is_opt_in(self):
        self.assertIn('BoardConfigIntValue("bt.enable", 0)', self.src)


if __name__ == "__main__":
    unittest.main()
