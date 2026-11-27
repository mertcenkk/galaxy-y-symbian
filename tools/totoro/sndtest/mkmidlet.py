#!/usr/bin/env python3
"""Build SndTest.jar: a tiny MIDP 2.0 MIDlet that plays a WAV and a MIDI file through Java's media API
(JSR-135) and shows on screen what the players report: volume level and mute state after prefetch, every
PlayerListener event with its data, and the media time.

Written straight as class files (version 45.3, the CLDC default) by a small assembler, so no Java ME
toolchain is needed. No method contains a branch or an exception handler, so the classes need no StackMap
(what preverify adds) and are valid preverified CLDC classes as they are. Checked exceptions are not
declared: the VM does not enforce them; an exception ends the MIDlet with S60's error note, which is a
result too.

Usage: mkmidlet.py OUTDIR   ->   OUTDIR/SndTest.jar
"""
import io, math, os, struct, sys, zipfile


class CP:
    """Constant pool."""

    def __init__(self):
        self.items, self.index = [], {}

    def _add(self, key, data):
        if key not in self.index:
            self.items.append(data)
            self.index[key] = len(self.items)
        return self.index[key]

    def utf8(self, s):
        b = s.encode('utf-8')
        return self._add(('u', s), b'\x01' + struct.pack('>H', len(b)) + b)

    def cls(self, name):
        return self._add(('c', name), b'\x07' + struct.pack('>H', self.utf8(name)))

    def string(self, s):
        return self._add(('s', s), b'\x08' + struct.pack('>H', self.utf8(s)))

    def nat(self, name, desc):
        return self._add(('n', name, desc), b'\x0c' + struct.pack('>HH', self.utf8(name), self.utf8(desc)))

    def _ref(self, tag, kind, owner, name, desc):
        return self._add((kind, owner, name, desc), bytes([tag]) + struct.pack('>HH', self.cls(owner), self.nat(name, desc)))

    def field(self, o, n, d): return self._ref(9, 'f', o, n, d)
    def method(self, o, n, d): return self._ref(10, 'm', o, n, d)
    def imethod(self, o, n, d): return self._ref(11, 'i', o, n, d)

    def bytes(self):
        return struct.pack('>H', len(self.items) + 1) + b''.join(self.items)


def args_slots(desc):
    """Argument slots of a method descriptor (long/double = 2)."""
    s, i, n = desc[1:desc.index(')')], 0, 0
    while i < len(s):
        c = s[i]
        if c in 'JD':
            n += 2
        elif c == 'L':
            i = s.index(';', i)
            n += 1
        elif c == '[':
            while s[i] == '[':
                i += 1
            if s[i] == 'L':
                i = s.index(';', i)
            n += 1
        else:
            n += 1
        i += 1
    return n


class Code:
    def __init__(self, cp):
        self.cp, self.b = cp, bytearray()

    def op(self, *bs):
        self.b += bytes(bs)
        return self

    def u2(self, opcode, idx):
        self.b += bytes([opcode]) + struct.pack('>H', idx)
        return self

    def aload(self, n): return self.op(0x2a + n) if n < 4 else self.op(0x19, n)
    def astore(self, n): return self.op(0x4b + n) if n < 4 else self.op(0x3a, n)
    def ldc(self, s): return self.op(0x12, self.cp.string(s)) if self.cp.string(s) < 256 else self.u2(0x13, self.cp.string(s))
    def new(self, c): return self.u2(0xbb, self.cp.cls(c))
    def dup(self): return self.op(0x59)
    def pop(self): return self.op(0x57)
    def checkcast(self, c): return self.u2(0xc0, self.cp.cls(c))
    def getfield(self, o, n, d): return self.u2(0xb4, self.cp.field(o, n, d))
    def putfield(self, o, n, d): return self.u2(0xb5, self.cp.field(o, n, d))
    def invokevirtual(self, o, n, d): return self.u2(0xb6, self.cp.method(o, n, d))
    def invokespecial(self, o, n, d): return self.u2(0xb7, self.cp.method(o, n, d))
    def invokestatic(self, o, n, d): return self.u2(0xb8, self.cp.method(o, n, d))

    def invokeinterface(self, o, n, d):
        self.u2(0xb9, self.cp.imethod(o, n, d))
        return self.op(1 + args_slots(d), 0)

    def ret(self): return self.op(0xb1)


