"""sym94 exec.map parsing and validation (s5360.personality)."""

import unittest

from s5360.personality import REGISTRY, parse_exec_map, validate_sym94


class TestExecMap(unittest.TestCase):
    def test_registry_ids(self):
        self.assertEqual(REGISTRY["sym94"], 3)
        self.assertEqual(REGISTRY["sym92"], 1)

    def test_parse_exec_map(self):
        mapping = parse_exec_map()
        self.assertEqual(mapping["S45"], "TimeNowSecure")
        self.assertEqual(mapping["S44"], "TimeNow")
        self.assertEqual(mapping["S46"], "SetUTCTimeAndOffset")
        self.assertEqual(mapping["F00"], "WaitForAnyRequest")
        self.assertEqual(mapping["Sf2"], "NotifyObjectDestruction")

    def test_validate_clean(self):
        self.assertEqual(validate_sym94(), [])

    def test_validate_detects_tamper(self):
        mapping = parse_exec_map()
        mapping["S45"] = "TimeNow"  # remove the 9.4 insertion
        self.assertTrue(validate_sym94(mapping))


if __name__ == "__main__":
    unittest.main()
