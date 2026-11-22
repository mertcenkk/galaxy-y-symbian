#!/usr/bin/env python3
"""Make the Nokia 5800 firmware (RM-356 31.0.101) run on a native 240x320 touch screen.

The firmware's Qvga layout pack (Z:/sys/bin/10281fc6.dll, there for the old-apps compatibility
window) is incomplete for a whole screen:
  1. its AknLayoutScalable_Apps/_Avkon instances have 5219/5360 APIs where the firmware needs
     5317/5527 (Qhd_touch, 10283389.dll): CdlEngine leaves KErrCorrupt (-20) on the first one and
     akncapserver dies over and over at a 240x320 screen;
  2. it layers the adaptation DLL's Layout_Meta_Data instance 12 (non-touch) where Qhd_touch has
     instance 10: pen input stays off (MSK-style control pane, taps ignored).
For 1, each of the 24 instances gets a full API table in a ROM blob: its own entries, then the
Qhd_touch entries of the same instance; window and text lines go through a thunk that calls the
Qhd function and scales the result to 240x320 (qvgascale.c). For 2, the 18 LayoutPack contents
lists take instance 10. All other entries (limits, variety counts) point at Qhd_touch as they are.

Patches (romcompose format, original bytes checked): 24 table pointers, 2 API counts, 18 meta-data
instance refs. The blob goes into the gap the firmware's own kernel side left (our hybrid ROM has
nothing between its header and the firmware's user side, 0x80002af0..0x80286dd0).

usage: qvgafill.py CORE_FLAT OUT_DIR [--at ADDR]       -> OUT_DIR/qvgafill.bin, qvgafill-patches.txt
       qvgafill.py --apply IMG CORE_FLAT [--at ADDR]   build and put them into IMG (a composed hybrid)
docs/native/eka2-port.md "Native 240x320" has the evidence."""
import os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
B = 0x80000000
QVGA_INST, QHD_INST = 0x810daf1c, 0x81237f3c     # {index, interface header, API table} x 44 [V 31.0.101]
GAP = (0x80002af0, 0x80286dd0)
UID_LAYOUTPACK, UID_METADATA = 0x101feb1b, 0x10204fc6
# AknLayout2scalable.dll decoders (the pack thunks' imports): window lines (7 values), text lines (9)
WIN = {0x810b727d, 0x810b7603, 0x810b76cd, 0x810b76eb}
UID_APPS = 0x1020384f
# Lines the Qvga pack has but sized for something else, taken from Qhd_touch (scaled) instead:
# the touch dialler's family (Apps 2927..2986: number pane, keypad, key cells, labels). Qvga's key cell
# (2935) at the dialler's variety is 76x14 px with a 224-px number pane: the keypad rows squashed
# together on the handset; Qhd_touch's is 116x70 (77x35 scaled). Apps 4245..4249: the key's icon and digit
# (4249: Qvga 3 px tall with a 3-px font, a dot; Qhd_touch 57). Traced in QEMU, docs/native/eka2-port.md.
OVERRIDE = {UID_APPS: [(2927, 2986), (4245, 4249)]}
TXT = {0x810b7655, 0x810b7671, 0x810b7715, 0x810b7733}


class Core:
    def __init__(self, data):
        self.d = data

    def w(self, a):
        return struct.unpack_from('<I', self.d, a - B)[0]

    def h16(self, a):
        return struct.unpack_from('<H', self.d, a - B)[0]

    def insts(self, t):
        out = []
        while self.w(t) == len(out):
            out.append((t, self.w(t + 4), self.w(t + 8)))
            t += 12
        return out

    def bl(self, a):
        """thumb BL/BLX at a -> (target, is_blx) or None"""
        hi, lo = self.h16(a), self.h16(a + 2)
        if hi & 0xf800 != 0xf000 or lo & 0xe800 != 0xe800:
            return None
        off = ((hi & 0x7ff) << 12) | ((lo & 0x7ff) << 1)
        if off & 0x400000:
            off -= 0x800000
        t = a + 4 + off
        blx = lo & 0xf800 == 0xe800
        return (t & ~3 if blx else t), blx

    def decoder(self, f):
        """a pack API function (thumb thunk) -> the AknLayout2scalable.dll decoder it ends in, or None"""
        a, inner = f & ~1, None
        for k in range(12):
            t = self.bl(a + 2 * k)
            if t and not t[1]:
                inner = t[0]
                break
        if inner is None:
            return None
        for k in range(30):
            t = self.bl(inner + 2 * k)
            if t and t[1]:
                return self.w(t[0] + 4) if self.w(t[0]) == 0xe51ff004 else None
            if self.h16(inner + 2 * k) & 0xff00 == 0xbd00:
                return None
        return None


