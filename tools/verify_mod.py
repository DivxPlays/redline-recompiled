"""Validate CA2 mod files before launch. Pass mod roots or archive directories.

Overlapping archives are reported as potential conflicts. The runtime merges
members, so chunk overlap alone cannot establish a conflict.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys
import zlib

from ca2_archive import BKG_MAGIC, CHUNK_SIZE, make_bkg_bytes, unpack_ca2_chunks


def verify_mod(root, game=None):
    errors = []
    archives = set()
    root = Path(root)
    if not root.is_dir():
        return [f"{root}: directory not found"], archives
    manifests = sorted(root.rglob("*.ca2.bkg"))
    for manifest in manifests:
        relative = manifest.relative_to(root).as_posix().casefold()
        archives.add(relative[:-4])
        archive = Path(str(manifest)[:-4])
        try:
            data = manifest.read_bytes()
            if len(data) < 12:
                raise ValueError("truncated BKG header")
            magic, count, last = struct.unpack_from("<4sII", data)
            if magic != BKG_MAGIC or not count or not 0 < last <= CHUNK_SIZE:
                raise ValueError("invalid BKG header")
            if len(data) != 12 + count * 28:
                raise ValueError("invalid BKG entry count")
            if archive.is_file():
                if make_bkg_bytes(str(archive)) != data:
                    raise ValueError("full archive index does not match CA2")
                continue
            slots = None
            if game is not None:
                original = Path(game) / manifest.relative_to(root).with_suffix("")
                slots = {off: i for i, (off, _, _) in enumerate(unpack_ca2_chunks(original))}
            chunks = {}
            for chunk in archive.parent.glob(archive.name + ".[0-9][0-9][0-9][0-9]"):
                raw = chunk.read_bytes()
                try:
                    decoded = zlib.decompress(raw)
                except zlib.error:
                    decoded = raw
                chunks[int(chunk.suffix[1:])] = (len(raw), len(decoded), hashlib.sha1(decoded).digest())
            for i in range(count):
                off, size, digest = struct.unpack_from("<II20s", data, 12 + 28 * i)
                if off % 2048 or not size:
                    raise ValueError(f"invalid chunk offset/size at entry {i}")
                if slots is not None:
                    if off not in slots or slots[off] not in chunks:
                        raise ValueError(f"missing chunk for offset {off}")
                    candidates = [chunks[slots[off]]]
                else:
                    candidates = chunks.values()
                if not any(n == size and h == digest and 0 < u <= CHUNK_SIZE
                           for n, u, h in candidates):
                    raise ValueError(f"no matching chunk for BKG entry {i}")
        except (OSError, ValueError, zlib.error, struct.error, OverflowError) as exc:
            errors.append(f"{manifest}: {exc}")
    for archive in root.rglob("*.ca2"):
        if not Path(str(archive) + ".bkg").is_file():
            errors.append(f"{archive}: missing .bkg index")
    return errors, archives


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, help="original game directory for exact delta offset checks")
    parser.add_argument("mods", nargs="+", type=Path)
    args = parser.parse_args()
    errors = []
    owners = {}
    for mod in args.mods:
        problems, archives = verify_mod(mod, args.game)
        errors.extend(problems)
        for archive in archives:
            owners.setdefault(archive, []).append(mod)
    for archive, mods in sorted(owners.items()):
        if len(mods) > 1:
            print(f"Warning: {archive} shared by {', '.join(map(str, mods))}; "
                  "runtime merges members, later mods win on member conflicts.")
    for error in errors:
        print(f"Error: {error}")
    print(f"Checked {len(args.mods)} mod directories, {len(errors)} error(s).")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
