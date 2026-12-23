from pathlib import Path
import random
import struct
import tempfile
import unittest

import ca2_archive as ca2
import mod_merge_loader
from test_native_merge import archive
from verify_mod import verify_mod


class ModWorkflowTests(unittest.TestCase):
    def test_index_and_member_replacement(self):
        data = archive((b"one", b"two"))
        changed = ca2.replace_members(data, {"first": b"longer replacement"})
        _, entries = ca2.parse_archive(changed)
        self.assertEqual(ca2.read_member(changed, entries[0]), b"longer replacement")
        self.assertEqual(ca2.read_member(changed, entries[1]), b"two")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.ca2"
            ca2.pack_ca2(struct.pack("<I", ca2.MAGIC) + b"a" * ca2.CHUNK_SIZE, str(path))
            self.assertEqual(ca2.make_bkg_bytes(path), Path(str(path) + ".bkg").read_bytes())

    def test_overflow_leaves_no_chunks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "base.ca2"
            ca2.pack_ca2(b"a" * (2 * ca2.CHUNK_SIZE), str(source))
            changed = b"b" * ca2.CHUNK_SIZE + random.Random(42).randbytes(ca2.CHUNK_SIZE)
            with self.assertRaises(ValueError):
                ca2.build_ca2_delta(source, changed, root / "out", "base")
            self.assertFalse((root / "out").exists())

    def test_nested_invalid_manifest_and_missing_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / "media/cabs"
            folder.mkdir(parents=True)
            (folder / "bad.ca2.bkg").write_bytes(struct.pack("<4sII", b"NOPE", 1, 1))
            self.assertTrue(verify_mod(root)[0])
            self.assertTrue(verify_mod(root / "missing")[0])

    def test_sparse_delta_checks_original_offset(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, mod = root / "game", root / "mod"
            (game / "media/cabs").mkdir(parents=True)
            dest = mod / "media/cabs"
            dest.mkdir(parents=True)
            source = game / "media/cabs/test.ca2"
            original = struct.pack("<I", ca2.MAGIC) + b"a" * (ca2.CHUNK_SIZE - 4) + b"b" * 100
            ca2.pack_ca2(original, str(source))
            changed = original[:-100] + b"c" * 100
            self.assertEqual(ca2.build_ca2_delta(source, changed, dest, "test"), [1])
            self.assertFalse(verify_mod(mod, game)[0])
            (dest / "test.ca2.0001").rename(dest / "test.ca2.0000")
            self.assertTrue(verify_mod(mod, game)[0])

    def test_merge_preserves_sparse_chunk_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "test.ca2"
            original = struct.pack("<I", ca2.MAGIC) + b"a" * (ca2.CHUNK_SIZE - 4) + b"b" * 100
            ca2.pack_ca2(original, str(source))
            ca2.build_ca2_delta(source, original[:-100] + b"c" * 100, root / "patch", "test")
            mod_merge_loader.cmd_merge([str(root / "patch")], str(root / "merged"))
            self.assertTrue((root / "merged/test.ca2.0001").is_file())
            self.assertFalse((root / "merged/test.ca2.0000").exists())


if __name__ == "__main__":
    unittest.main()