def plan(core):
    """(tables, descs, patches): tables [(label, slot, old, entries)], thunk descs {(fn, kind, land): label}"""
    c = core
    qv, qh = c.insts(QVGA_INST), c.insts(QHD_INST)
    if len(qv) != 44 or len(qh) != 44:
        raise SystemExit('qvgafill: the layout packs are not where 31.0.101 has them')
    tables, descs, patches, hdrs = [], {}, [], {}
    land = False
    for i, ((a1, h1, t1), (a2, h2, t2)) in enumerate(zip(qv, qh)):
        uid = c.w(h1 + 12)
        if uid != c.w(h2 + 12):
            raise SystemExit('qvgafill: instance %d: interfaces differ' % i)
        if uid == UID_LAYOUTPACK:
            sz = c.w(t1 + 4)                          # API 1: screen size
            land = c.w(sz) > c.w(sz + 4)
            l1, l2 = c.w(t1 + 12), c.w(t2 + 12)        # API 3: contents {instance, uid, dll}
            n = c.w(l1 + 4)
            for j in range(n):
                r1, r2 = c.w(l1) + 12 * j, c.w(l2) + 12 * j
                if c.w(r1 + 4) == UID_METADATA and c.w(r1) != c.w(r2):
                    patches.append((r1, c.w(r1), c.w(r2), 'LayoutPack %d: touch meta data instance' % i))
            continue
        n1, n2 = c.w(h1 + 28), c.w(h2 + 28)
        if n1 == n2:
            continue
        hdrs[h1] = (n1, n2)

        def borrowed(k):
            f = c.w(t2 + 4 * k)
            dec = c.decoder(f)
            kind = 0 if dec in WIN else 1 if dec in TXT else None
            if kind is None:
                return '0x%08x' % f
            key = (f, kind, land)
            descs.setdefault(key, 'thunk_%d' % len(descs))
            return descs[key]
        ents = ['0x%08x' % c.w(t1 + 4 * k) for k in range(n1)]
        for lo, hi in OVERRIDE.get(uid, []):
            for k in range(lo, hi + 1):
                ents[k] = borrowed(k)
        ents += [borrowed(k) for k in range(n1, n2)]
        tables.append(('table_%d' % i, a1 + 8, t1, ents))
    for h, (n1, n2) in hdrs.items():
        patches.append((h + 28, n1, n2, 'API count %d -> %d' % (n1, n2)))
    return tables, descs, patches


def assembly(tables, descs):
    s = ['.syntax unified', '.arm', '.section .text', '.global _start', '_start:']
    for name, slot, old, ents in tables:
        s += ['.balign 4', name + ':']
        s += ['.word ' + ', '.join(ents[j:j + 8]) for j in range(0, len(ents), 8)]
    s.append('.balign 4')
    for lab in descs.values():                  # ARM: CDL clients call API pointers with BLX
        s += [lab + ':', '  ldr ip, [pc, #0]', '  b qvga_common', '  .word d_' + lab]
    for (f, kind, land), lab in descs.items():
        s += ['d_' + lab + ':', '  .word 0x%08x' % f, '  .hword %d, %d' % (kind, int(land))]
    # ip = desc; r0 = the result buffer, r1..r3 + up to 3 stack words: the caller's arguments
    s += ['qvga_common:',
          '  push {r4, r5, lr}', '  sub sp, sp, #12',
          '  ldr r4, [sp, #24]', '  str r4, [sp]', '  ldr r4, [sp, #28]', '  str r4, [sp, #4]',
          '  ldr r4, [sp, #32]', '  str r4, [sp, #8]',
          '  mov r5, ip', '  mov r4, r0', '  ldr ip, [r5]', '  blx ip',
          '  mov r0, r4', '  mov r1, r5', '  bl qvga_scale', '  mov r0, r4',
          '  add sp, sp, #12', '  pop {r4, r5, pc}']
    return '\n'.join(s) + '\n'


