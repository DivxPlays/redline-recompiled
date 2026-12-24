import hashlib
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

from ca2_archive import pack_ca2, unpack_ca2_chunks
from inspect_mod_conflicts import inspect
from test_native_merge import archive


class ConflictTests(unittest.TestCase):
    def test_member_conflicts_and_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game = root / "game"
            mods = [root / n for n in ("A", "B", "C")]
            for path in [game, *mods]:
                (path / "media/cabs").mkdir(parents=True)
            pack_ca2(archive((b"one", b"two")), str(game / "media/cabs/test.ca2"))
            for mod, members in zip(mods, [(b"FIRST", b"two"), (b"one", b"SECOND"), (b"LAST", b"two")]):
                pack_ca2(archive(members), str(mod / "media/cabs/test.ca2"))
            self.assertEqual(inspect(game, mods[:2]), [])
            lines = inspect(game, mods)
            self.assertEqual(len(lines), 1)
            self.assertIn("first | A, C -> C", lines[0])
            self.assertIn("first | C, A -> A", inspect(game, list(reversed(mods)))[0])

    def test_loose_file_priority(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mods = [root / n for n in ("A", "B")]
            for mod, data in zip(mods, (b"a", b"b")):
                (mod / "media").mkdir(parents=True)
                (mod / "media/file.xml").write_bytes(data)
            self.assertIn("A, B -> B", inspect(root / "game", mods)[0])

    def test_delta_and_full_archive_conflict(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, a, b = [root / n for n in ("game", "A", "B")]
            for path in (game, a, b):
                (path / "media/cabs").mkdir(parents=True)
            source = game / "media/cabs/test.ca2"
            pack_ca2(archive((b"one", b"two")), str(source))
            offset = unpack_ca2_chunks(source)[0][0]
            changed = archive((b"FIRST", b"two"))
            compressed = zlib.compress(changed, 9)
            manifest = a / "media/cabs/test.ca2.bkg"
            manifest.write_bytes(struct.pack("<4sII", b"BKG1", 1, len(changed)) +
                                 struct.pack("<II20s", offset, len(compressed), hashlib.sha1(changed).digest()))
            (a / "media/cabs/test.ca2.0000").write_bytes(compressed)
            pack_ca2(archive((b"LAST", b"two")), str(b / "media/cabs/test.ca2"))
            self.assertIn("first | A, B -> B", inspect(game, [a, b])[0])


if __name__ == "__main__":
    unittest.main()
