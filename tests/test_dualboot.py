"""Tests for tools/totoro/mkdualboot.py (ANDROID! boot.img + LZMA CPIO)."""

import importlib.util
import lzma
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "mkdualboot", ROOT / "tools" / "totoro" / "mkdualboot.py"
)
M = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(M)


def synthetic_bootimg() -> bytes:
    entries = [
        {
            "ino": 1,
            "mode": 0o040755,
            "uid": 0,
            "gid": 0,
            "nlink": 2,
            "mtime": 0,
            "devmajor": 0,
            "devminor": 0,
            "rdevmajor": 0,
            "rdevminor": 0,
            "name": b"sbin",
            "data": b"",
        },
        {
            "ino": 2,
            "mode": 0o100644,
            "uid": 0,
            "gid": 0,
            "nlink": 1,
            "mtime": 0,
            "devmajor": 0,
            "devminor": 0,
            "rdevmajor": 0,
            "rdevminor": 0,
            "name": b"recovery.rc",
            "data": b"on boot\n    class_start default\n",
        },
        {
            "ino": 3,
            "mode": 0o100644,
            "uid": 0,
            "gid": 0,
            "nlink": 1,
            "mtime": 0,
            "devmajor": 0,
            "devminor": 0,
            "rdevmajor": 0,
            "rdevminor": 0,
            "name": b"init.gt-s5360board.rc",
            "data": b"on init\n    mkdir /efs\n\non fs\n    mount_all /fstab\n",
        },
    ]
    cpio = M.build_cpio_newc(entries)
    rd = lzma.compress(
        cpio,
        format=lzma.FORMAT_ALONE,
        filters=[{"id": lzma.FILTER_LZMA1, "preset": 6}],
    )
    return M.build_bootimg(
        {
            "kernel_addr": 0x81608000,
            "ramdisk_addr": 0x82600000,
            "second_addr": 0x82500000,
            "tags_addr": 0x81600100,
            "page_size": 4096,
            "name": b"",
            "cmdline": b"",
            "kernel": b"KERNEL_BYTES" * 100,
            "ramdisk": rd,
            "second": b"",
        }
    )


class TestDualBoot(unittest.TestCase):
    def test_dualboot_preserves_kernel_and_recovery_and_adds_hook(self):
        base = synthetic_bootimg()
        out = M.make_dualboot(base, b"KEXEC", b"STUB")
        self.assertLessEqual(len(out), M.MTD6_MAX_SIZE)
        p = M.parse_bootimg(out)
        self.assertEqual(p["kernel"], b"KERNEL_BYTES" * 100)
        self.assertEqual(p["kernel_addr"], 0x81608000)
        self.assertEqual(p["page_size"], 4096)
        self.assertEqual(p["ramdisk"][:5], bytes.fromhex("5d00008000"))

        entries = {e["name"]: e for e in M.parse_cpio_newc(lzma.decompress(p["ramdisk"]))}
        self.assertEqual(entries[b"recovery.rc"]["data"], b"on boot\n    class_start default\n")
        rc = entries[b"init.gt-s5360board.rc"]["data"]
        self.assertIn(b"on fs\n    start symbian_boot\n", rc)
        self.assertIn(b"service symbian_boot /sbin/busybox sh /sbin/symbian_boot.sh", rc)
        self.assertEqual(entries[b"sbin/kexec_stub"]["data"], b"KEXEC")
        self.assertEqual(entries[b"sbin/kexec_stub"]["mode"], 0o100755)
        self.assertEqual(entries[b"sbin/boot_stub.bin"]["data"], b"STUB")
        self.assertEqual(entries[b"sbin/boot_stub.bin"]["mode"], 0o100644)
        self.assertEqual(entries[b"sbin/symbian_boot.sh"]["mode"], 0o100755)

    def test_baremetal_header(self):
        out = M.make_baremetal(b"STUBDATA")
        p = M.parse_bootimg(out)
        self.assertEqual(p["kernel"], b"STUBDATA")
        self.assertEqual(p["kernel_addr"], 0x81608000)
        self.assertEqual(p["tags_addr"], 0x81600100)
        self.assertEqual(p["ramdisk"], b"")


if __name__ == "__main__":
    unittest.main()
