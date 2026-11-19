#!/usr/bin/env python3
"""Build a dual-boot Android/CWM + Symbian boot.img for the Galaxy Y (GT-S5360).

Takes an existing working CWM/CM11 mtd6 boot.img (never modified in place),
preserves the Linux kernel and recovery.rc verbatim, and adds to the LZMA CPIO
ramdisk:
  - /sbin/kexec_stub
  - /sbin/boot_stub.bin
  - /sbin/symbian_boot.sh
  - a disabled oneshot service in /init.gt-s5360board.rc started on `on fs`

Boot behaviour:
  - VolUp + Home + Power (or BOOT_MODE=4 / Symbian reboot chord): runs
    /recovery.rc -> CWM Recovery + ADB (untouched).
  - Off-mode charger (BOOT_MODE=1 / androidboot.mode=charger): runs `on charger`
    (untouched).
  - Normal power-on (BOOT_MODE=0) with SYMBIAN.IMG on microSD p1 (and no
    NOSYMBIAN file): auto-kexecs /sbin/boot_stub.bin (or /BOOTSTUB.BIN from the
    SD card if present) -> Symbian.
  - Normal power-on without SYMBIAN.IMG (or with NOSYMBIAN): boots Android.

Also supports `--bare-metal` to pack boot_stub.bin directly as a standalone
ANDROID! boot.img (zero Linux, ~20 KB).
"""

import argparse
import hashlib
import lzma
import os
import struct
import sys

BOOT_MAGIC = b"ANDROID!"
MTD6_MAX_SIZE = 5 * 1024 * 1024  # 5 MiB (mtd6 "boot" on GT-S5360)

SYMBIAN_BOOT_SH = b"""#!/sbin/busybox sh
# Dual-boot hook: runs only on normal boot (init.gt-s5360board.rc `on fs`).
# Recovery (BOOT_MODE=4 -> recovery.rc) and charger never invoke this.
BB=/sbin/busybox

CMD=$($BB cat /proc/cmdline 2>/dev/null)
case "$CMD" in
    *BOOT_MODE=4*|*BOOT_MODE=1*|*androidboot.mode=charger*)
        exit 0
        ;;
esac

# Wait up to 3 s for ueventd + SDHCI driver to create /dev/block/mmcblk0p1.
i=0
while [ $i -lt 30 ] && [ ! -b /dev/block/mmcblk0p1 ]; do
    $BB usleep 100000
    i=$((i + 1))
done
[ -b /dev/block/mmcblk0p1 ] || exit 0

$BB mkdir -p /dev/symcheck
$BB mount -t vfat -o ro /dev/block/mmcblk0p1 /dev/symcheck 2>/dev/null || {
    $BB rmdir /dev/symcheck 2>/dev/null
    exit 0
}

if [ -f /dev/symcheck/SYMBIAN.IMG ] && [ ! -f /dev/symcheck/NOSYMBIAN ]; then
    STUB=/sbin/boot_stub.bin
    if [ -f /dev/symcheck/BOOTSTUB.BIN ]; then
        $BB cp /dev/symcheck/BOOTSTUB.BIN /dev/boot_stub.bin && STUB=/dev/boot_stub.bin
    fi
    $BB umount /dev/symcheck
    $BB rmdir /dev/symcheck 2>/dev/null
    if /sbin/kexec_stub load "$STUB"; then
        /sbin/kexec_stub exec
    fi
else
    $BB umount /dev/symcheck
    $BB rmdir /dev/symcheck 2>/dev/null
fi
exit 0
"""

RC_MARKER = b"service symbian_boot "
RC_SERVICE_BLOCK = (
    b"\nservice symbian_boot /sbin/busybox sh /sbin/symbian_boot.sh\n"
    b"    oneshot\n"
    b"    disabled\n"
)


def align(n: int, page: int) -> int:
    return (n + page - 1) // page * page


def parse_bootimg(data: bytes) -> dict:
    if len(data) < 608 or data[:8] != BOOT_MAGIC:
        raise ValueError("not an ANDROID! boot image")
    fields = struct.unpack_from("<8s10I16s512s32s", data, 0)
    (
        magic,
        kernel_size,
        kernel_addr,
        ramdisk_size,
        ramdisk_addr,
        second_size,
        second_addr,
        tags_addr,
        page_size,
        unused1,
        unused2,
        name,
        cmdline,
        boot_id,
    ) = fields
    k_off = page_size
    r_off = k_off + align(kernel_size, page_size)
    s_off = r_off + align(ramdisk_size, page_size)
    return {
        "kernel_addr": kernel_addr,
        "ramdisk_addr": ramdisk_addr,
        "second_addr": second_addr,
        "tags_addr": tags_addr,
        "page_size": page_size,
        "unused1": unused1,
        "unused2": unused2,
        "name": name,
        "cmdline": cmdline,
        "kernel": data[k_off : k_off + kernel_size],
        "ramdisk": data[r_off : r_off + ramdisk_size],
        "second": data[s_off : s_off + second_size],
    }


