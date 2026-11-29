"""Regression: a server's IPC write must update the client's descriptor length immediately.

Bug (2026-11-23): .sis/.sisx/.jar/theme files said "File type is not supported" in File manager.
File manager reads a file's first 256 bytes with RFs::ReadFileSection into an HBufC8 (through a
TPtr8, descriptor type EBufCPtr) and hands them to AppArc. The 5800's own (Symbian 9.4) file server
first zeroes that buffer with WriteL(KNullDesC8); the drive thread's direct read then writes the
data and the length with Kern::ThreadDesWrite. Our EPL (Symbian^3) kernel applied server writes
lazily: MessageIpcCopy wrote with KDoNotUpdateDesLength, set the argument's "written" bit, and the
message completion wrote the cached length (0) back over the client's TPtr8 and HBufC8. The client
got KErrNone and the bytes, but an empty descriptor, so AppArc recognised the file from 0 bytes.
Verified in the emulator with gdb: File manager's HBufC8 held "PK\\x03\\x04..." with length 0.

The fix is tools/totoro/qembian-patches/ipc-write-length-now.patch (applied to the qembian tree by
tools/totoro/hybrid.py, compiled into EKERN by tools/totoro/build.sh). These tests pin it.
"""
import os
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PATCH = os.path.join(REPO, 'tools', 'totoro', 'qembian-patches', 'ipc-write-length-now.patch')
TARGET = 'build/epocroot/sf/os/kernelhwsrv/kernel/eka/kernel/sipc.cpp'


def lines(prefix):
    with open(PATCH, encoding='latin-1') as f:
        return [l[1:].strip() for l in f if l.startswith(prefix) and not l.startswith(prefix * 3)]


class IpcWriteLengthNow(unittest.TestCase):
    def test_patch_targets_message_ipc_copy(self):
        with open(PATCH, encoding='latin-1') as f:
            text = f.read()
        self.assertIn('--- a/' + TARGET, text)
        self.assertIn('+++ b/' + TARGET, text)
        self.assertIn('TAny* ptr = aMsg->Ptr(aParam);', text)   # the write branch of MessageIpcCopy

    def test_write_updates_the_client_length_immediately(self):
        added = [l for l in lines('+') if 'DoDesWrite' in l]
        self.assertEqual(len(added), 1)
        self.assertIn('mode & ~KDoNotUpdateDesLength', added[0])

    def test_no_deferred_write_back_at_completion(self):
        self.assertIn('aMsg->iMsgArgs.SetDesWritten(i);', lines('-'))
        self.assertFalse(any('SetDesWritten' in l for l in lines('+')))

    def test_cached_length_still_updated_for_later_server_reads(self):
        context_and_added = lines(' ') + lines('+')
        self.assertIn('aMsg->Descriptor(i).SetTypeAndLength(r);', context_and_added)


if __name__ == '__main__':
    unittest.main()
