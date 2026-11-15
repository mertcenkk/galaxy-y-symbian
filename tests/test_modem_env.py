"""Host test: the totoro modem host's vsnprintf (baseport/totoro/modem/modem_env.c)
against the C library, for the formats qembian's modem core uses."""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


class ModemEnvTest(unittest.TestCase):
    def test_vsnprintf_matches_libc(self):
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, "t")
            subprocess.run(
                ["gcc", "-std=gnu99", "-Wall", "-Wno-format-truncation", "-include", "stdarg.h",
                 "-I", str(ROOT / "baseport/totoro/modem"),
                 str(ROOT / "tests/native/test_modem_env.c"),
                 str(ROOT / "baseport/totoro/modem/modem_env.c"), "-o", exe],
                check=True)
            out = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout)
            self.assertEqual(out.stdout.strip(), "ok")


if __name__ == "__main__":
    unittest.main()