def build_bootimg(info: dict) -> bytes:
    ps = info["page_size"]
    kernel = info["kernel"]
    ramdisk = info["ramdisk"]
    second = info["second"]
    h = hashlib.sha1()
    for blob in (kernel, ramdisk, second):
        h.update(blob)
        h.update(struct.pack("<I", len(blob)))
    boot_id = h.digest().ljust(32, b"\x00")
    hdr = struct.pack(
        "<8s10I16s512s32s",
        BOOT_MAGIC,
        len(kernel),
        info["kernel_addr"],
        len(ramdisk),
        info["ramdisk_addr"],
        len(second),
        info["second_addr"],
        info["tags_addr"],
        ps,
        info.get("unused1", 0),
        info.get("unused2", 0),
        info["name"][:16].ljust(16, b"\x00"),
        info["cmdline"][:512].ljust(512, b"\x00"),
        boot_id,
    )
    out = bytearray()
    out.extend(hdr.ljust(ps, b"\x00"))
    out.extend(kernel.ljust(align(len(kernel), ps), b"\x00"))
    if ramdisk:
        out.extend(ramdisk.ljust(align(len(ramdisk), ps), b"\x00"))
    if second:
        out.extend(second.ljust(align(len(second), ps), b"\x00"))
    return bytes(out)


def parse_cpio_newc(raw: bytes) -> list[dict]:
    """Parse SVR4 newc CPIO archive into ordered entries (excluding TRAILER!!!)."""
    entries = []
    pos = 0
    n = len(raw)
    while pos + 110 <= n:
        if raw[pos : pos + 6] != b"070701":
            raise ValueError(f"bad cpio magic at {pos}: {raw[pos:pos+6]!r}")
        hdr = [int(raw[pos + 6 + 8 * i : pos + 14 + 8 * i], 16) for i in range(13)]
        (
            ino,
            mode,
            uid,
            gid,
            nlink,
            mtime,
            filesize,
            devmajor,
            devminor,
            rdevmajor,
            rdevminor,
            namesize,
            check,
        ) = hdr
        name_start = pos + 110
        name_end = name_start + namesize
        name = raw[name_start:name_end].rstrip(b"\x00")
        data_start = align(name_end, 4)
        data_end = data_start + filesize
        data = raw[data_start:data_end]
        pos = align(data_end, 4)
        if name == b"TRAILER!!!":
            break
        entries.append(
            {
                "ino": ino,
                "mode": mode,
                "uid": uid,
                "gid": gid,
                "nlink": nlink,
                "mtime": mtime,
                "devmajor": devmajor,
                "devminor": devminor,
                "rdevmajor": rdevmajor,
                "rdevminor": rdevminor,
                "name": name,
                "data": data,
            }
        )
    return entries


def build_cpio_newc(entries: list[dict]) -> bytes:
    out = bytearray()
    trailer = {
        "ino": 0,
        "mode": 0,
        "uid": 0,
        "gid": 0,
        "nlink": 1,
        "mtime": 0,
        "devmajor": 0,
        "devminor": 0,
        "rdevmajor": 0,
        "rdevminor": 0,
        "name": b"TRAILER!!!",
        "data": b"",
    }
    for e in list(entries) + [trailer]:
        name_bytes = e["name"] + b"\x00"
        data = e["data"]
        hdr = (
            b"070701"
            + f"{e['ino']:08X}{e['mode']:08X}{e['uid']:08X}{e['gid']:08X}"
              f"{e['nlink']:08X}{e['mtime']:08X}{len(data):08X}"
              f"{e['devmajor']:08X}{e['devminor']:08X}"
              f"{e['rdevmajor']:08X}{e['rdevminor']:08X}"
              f"{len(name_bytes):08X}00000000".encode("ascii")
        )
        out.extend(hdr)
        out.extend(name_bytes)
        if len(out) % 4:
            out.extend(b"\x00" * (4 - len(out) % 4))
        out.extend(data)
        if len(out) % 4:
            out.extend(b"\x00" * (4 - len(out) % 4))
    # Pad to 512-byte boundary (standard cpio block alignment).
    if len(out) % 512:
        out.extend(b"\x00" * (512 - len(out) % 512))
    return bytes(out)


