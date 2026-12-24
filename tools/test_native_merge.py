import ctypes
import os
from pathlib import Path
import struct
import tempfile
import unittest
import zlib
import hashlib

from eventmod import pack_ca2, unpack_ca2


def archive(values):
    names = b"first\0second\0"
    start = 0x300
    out = bytearray(start)
    struct.pack_into("<III", out, 0, 0xC0C0AAAA, 0, 2)
    name_at = 0x12E + 24 * 2 + 4
    out[name_at:name_at + len(names)] = names
    for i, value in enumerate(values):
        offset = len(out)
        struct.pack_into("<6I", out, 0x12E + 24 * i, i, offset, len(value), len(value),
                         (0, 6)[i], 0)
        out.extend(value)
    struct.pack_into("<II", out, 16, len(out), len(out))
    return bytes(out)


@unittest.skipUnless(os.environ.get("CA2_MERGE_DLL"), "Set CA2_MERGE_DLL to the test library")
class NativeMergeTests(unittest.TestCase):
    def test_order_and_delta(self):
        lib = ctypes.CDLL(os.environ["CA2_MERGE_DLL"])
        lib.merge_ca2.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_char_p),
                                  ctypes.c_int, ctypes.c_char_p]
        lib.merge_ca2.restype = ctypes.c_int
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base, first, second = [root / n for n in ("base.ca2", "first.ca2", "second.ca2")]
            pack_ca2(archive((b"one", b"two")), str(base))
            pack_ca2(archive((b"FIRST", b"two")), str(first))
            raw = archive((b"one", b"SECOND"))
            pack_ca2(raw, str(second))
            # The delta contains a single replacement for the first compressed stream.
            delta = root / "delta.ca2.bkg"
            compressed = zlib.compress(raw, 9)
            delta.write_bytes(struct.pack("<4sII", b"BKG1", 1, len(raw)) +
                              struct.pack("<II20s", 0, len(compressed), hashlib.sha1(raw).digest()))
            (root / "delta.ca2.0000").write_bytes(compressed)
            paths = (ctypes.c_char_p * 2)(os.fsencode(first), os.fsencode(delta))
            output = root / "merged.ca2"
            self.assertEqual(lib.merge_ca2(os.fsencode(base), paths, 2, os.fsencode(output)), 1)
            self.assertEqual(unpack_ca2(str(output)), archive((b"FIRST", b"SECOND")))
            self.assertTrue(Path(str(output) + ".bkg").exists())
            # A later edit to the first member wins without undoing the second.
            third = root / "third.ca2"
            pack_ca2(archive((b"LAST", b"two")), str(third))
            paths = (ctypes.c_char_p * 3)(os.fsencode(first), os.fsencode(delta), os.fsencode(third))
            self.assertEqual(lib.merge_ca2(os.fsencode(base), paths, 3, os.fsencode(output)), 1)
            self.assertEqual(unpack_ca2(str(output)), archive((b"LAST", b"SECOND")))
            # Legacy visual-parts mods store raw chunks instead of zlib streams.
            (root / "delta.ca2.0000").write_bytes(raw)
            delta.write_bytes(struct.pack("<4sII", b"BKG1", 1, len(raw)) +
                              struct.pack("<II20s", 0, len(raw), hashlib.sha1(raw).digest()))
            self.assertEqual(lib.merge_ca2(os.fsencode(base), paths, 3, os.fsencode(output)), 1)
            self.assertEqual(unpack_ca2(str(output)), archive((b"LAST", b"SECOND")))



if __name__ == "__main__":
    unittest.main()