def method(cp, access, name, desc, code, max_stack, max_locals):
    attr = struct.pack('>HHI', max_stack, max_locals, len(code.b)) + bytes(code.b) + struct.pack('>HH', 0, 0)
    return (struct.pack('>HHHH', access, cp.utf8(name), cp.utf8(desc), 1) +
            struct.pack('>HI', cp.utf8('Code'), len(attr)) + attr)


MIDLET = 'javax/microedition/midlet/MIDlet'
FORM = 'javax/microedition/lcdui/Form'
DISPLAY = 'javax/microedition/lcdui/Display'
PLAYER = 'javax/microedition/media/Player'
MANAGER = 'javax/microedition/media/Manager'
VOLCTL = 'javax/microedition/media/control/VolumeControl'
SB = 'java/lang/StringBuffer'
ME = 'SndTest'


def sb_append(c, desc):
    return c.invokevirtual(SB, 'append', '(%s)L%s;' % (desc, SB))


def append_line(c):
    """Stack: form, StringBuffer -> form.append(sb.toString()), result popped."""
    c.invokevirtual(SB, 'toString', '()Ljava/lang/String;')
    c.invokevirtual(FORM, 'append', '(Ljava/lang/String;)I').pop()


def play(c, local, resource, mime, label):
    """Create, report on and start one player; leaves it in `local`. Locals: 1 form, 3 volume control."""
    c.aload(0).invokevirtual('java/lang/Object', 'getClass', '()Ljava/lang/Class;')
    c.ldc(resource).invokevirtual('java/lang/Class', 'getResourceAsStream', '(Ljava/lang/String;)Ljava/io/InputStream;')
    c.ldc(mime).invokestatic(MANAGER, 'createPlayer', '(Ljava/io/InputStream;Ljava/lang/String;)L%s;' % PLAYER)
    c.astore(local)
    c.aload(local).aload(0).invokeinterface(PLAYER, 'addPlayerListener', '(Ljavax/microedition/media/PlayerListener;)V')
    c.aload(local).invokeinterface(PLAYER, 'realize', '()V')
    c.aload(local).invokeinterface(PLAYER, 'prefetch', '()V')
    c.aload(local).ldc('VolumeControl').invokeinterface(PLAYER, 'getControl', '(Ljava/lang/String;)Ljavax/microedition/media/Control;')
    c.checkcast(VOLCTL).astore(3)
    # "<label> level <n> muted <b>"
    c.aload(1).new(SB).dup().ldc(label + ' level ').invokespecial(SB, '<init>', '(Ljava/lang/String;)V')
    c.aload(3).invokeinterface(VOLCTL, 'getLevel', '()I')
    sb_append(c, 'I')
    c.ldc(' muted ')
    sb_append(c, 'Ljava/lang/String;')
    c.aload(3).invokeinterface(VOLCTL, 'isMuted', '()Z')
    sb_append(c, 'Z')
    append_line(c)
    c.aload(3).op(0x10, 100).invokeinterface(VOLCTL, 'setLevel', '(I)I').pop()
    c.aload(local).invokeinterface(PLAYER, 'start', '()V')


