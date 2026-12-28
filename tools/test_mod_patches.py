import hashlib
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

from eventmod import CHUNK_SIZE, build_ca2_delta, pack_ca2, unpack_ca2


class Ca2PatchTests(unittest.TestCase):
    def test_full_replacement_round_trip_and_index(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.ca2"
            raw = bytes.fromhex("aaaac0c0") + b"a" * CHUNK_SIZE
            pack_ca2(raw, str(path))
            self.assertEqual(unpack_ca2(str(path)), raw)
            index = Path(str(path) + ".bkg").read_bytes()
            magic, count, last = struct.unpack_from("<4sII", index)
            self.assertEqual((magic, count, last), (b"BKG1", 2, 4))
            off, length, digest = struct.unpack_from("<II20s", index, 40)
            self.assertEqual(zlib.decompress(path.read_bytes()[off:off + length]), raw[-4:])
            self.assertEqual(digest, hashlib.sha1(raw[-4:]).digest())

    def test_overflow_does_not_leave_partial_delta(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "original.ca2"
            pack_ca2(b"a" * CHUNK_SIZE + b"b" * CHUNK_SIZE, str(path))
            out = Path(tmp) / "delta"
            new = b"c" * CHUNK_SIZE + bytes(range(256)) * (CHUNK_SIZE // 256)
            with self.assertRaises(ValueError):
                build_ca2_delta(str(path), new, str(out), "test")
            self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
