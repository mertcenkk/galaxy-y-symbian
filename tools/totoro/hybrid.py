#!/usr/bin/env python3
"""Build the totoro 5800 hybrid ROM (E6c): qembian's nokia-5800-rm356 profile with the overrides in
tools/totoro/totoro-5800/profile.toml, its stand-ins built against the totoro baseport, composed by
qembian's own pipeline (scripts/build-standins.sh container side, tools/device.py build -> romcompose).

Default: the 5800's 360x640, stretched over the panel. --native: the 5800 at 240x320
(totoro-5800/native-240x320.toml), and the composed image gets tools/totoro/qvgafill.py's blob and
patches (the Qvga layout pack completed for a whole screen).

Inputs: the 5800 firmware as qembian extracted it (build/roms/nokia-5800-rm356/<fw>/), the totoro
variant built by tools/totoro/build.sh (it also writes epoc32/rom/totoro/totoro_tshell_ARMV5_<var>_rom.oby).
Output: $QEMBIAN/build/roms/totoro-5800/hybrid.img (+ hybrid.img.rofs: the ROFS images, already on the
card's SYBROFS partition; the script says whether they still match rom/out/hybrid-5800.rofs).

Usage: tools/totoro/hybrid.py [--no-standins] [--native]"""
import argparse, hashlib, os, subprocess, sys, tomllib

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
Q = os.environ.get('QEMBIAN', os.path.expanduser('~/qembian'))
BASE = 'nokia-5800-rm356'
ID = 'totoro-5800'
PROFILE_DIR = os.path.join(REPO, 'tools', 'totoro', 'totoro-5800')
PATCHES = os.path.join(REPO, 'tools', 'totoro', 'qembian-patches')
OUT = os.path.join(Q, 'build', 'roms', ID)

sys.path.insert(0, os.path.join(Q, 'tools'))
os.chdir(Q)
import device  # noqa: E402

# what qembian extracts from a firmware (device.FIRMWARE_ITEMS/PATTERNS): linked, never copied
LINK_SKIP = ('hybrid', 'kernel-side.img', 'gen', 'syborg-device.dtb', 'sygl', 'gcebe')


def run(cmd, **kw):
    print('+', ' '.join(cmd) if isinstance(cmd, list) else cmd, flush=True)
    subprocess.run(cmd, check=True, **kw)


def apply_qembian_patches():
    for p in sorted(os.listdir(PATCHES)):
        if not p.endswith('.patch'):
            continue
        path = os.path.join(PATCHES, p)
        applied = subprocess.run(['patch', '-p1', '-R', '--dry-run', '-s', '-f', '-i', path],
                                 capture_output=True).returncode == 0
        if applied:
            print('qembian patch %s: already applied' % p)
        else:
            run(['patch', '-p1', '-N', '-i', path])


def profile(native=False):
    prof = device.load(BASE)
    for name in ['profile.toml'] + (['native-240x320.toml'] if native else []):
        with open(os.path.join(PROFILE_DIR, name), 'rb') as f:
            prof = device._merge(prof, tomllib.load(f))
    prof['_id'] = ID
    prof['_dirs'] = [PROFILE_DIR] + prof['_dirs']
    return prof


def link_firmware(src):
    os.makedirs(os.path.join(OUT, 'gen'), exist_ok=True)
    for name in os.listdir(src):
        if name.startswith(LINK_SKIP):
            continue
        dst = os.path.join(OUT, name)
        if os.path.lexists(dst):
            os.remove(dst)
        os.symlink(os.path.realpath(os.path.join(src, name)), dst)


