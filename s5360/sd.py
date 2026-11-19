"""Host mirror of assp-bcm21553/src/sd.c: SDHCI encodings, CSD, MBR, FAT."""

import struct

RSP_NONE, RSP_136, RSP_48, RSP_48B = 0, 1, 2, 3
CMD_CRC, CMD_IDX, CMD_DATA = 1 << 3, 1 << 4, 1 << 5
R1 = RSP_48 | CMD_CRC | CMD_IDX

# Commands the bring-up driver is allowed to send (no writes, ever).
READ_ONLY_COMMANDS = {0, 2, 3, 6, 7, 8, 9, 17, 18, 55}
READ_ONLY_APP_COMMANDS = {6, 41}
WRITE_COMMANDS = {24, 25, 27, 28, 29, 32, 33, 38, 42, 56}


def cmd_reg(index: int, flags: int) -> int:
    return ((index & 0x3F) << 8) | (flags & 0xFF)


def clock_field(base_hz: int, target_hz: int) -> int:
    if target_hz >= base_hz:
        return 0
    div = 1
    while div < 256:
        if base_hz // (2 * div) <= target_hz:
            return div
        div <<= 1
    return 128


def sdclk_hz(base_hz: int, field: int) -> int:
    return base_hz if field == 0 else base_hz // (2 * field)


def raw_csd_to_sdhci_resp(csd_hex: str) -> list[int]:
    """Linux sysfs CSD (128-bit hex) -> SDHCI R2 layout (CRC byte dropped)."""
    v = int(csd_hex, 16) >> 8
    return [(v >> (32 * i)) & 0xFFFFFFFF for i in range(4)]


def csd_sectors(resp: list[int]) -> int:
    structure = (resp[3] >> 22) & 0x3
    if structure == 1:
        c_size = (resp[1] >> 8) & 0x3FFFFF
        return (c_size + 1) * 1024
    read_bl_len = (resp[2] >> 8) & 0xF
    c_size = ((resp[2] & 0x3) << 10) | (resp[1] >> 22)
    mult = (resp[1] >> 7) & 0x7
    blocks = (c_size + 1) << (mult + 2)
    return blocks << max(read_bl_len - 9, 0)


def mbr_first_partition(s: bytes) -> tuple[int, int, int]:
    """Return (index, type, lba); index < 0 on error, as in C."""
    if s[510:512] != b"\x55\xaa":
        return -1, 0, 0
    for i in range(4):
        e = s[446 + 16 * i: 462 + 16 * i]
        ptype, lba = e[4], struct.unpack_from("<I", e, 8)[0]
        if ptype and lba:
            return i, ptype, lba
    return -2, 0, 0


def fat_parse_bpb(s: bytes) -> dict | None:
    if s[510:512] != b"\x55\xaa":
        return None
    bps, = struct.unpack_from("<H", s, 11)
    spf16, = struct.unpack_from("<H", s, 22)
    f = {
        "bytes_per_sector": bps,
        "sectors_per_cluster": s[13],
        "reserved": struct.unpack_from("<H", s, 14)[0],
        "fats": s[16],
        "sectors_per_fat": spf16 or struct.unpack_from("<I", s, 36)[0],
        "root_cluster": struct.unpack_from("<I", s, 44)[0],
        "is_fat32": spf16 == 0,
    }
    off = 82 if f["is_fat32"] else 54
    f["fs_type"] = s[off:off + 8]
    if bps != 512 or not f["sectors_per_cluster"] or not f["fats"]:
        return None
    return f


def fat_root_lba(part_lba: int, f: dict) -> int:
    first_data = part_lba + f["reserved"] + f["fats"] * f["sectors_per_fat"]
    if f["is_fat32"]:
        return first_data + (f["root_cluster"] - 2) * f["sectors_per_cluster"]
    return first_data


def fat_dir_scan(s: bytes) -> tuple[int, bytes]:
    n, first = 0, b""
    for i in range(16):
        e = s[32 * i: 32 * i + 32]
        if e[0] == 0x00:
            break
        if e[0] == 0xE5 or e[11] == 0x0F or e[11] & 0x08:
            continue
        n += 1
        if not first:
            first = e[:11]
    return n, first


def unpack_name(w0: int, w1: int, w2: int) -> str:
    raw = struct.pack("<III", w0, w1, w2)[:11]
    base, ext = raw[:8].decode("latin-1").rstrip(), raw[8:].decode("latin-1").rstrip()
    return f"{base}.{ext}" if ext else base


def fat32_cluster_lba(part_lba: int, f: dict, cluster: int) -> int:
    first_data = part_lba + f["reserved"] + f["fats"] * f["sectors_per_fat"]
    return first_data + (cluster - 2) * f["sectors_per_cluster"]


def fat32_next_cluster(read_sector, part_lba: int, f: dict, cluster: int) -> int:
    if cluster < 2:
        return 0
    fat_lba = part_lba + f["reserved"] + (cluster >> 7)
    sec = read_sector(fat_lba)
    entry, = struct.unpack_from("<I", sec, (cluster & 127) * 4)
    return entry & 0x0FFFFFFF


def fat32_find_root_file(read_sector, part_lba: int, f: dict, name11: bytes) -> tuple[int, int] | None:
    if not f["is_fat32"] or f["root_cluster"] < 2:
        return None
    cl = f["root_cluster"]
    for _ in range(256):
        if cl < 2 or cl >= 0x0FFFFFF8:
            break
        base = fat32_cluster_lba(part_lba, f, cl)
        for sec_i in range(f["sectors_per_cluster"]):
            sec = read_sector(base + sec_i)
            for i in range(16):
                e = sec[32 * i: 32 * i + 32]
                if e[0] == 0x00:
                    return None
                if e[0] == 0xE5 or e[11] == 0x0F or (e[11] & 0x18):
                    continue
                if e[:11] == name11:
                    hi, = struct.unpack_from("<H", e, 20)
                    lo, = struct.unpack_from("<H", e, 26)
                    size, = struct.unpack_from("<I", e, 28)
                    return ((hi << 16) | lo), size
        cl = fat32_next_cluster(read_sector, part_lba, f, cl)
    return None


def fat32_read_file(read_sector, part_lba: int, f: dict, first_cluster: int, file_size: int) -> bytes:
    """Mirror of bcm_fat_read_file (cluster-chain streaming with contiguous runs)."""
    out = bytearray()
    cl = first_cluster
    remaining = file_size
    spc = f["sectors_per_cluster"]
    while remaining > 0:
        if cl < 2 or cl >= 0x0FFFFFF8:
            raise ValueError("truncated cluster chain")
        run_start = run_end = cl
        run_clusters = 1
        need_sectors = (remaining + 511) // 512
        next_cl = 0x0FFFFFFF
        while run_clusters * spc < need_sectors:
            next_cl = fat32_next_cluster(read_sector, part_lba, f, run_end)
            if next_cl == 0:
                raise ValueError("FAT read error")
            if next_cl != run_end + 1 or run_clusters * spc >= 512:
                break
            run_end = next_cl
            run_clusters += 1
        start_lba = fat32_cluster_lba(part_lba, f, run_start)
        run_sectors = min(run_clusters * spc, need_sectors)
        for s in range(run_sectors):
            chunk = min(remaining, 512)
            out.extend(read_sector(start_lba + s)[:chunk])
            remaining -= chunk
        cl = next_cl
    return bytes(out)
