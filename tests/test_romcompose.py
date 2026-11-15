"""Hybrid-ROM compose planning without firmware (s5360.romcompose)."""

import hashlib
import tempfile
import unittest
from pathlib import Path

from s5360.romcompose import (
    DONORS,
    KNOWN_5800,
    compose_plan,
    find_donor_files,
    sha256_file,
)


class TestKnownHashes(unittest.TestCase):
    def test_known_5800_digests_are_sha256(self):
        for digest in KNOWN_5800.values():
            self.assertRegex(digest, "^[0-9a-f]{64}$")

    def test_donor_table(self):
        self.assertEqual(DONORS["x6"]["personality"], "sym94")
        self.assertEqual(DONORS["5800"]["dir"], "rm356")


class TestHashing(unittest.TestCase):
    def test_sha256_file(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "f.bin"
            p.write_bytes(b"abc")
            self.assertEqual(
                sha256_file(p),
                hashlib.sha256(b"abc").hexdigest(),
            )

    def test_find_donor_files_empty(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(find_donor_files(Path(d) / "nope"), {})
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "a.bin").write_bytes(b"")
            found = find_donor_files(Path(d))
            self.assertIn("a.bin", found)

    def test_find_donor_files_recursive(self):
        with tempfile.TemporaryDirectory() as d:
            nested = Path(d) / "RM-356 v.31.01 5800"
            nested.mkdir(parents=True)
            (nested / "core.C00").write_bytes(b"x")
            found = find_donor_files(Path(d))
            self.assertIn("core.C00", found)


class TestComposePlan(unittest.TestCase):
    def test_5800_missing_firmware(self):
        with tempfile.TemporaryDirectory() as d:
            plan = compose_plan(Path(d), "5800")
            self.assertFalse(plan["ready"])
            self.assertEqual(plan["personality"], "sym94")
            self.assertEqual(plan["personality_id"], 3)
            self.assertEqual(set(plan["missing"]), set(KNOWN_5800))
            out = Path(d) / "rom" / "out" / "compose-plan.json"
            self.assertTrue(out.is_file())

    def test_x6_missing_firmware(self):
        with tempfile.TemporaryDirectory() as d:
            plan = compose_plan(Path(d), "x6")
            self.assertFalse(plan["ready"])
            self.assertEqual(len(plan["missing"]), 1)
            self.assertIn("CORE + ROFS", plan["missing"][0])

    def test_5800_nested_files_found(self):
        with tempfile.TemporaryDirectory() as d:
            donor = Path(d) / "rom" / "donor" / "sub" / "5800"
            donor.mkdir(parents=True)
            for name in KNOWN_5800:
                (donor / name).write_bytes(b"x")
            plan = compose_plan(Path(d), "5800")
            self.assertEqual(plan["missing"], [])            # all found
            self.assertEqual(set(plan["hashes"]), set(KNOWN_5800))
            self.assertFalse(plan["ready"])                  # hashes won't match


if __name__ == "__main__":
    unittest.main()