def patch_board_rc(rc_bytes: bytes) -> bytes:
    if RC_MARKER in rc_bytes:
        return rc_bytes
    lines = rc_bytes.splitlines(keepends=True)
    out = []
    inserted = False
    for line in lines:
        out.append(line)
        if not inserted and line.strip() == b"on fs":
            out.append(b"    start symbian_boot\n")
            inserted = True
    if not inserted:
        raise ValueError("could not find `on fs` trigger in init.gt-s5360board.rc")
    out.append(RC_SERVICE_BLOCK)
    return b"".join(out)


def make_dualboot(
    base_boot: bytes, kexec_stub: bytes, boot_stub: bytes
) -> bytes:
    info = parse_bootimg(base_boot)
    raw_cpio = lzma.decompress(info["ramdisk"])
    entries = parse_cpio_newc(raw_cpio)

    max_ino = max((e["ino"] for e in entries), default=100)
    patched_rc = False
    for e in entries:
        if e["name"] == b"init.gt-s5360board.rc":
            e["data"] = patch_board_rc(e["data"])
            patched_rc = True
    if not patched_rc:
        raise ValueError("init.gt-s5360board.rc not found in base ramdisk")

    # Replace or append our three /sbin files.
    additions = [
        (b"sbin/kexec_stub", 0o100755, kexec_stub),
        (b"sbin/boot_stub.bin", 0o100644, boot_stub),
        (b"sbin/symbian_boot.sh", 0o100755, SYMBIAN_BOOT_SH),
    ]
    by_name = {e["name"]: e for e in entries}
    for name, mode, data in additions:
        if name in by_name:
            by_name[name]["mode"] = mode
            by_name[name]["data"] = data
        else:
            max_ino += 1
            entries.append(
                {
                    "ino": max_ino,
                    "mode": mode,
                    "uid": 0,
                    "gid": 0,
                    "nlink": 1,
                    "mtime": 0,
                    "devmajor": 0,
                    "devminor": 0,
                    "rdevmajor": 0,
                    "rdevminor": 0,
                    "name": name,
                    "data": data,
                }
            )

    new_cpio = build_cpio_newc(entries)
    # Match mtd6's raw LZMA alone format (8 MiB dict, lc=3, lp=0, pb=2).
    new_rd = lzma.compress(
        new_cpio,
        format=lzma.FORMAT_ALONE,
        filters=[{"id": lzma.FILTER_LZMA1, "preset": 6}],
    )
    info["ramdisk"] = new_rd
    img = build_bootimg(info)
    if len(img) > MTD6_MAX_SIZE:
        raise ValueError(
            f"boot image {len(img)} bytes exceeds mtd6 limit {MTD6_MAX_SIZE}"
        )
    return img


def make_baremetal(boot_stub: bytes) -> bytes:
    info = {
        "kernel_addr": 0x81608000,
        "ramdisk_addr": 0x82600000,
        "second_addr": 0x82500000,
        "tags_addr": 0x81600100,
        "page_size": 4096,
        "unused1": 0,
        "unused2": 0,
        "name": b"",
        "cmdline": b"",
        "kernel": boot_stub,
        "ramdisk": b"",
        "second": b"",
    }
    return build_bootimg(info)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--base", help="base mtd6 boot.img (required for dual-boot)")
    ap.add_argument("--kexec-stub", default="tools/kexec-stub/kexec_stub")
    ap.add_argument("--boot-stub", default="assp-bcm21553/boot_stub.bin")
    ap.add_argument("--bare-metal", action="store_true", help="pack boot_stub.bin alone")
    ap.add_argument("-o", "--out", required=True)
    args = ap.parse_args()

    boot_stub = open(args.boot_stub, "rb").read()
    if args.bare_metal:
        img = make_baremetal(boot_stub)
    else:
        if not args.base:
            ap.error("--base is required unless --bare-metal is set")
        base_boot = open(args.base, "rb").read()
        kexec_stub = open(args.kexec_stub, "rb").read()
        img = make_dualboot(base_boot, kexec_stub, boot_stub)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(img)
    print(f"wrote {args.out}: {len(img)} bytes ({MTD6_MAX_SIZE - len(img)} bytes free in mtd6)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