def build_class():
    cp = CP()
    this_c, super_c = cp.cls(ME), cp.cls(MIDLET)
    iface = cp.cls('javax/microedition/media/PlayerListener')
    methods = []

    c = Code(cp)
    c.aload(0).invokespecial(MIDLET, '<init>', '()V').ret()
    methods.append(method(cp, 0x0001, '<init>', '()V', c, 1, 1))

    # startApp: form, then the WAV player, then the MIDI player (locals: 1 form, 2 wav, 3 volctl, 4 midi)
    c = Code(cp)
    c.new(FORM).dup().ldc('SndTest').invokespecial(FORM, '<init>', '(Ljava/lang/String;)V').astore(1)
    c.aload(0).aload(1).putfield(ME, 'form', 'L%s;' % FORM)
    c.aload(0).invokestatic(DISPLAY, 'getDisplay', '(L%s;)L%s;' % (MIDLET, DISPLAY))
    c.aload(1).invokevirtual(DISPLAY, 'setCurrent', '(Ljavax/microedition/lcdui/Displayable;)V')
    play(c, 2, '/t.wav', 'audio/x-wav', 'WAV')
    play(c, 4, '/t.mid', 'audio/midi', 'MIDI')
    c.ret()
    methods.append(method(cp, 0x0001, 'startApp', '()V', c, 6, 5))

    c = Code(cp)
    c.ret()
    methods.append(method(cp, 0x0001, 'pauseApp', '()V', c, 0, 1))
    c = Code(cp)
    c.ret()
    methods.append(method(cp, 0x0001, 'destroyApp', '(Z)V', c, 0, 2))

    # playerUpdate(p, event, data): "<type> <event> <data> t=<us>"   (locals: 0 this, 1 p, 2 event, 3 data)
    c = Code(cp)
    c.aload(0).getfield(ME, 'form', 'L%s;' % FORM)
    c.new(SB).dup().invokespecial(SB, '<init>', '()V')
    c.aload(1).invokeinterface(PLAYER, 'getContentType', '()Ljava/lang/String;')
    sb_append(c, 'Ljava/lang/String;')
    c.ldc(' ')
    sb_append(c, 'Ljava/lang/String;')
    c.aload(2)
    sb_append(c, 'Ljava/lang/String;')
    c.ldc(' ')
    sb_append(c, 'Ljava/lang/String;')
    c.aload(3)
    sb_append(c, 'Ljava/lang/Object;')
    c.ldc(' t=')
    sb_append(c, 'Ljava/lang/String;')
    c.aload(1).invokeinterface(PLAYER, 'getMediaTime', '()J')
    sb_append(c, 'J')
    append_line(c)
    c.ret()
    methods.append(method(cp, 0x0001, 'playerUpdate', '(L%s;Ljava/lang/String;Ljava/lang/Object;)V' % PLAYER, c, 6, 4))

    field = struct.pack('>HHHH', 0x0002, cp.utf8('form'), cp.utf8('L%s;' % FORM), 0)
    body = (struct.pack('>HHH', 0x0021, this_c, super_c) + struct.pack('>HH', 1, iface) +
            struct.pack('>H', 1) + field + struct.pack('>H', len(methods)) + b''.join(methods) + struct.pack('>H', 0))
    return b'\xca\xfe\xba\xbe' + struct.pack('>HH', 3, 45) + cp.bytes() + body


def wav():
    rate, secs = 8000, 3
    pcm = b''.join(struct.pack('<h', int(16000 * math.sin(2 * math.pi * 440 * i / rate))) for i in range(rate * secs))
    return (b'RIFF' + struct.pack('<I', 36 + len(pcm)) + b'WAVE' + b'fmt ' +
            struct.pack('<IHHIIHH', 16, 1, 1, rate, rate * 2, 2, 16) + b'data' + struct.pack('<I', len(pcm)) + pcm)


def midi():
    def vlq(n):
        b = [n & 0x7F]
        n >>= 7
        while n:
            b.insert(0, (n & 0x7F) | 0x80)
            n >>= 7
        return bytes(b)
    ev = bytearray()
    ev += vlq(0) + bytes([0xFF, 0x51, 0x03]) + (500000).to_bytes(3, 'big')
    ev += vlq(0) + bytes([0xC0, 0x00]) + vlq(0) + bytes([0xB0, 0x07, 0x7F])
    for note in (60, 62, 64, 65, 67, 69, 71, 72):
        ev += vlq(0) + bytes([0x90, note, 0x64]) + vlq(480) + bytes([0x80, note, 0x40])
    ev += vlq(0) + bytes([0xFF, 0x2F, 0x00])
    return b'MThd' + struct.pack('>IHHH', 6, 0, 1, 480) + b'MTrk' + struct.pack('>I', len(ev)) + bytes(ev)


MANIFEST = (
    'Manifest-Version: 1.0\r\n'
    'MIDlet-1: SndTest, , SndTest\r\n'
    'MIDlet-Name: SndTest\r\n'
    'MIDlet-Vendor: symbian-s5360\r\n'
    'MIDlet-Version: 1.0.0\r\n'
    'MicroEdition-Profile: MIDP-2.0\r\n'
    'MicroEdition-Configuration: CLDC-1.1\r\n'
    '\r\n')


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    cls = build_class()
    open(os.path.join(out, 'SndTest.class'), 'wb').write(cls)
    jar = os.path.join(out, 'SndTest.jar')
    with zipfile.ZipFile(jar, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('META-INF/MANIFEST.MF', MANIFEST)
        z.writestr('SndTest.class', cls)
        z.writestr('t.wav', wav())
        z.writestr('t.mid', midi())
    print('wrote %s (%d bytes, class %d bytes)' % (jar, os.path.getsize(jar), len(cls)))


if __name__ == '__main__':
    main()
