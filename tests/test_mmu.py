"""Section map for the native stub's MMU (s5360.mmu)."""

import unittest

from s5360.mmu import (
    HIGH_VECTORS_VA,
    L1_XN,
    SECT_NORMAL_WB,
    is_strongly_ordered,
    section_desc,
    translate,
)

STUB_LOAD = 0x81608000
STUB_TABLE = 0x81618000  # l1_table from boot_stub.elf


class TestSectionMap(unittest.TestCase):
    def test_io_is_strongly_ordered_identity_xn(self):
        for pa in (0x08030000, 0x08810000, 0x08820000, 0x08830100,
                   0x08140000, 0x08880000, 0x088E0000, 0x28005000):
            got, d = translate(pa)
            self.assertEqual(got, pa)
            self.assertTrue(is_strongly_ordered(d), hex(pa))
            self.assertTrue(d & L1_XN, hex(pa))

    def test_stub_runs_from_executable_normal_memory(self):
        for va in (STUB_LOAD, STUB_TABLE):
            pa, d = translate(va)
            self.assertEqual(pa, va)
            self.assertEqual(d & 0xFFFFF, SECT_NORMAL_WB)
            self.assertFalse(d & L1_XN)

    def test_high_vectors_land_in_dram_clear_of_stub(self):
        pa, d = translate(HIGH_VECTORS_VA)
        self.assertEqual(pa, 0x817F0000)
        self.assertFalse(d & L1_XN)
        self.assertGreater(pa, STUB_TABLE + 0x4000)
        self.assertLess(pa, 0x81600000 + 362 * 1024 * 1024)  # mem=362M

    def test_cp_dram_below_linux_is_mapped_but_not_used(self):
        # 0x80000000..0x815FFFFF is modem-side DRAM: mapped (same window),
        # and nothing in the stub targets it.
        pa, _ = translate(0x81000000)
        self.assertEqual(pa, 0x81000000)

    def test_every_section_has_a_descriptor(self):
        self.assertTrue(all(section_desc(i) & 0x3 == 0x2 for i in range(4096)))


if __name__ == "__main__":
    unittest.main()
