"""Level-1 section map used by assp-bcm21553/src/mmu.c (ARMv6, XP=1)."""

L1_SECTION = 0x2
L1_B = 1 << 2
L1_C = 1 << 3
L1_XN = 1 << 4
L1_AP_RW = 3 << 10


def L1_TEX(x: int) -> int:
    return x << 12


SECT_STRONGLY_ORDERED = L1_SECTION | L1_AP_RW | L1_XN
SECT_NORMAL_WB = L1_SECTION | L1_AP_RW | L1_TEX(1) | L1_C | L1_B

DRAM_WINDOW = range(0x800, 0xA00)          # 0x80000000..0x9FFFFFFF
VECTOR_SECTION_PA = 0x81700000             # BCM_VECTOR_SECTION_PA
HIGH_VECTORS_VA = 0xFFFF0000


def section_desc(index: int) -> int:
    if index == 0xFFF:
        return (VECTOR_SECTION_PA & 0xFFF00000) | SECT_NORMAL_WB
    if index in DRAM_WINDOW:
        return (index << 20) | SECT_NORMAL_WB
    return (index << 20) | SECT_STRONGLY_ORDERED


def translate(va: int) -> tuple[int, int]:
    """Return (pa, descriptor) for a virtual address."""
    d = section_desc(va >> 20)
    return (d & 0xFFF00000) | (va & 0x000FFFFF), d


def is_strongly_ordered(desc: int) -> bool:
    return (desc & (L1_TEX(7) | L1_C | L1_B)) == 0