def build(core_path, outdir, at):
    core = Core(open(core_path, 'rb').read())
    tables, descs, patches = plan(core)
    os.makedirs(outdir, exist_ok=True)
    asm, ld, elf = (os.path.join(outdir, n) for n in ('qvgablob.S', 'qvgablob.ld', 'qvgablob.elf'))
    open(asm, 'w').write(assembly(tables, descs))
    open(ld, 'w').write('SECTIONS { . = 0x%08x; .text : { *(.text) *(.text.*) *(.rodata*) } /DISCARD/ : { *(*) } }\n' % at)
    subprocess.run(['arm-none-eabi-gcc', '-march=armv5te', '-marm', '-O2', '-ffreestanding', '-nostdlib', '-fno-pic',
                    '-fno-builtin', '-mno-unaligned-access', '-T', ld, '-o', elf, asm,
                    os.path.join(HERE, 'qvgascale.c')], check=True)
    blob = os.path.join(outdir, 'qvgafill.bin')
    subprocess.run(['arm-none-eabi-objcopy', '-O', 'binary', elf, blob], check=True)
    syms = {}
    for ln in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True, check=True).stdout.splitlines():
        a, _, n = ln.split()
        syms[n] = int(a, 16)
    size = os.path.getsize(blob)
    if at < GAP[0] or at + size > GAP[1]:
        raise SystemExit('qvgafill: blob 0x%08x+0x%x outside the gap 0x%08x..0x%08x' % (at, size, *GAP))
    pl = [(slot, old, syms[name], 'API table of instance %s' % name.split('_')[1]) for name, slot, old, _ in tables]
    pl += patches
    pf = os.path.join(outdir, 'qvgafill-patches.txt')
    with open(pf, 'w') as f:
        for a, old, new, why in pl:
            f.write('%08x %s %s  # qvgafill: %s\n' % (a, struct.pack('<I', old).hex(), struct.pack('<I', new).hex(), why))
    nthunk = sum(1 for _, _, _, e in tables for x in e if x.startswith('thunk'))
    print('qvgafill: %d tables, %d thunks (%d lines scaled), %d patches, blob 0x%x bytes at 0x%08x'
          % (len(tables), len(descs), nthunk, len(pl), size, at))
    return blob, pf


def apply(img_path, blob, at, pf):
    img = bytearray(open(img_path, 'rb').read())
    data = open(blob, 'rb').read()
    if any(img[at - B:at - B + len(data)]):
        raise SystemExit('qvgafill: %s has data at 0x%08x+0x%x' % (img_path, at, len(data)))
    img[at - B:at - B + len(data)] = data
    for ln in open(pf):
        ln = ln.split('#', 1)[0].split()
        if not ln:
            continue
        a, old, new = int(ln[0], 16), bytes.fromhex(ln[1]), bytes.fromhex(ln[2])
        if img[a - B:a - B + 4] != old:
            raise SystemExit('qvgafill: %08x expected %s, found %s' % (a, old.hex(), img[a - B:a - B + 4].hex()))
        img[a - B:a - B + 4] = new
    open(img_path, 'wb').write(img)
    print('qvgafill: applied to %s' % img_path)


def main():
    a = sys.argv[1:]
    at = 0x80100000
    if '--at' in a:
        at = int(a[a.index('--at') + 1], 16)
        del a[a.index('--at'):a.index('--at') + 2]
    if a and a[0] == '--apply' and len(a) == 3:
        with tempfile.TemporaryDirectory() as td:
            blob, pf = build(a[2], td, at)
            apply(a[1], blob, at, pf)
    elif len(a) == 2:
        build(a[0], a[1], at)
    else:
        raise SystemExit(__doc__)


if __name__ == '__main__':
    main()