def gen_inputs(prof, src):
    gen = os.path.join(OUT, 'gen')
    with open(os.path.join(gen, 'bld.inf'), 'w') as f:
        f.write('\n'.join(device.standins_bldinf(prof)) + '\n')
    with open(os.path.join(gen, 'standins.oby.txt'), 'w') as f:
        f.write('\n'.join(device.standins_oby(prof)) + '\n')
    with open(os.path.join(gen, 'omit.txt'), 'w') as f:
        f.write(''.join('%s\n' % x for x in device.get(prof, 'kernel.omit_baseport', [])))
    with open(os.path.join(gen, 'lcd.txt'), 'w') as f:
        f.write((device.get(prof, 'kernel.lcd.target') or '') + '\n')
    pad = os.path.join(gen, 'pad.bin')
    if os.path.exists(pad):
        os.remove(pad)
    if device.get(prof, 'kernel.place') == 'after-firmware':
        with open(pad, 'wb') as f:
            f.truncate(os.stat(os.path.join(src, 'core-flat.img')).st_size)
    print('stand-ins: %s' % ', '.join(s['name'] for s in prof['standins']))


def build_standins(prof):
    var = device.get(prof, 'kernel.variant', 'udeb')
    oby = os.path.join(Q, 'build/epocroot/epoc32/rom/totoro/totoro_tshell_ARMV5_%s_rom.oby' % var)
    if not os.path.exists(oby):
        raise SystemExit('%s missing: run tools/totoro/build.sh %s first' % (oby, var))
    env = dict(os.environ)
    env['CONTAINER_ARGS'] = (env.get('CONTAINER_ARGS', '') + ' -e SYBORG_BASEPORT=totoro'
                             ' -e SYBORG_DEVDIR=/work/build/roms/%s' % ID).strip()
    run(['scripts/in-container.sh', '/work/scripts/build-standins.sh', var], env=env)


def compose(prof):
    orig = device.build_dir
    device.build_dir = lambda p: OUT if p.get('_id') == ID else orig(p)
    img = device.build(prof, standins=False, out=os.path.join(OUT, 'hybrid.img'))
    print(open(os.path.join(Q, 'build', 'logs', 'device-compose.txt')).read().strip().splitlines()[-1])
    disp = device.get(prof, 'board.display', {})
    if (disp.get('width'), disp.get('height')) == (240, 320):
        # the 5800's Qvga layout pack completed for a whole 240x320 screen (tools/totoro/qvgafill.py)
        run(['python3', '-I', os.path.join(REPO, 'tools', 'totoro', 'qvgafill.py'), '--apply', img,
             os.path.join(OUT, 'core-flat.img')])
    return img


def write_board_config(prof):
    """the board config for kexec_stub chain: qembian's string + the LCD screen + [totoro] board_config"""
    disp = device.get(prof, 'board.display', {})
    keys = [device.board_config(prof), 'lcd.width=%d' % disp.get('width', 360),
            'lcd.height=%d' % disp.get('height', 640), device.get(prof, 'totoro.board_config', '')]
    cfg = ';'.join(k for k in keys if k)
    if len(cfg) >= 0x400:
        raise SystemExit('board config %d bytes: the window holds 0x3ff' % len(cfg))
    out = os.path.join(REPO, 'rom', 'out', 'totoro-5800-hybrid.cfg')
    with open(out, 'w') as f:
        f.write(cfg + '\n')
    print('board config: %s (%d bytes)' % (os.path.relpath(out, REPO), len(cfg)))


def sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--no-standins', action='store_true', help='compose with the kernel side already built')
    ap.add_argument('--native', action='store_true',
                    help='the 5800 at the panel\'s own 240x320 (native-240x320.toml + qvgafill.py) instead of stretched 360x640')
    a = ap.parse_args()
    apply_qembian_patches()
    prof = profile(a.native)
    src = device.build_dir(device.load(BASE))
    link_firmware(src)
    gen_inputs(prof, src)
    if not a.no_standins:
        build_standins(prof)
    img = compose(prof)
    write_board_config(prof)
    print('hybrid: %s (%d bytes)' % (img, os.path.getsize(img)))
    rofs = img + '.rofs'
    card = os.path.join(REPO, 'rom', 'out', 'hybrid-5800.rofs')
    if os.path.exists(rofs) and os.path.exists(card):
        same = sha(rofs) == sha(card)
        print('ROFS: %s the card\'s copy (rom/out/hybrid-5800.rofs)' % ('same as' if same else 'DIFFERS FROM'))


if __name__ == '__main__':
    main()
