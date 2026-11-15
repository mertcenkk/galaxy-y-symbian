"""CID allowlist mapping of baseport/totoro/medsd (Linux sysfs CID -> SDHCI R2 words)."""

import re
import unittest
from pathlib import Path

MEDSD = Path(__file__).resolve().parents[1] / "baseport" / "totoro" / "medsd" / "totoro_medsd.cpp"

# The user's data card (SD16G): Linux /sys/block/mmcblk0/device/cid, and the
# four words the driver logged for it on the handset (iCid[3..0]).
DATA_CARD_CID = "275048534431364760c92416b2017c00"
DATA_CARD_DRIVER_WORDS = (0x00275048, 0x53443136, 0x4760C924, 0x16B2017C)


def cid_to_r2_words(cid_hex: str) -> tuple:
    """Mirror of TSdCard::CidAllowed: digits 0..29 = CID bits 127..8, right-aligned."""
    v = int(cid_hex[:30], 16)
    return tuple((v >> (32 * i)) & 0xFFFFFFFF for i in (3, 2, 1, 0))


def allowlisted_cids() -> list:
    src = MEDSD.read_text()
    block = src[src.index("KWritableCids[] ="):src.index("};", src.index("KWritableCids[] ="))]
    return re.findall(r'"([0-9a-fA-F]{32})"', block)


class TestCid(unittest.TestCase):
    def test_mapping_matches_driver_on_handset(self):
        self.assertEqual(cid_to_r2_words(DATA_CARD_CID), DATA_CARD_DRIVER_WORDS)

    def test_data_card_is_never_writable(self):
        self.assertNotIn(DATA_CARD_CID.lower(), [c.lower() for c in allowlisted_cids()])

    def test_allowlist_entries_are_full_cids(self):
        for c in allowlisted_cids():
            self.assertEqual(len(c), 32)


if __name__ == "__main__":
    unittest.main()
