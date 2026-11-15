"""SD encodings and FAT parsing (s5360.sd), mirroring sd.c."""

import re
import struct
import unittest
from pathlib import Path

from s5360.sd import (
    R1,
    READ_ONLY_APP_COMMANDS,
    READ_ONLY_COMMANDS,
    WRITE_COMMANDS,
    clock_field,
    cmd_reg,
    csd_sectors,
    fat_dir_scan,
    fat_parse_bpb,
    fat_root_lba,
    mbr_first_partition,
    raw_csd_to_sdhci_resp,
    sdclk_hz,
    unpack_name,
)

# Read from the handset: /sys/block/mmcblk0/device/csd and .../size
PHONE_CSD = "400e00325b59000073a97f800a400000"
PHONE_SECTORS = 30320640

SD_C = Path(__file__).resolve().parents[1] / "assp-bcm21553" / "src" / "sd.c"


def fat32_image(part_lba=8192, spc=64, reserved=32, fats=2, spf=3700):
    mbr = bytearray(512)
    mbr[446 + 4] = 0x0C
    struct.pack_into("<II", mbr, 446 + 8, part_lba, 30000000)
    mbr[510:512] = b"\x55\xaa"
    bpb = bytearray(512)
    struct.pack_into("<HBHB", bpb, 11, 512, spc, reserved, fats)
    struct.pack_into("<H", bpb, 22, 0)
    struct.pack_into("<I", bpb, 36, spf)
    struct.pack_into("<I", bpb, 44, 2)
    bpb[82:90] = b"FAT32   "
    bpb[510:512] = b"\x55\xaa"
    root = bytearray(512)
    root[0:11] = b"SDCARD     "; root[11] = 0x08          # volume label
    root[32:43] = b"LOST    DIR"; root[43] = 0x10
    root[64] = 0xE5                                    # deleted
    root[96:107] = b"DCIM       "; root[107] = 0x10
    return bytes(mbr), bytes(bpb), bytes(root)


class TestEncodings(unittest.TestCase):
    def test_cmd17_register(self):
        self.assertEqual(cmd_reg(17, R1 | 0x20), 0x113A)

    def test_linux_cmd18_matches_live_register(self):
        # COMMAND = 0x123a seen on the phone during a Linux multi-block read
        self.assertEqual(cmd_reg(18, R1 | 0x20), 0x123A)

    def test_clock_fields_from_52mhz(self):
        self.assertEqual(clock_field(52_000_000, 400_000), 128)
        self.assertLessEqual(sdclk_hz(52_000_000, 128), 400_000)
        self.assertEqual(clock_field(52_000_000, 13_000_000), 2)
        self.assertEqual(sdclk_hz(52_000_000, 2), 13_000_000)


class TestCsd(unittest.TestCase):
    def test_phone_card_capacity(self):
        resp = raw_csd_to_sdhci_resp(PHONE_CSD)
        self.assertEqual((resp[3] >> 22) & 3, 1)        # CSD v2 (SDHC)
        self.assertEqual(csd_sectors(resp), PHONE_SECTORS)


class TestFat(unittest.TestCase):
    def test_mbr(self):
        mbr, _, _ = fat32_image()
        self.assertEqual(mbr_first_partition(mbr), (0, 0x0C, 8192))
        self.assertEqual(mbr_first_partition(bytes(512))[0], -1)

    def test_bpb_and_root(self):
        _, bpb, root = fat32_image()
        f = fat_parse_bpb(bpb)
        self.assertTrue(f["is_fat32"])
        self.assertEqual(f["fs_type"], b"FAT32   ")
        self.assertEqual(fat_root_lba(8192, f), 8192 + 32 + 2 * 3700)
        n, first = fat_dir_scan(root)
        self.assertEqual((n, first), (2, b"LOST    DIR"))

    def test_name_unpack(self):
        w = struct.unpack("<III", b"LOST    DIR\x00")
        self.assertEqual(unpack_name(*w), "LOST.DIR")


class TestReadOnlyDriver(unittest.TestCase):
    def test_sd_c_never_sends_write_commands(self):
        src = SD_C.read_text()
        cmds = {int(n) for n in re.findall(r"\bsd_cmd\((\d+),", src)}
        acmds = {int(n) for n in re.findall(r"\bsd_acmd\((\d+),", src)}
        self.assertTrue(cmds)
        self.assertLessEqual(cmds, READ_ONLY_COMMANDS)
        self.assertLessEqual(acmds, READ_ONLY_APP_COMMANDS)
        self.assertFalse(cmds & WRITE_COMMANDS)


if __name__ == "__main__":
    unittest.main()
