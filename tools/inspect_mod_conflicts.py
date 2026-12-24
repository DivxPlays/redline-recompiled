"""Report conflicts in enabled mods, supplied in load order (last wins)."""
import argparse
from collections import defaultdict
import hashlib
from pathlib import Path
import struct
import sys
import zlib

from ca2_archive import CHUNK_SIZE, parse_archive, read_member, unpack_ca2, unpack_ca2_chunks


def digest(data):
    return hashlib.sha256(data).digest()


def delta_archive(original_chunks, manifest):
    data = manifest.read_bytes()
    if len(data) < 12:
        raise ValueError(f"{manifest}: truncated manifest")
    magic, count, last = struct.unpack_from("<4sII", data)
    if magic != b"BKG1" or not count or len(data) != 12 + count * 28 or not 0 < last <= CHUNK_SIZE:
        raise ValueError(f"{manifest}: invalid manifest")
    slots = {off: i for i, (off, _, _) in enumerate(original_chunks)}
    chunks = [raw for _, _, raw in original_chunks]
    for i in range(count):
        off, size, sha = struct.unpack_from("<II20s", data, 12 + 28 * i)
        if off not in slots:
            raise ValueError(f"{manifest}: unknown offset {off}")
        slot = slots[off]
        path = Path(str(manifest)[:-4] + f".{slot:04d}")
        raw = path.read_bytes()
        expected = last if slot == len(chunks) - 1 else CHUNK_SIZE
        decoded = raw if len(raw) == expected else zlib.decompress(raw)
        if len(raw) != size or len(decoded) != expected or hashlib.sha1(decoded).digest() != sha:
            raise ValueError(f"{path}: invalid chunk")
        chunks[slot] = decoded
    if len(chunks[-1]) != last:
        raise ValueError(f"{manifest}: inconsistent final chunk length")
    return b"".join(chunks)


def inspect(game, mods):
    archives = defaultdict(list)
    loose = defaultdict(list)
    for mod in mods:
        for manifest in sorted(mod.rglob("*.ca2.bkg")):
            rel = manifest.relative_to(mod).as_posix()
            archives[rel[:-4].casefold()].append((mod.name, manifest))
        for file in sorted(mod.rglob("*")):
            if not file.is_file():
                continue
            rel = file.relative_to(mod)
            if rel.parts[0].casefold() != "media" or any(
                rel.as_posix().casefold().startswith(a + ".") or rel.as_posix().casefold() == a
                for a in archives
            ):
                continue
            if file.suffix.lower() in (".bkg", ".bdf") or file.suffix[1:].isdigit():
                continue
            loose[rel.as_posix().casefold()].append((mod.name, file))

    lines = []
    for rel, sources in sorted(archives.items()):
        if len(sources) < 2:
            continue
        # Preserve the original spelling on case-sensitive filesystems.
        original_rel = sources[0][1].relative_to(next(m for m in mods if m.name == sources[0][0]))
        original = game / Path(str(original_rel)[:-4])
        chunks = unpack_ca2_chunks(original)
        base = b"".join(raw for _, _, raw in chunks)
        _, entries = parse_archive(base)
        base_members = {e[-1].casefold(): digest(read_member(base, e)) for e in entries}
        changes = defaultdict(list)
        for name, manifest in sources:
            full = Path(str(manifest)[:-4])
            data = unpack_ca2(full) if full.is_file() else delta_archive(chunks, manifest)
            _, members = parse_archive(data)
            if [e[-1].casefold() for e in members] != [e[-1].casefold() for e in entries]:
                raise ValueError(f"{name}: {rel} changes member names or order")
            for entry in members:
                member = entry[-1].casefold()
                h = digest(read_member(data, entry))
                if h != base_members[member]:
                    changes[member].append((name, h))
        for member, edits in sorted(changes.items()):
            if len({h for _, h in edits}) > 1:
                names = ", ".join(name for name, _ in edits)
                lines.append(f"{rel} | {member} | {names} -> {edits[-1][0]}")
    for rel, sources in sorted(loose.items()):
        if len(sources) > 1 and len({digest(p.read_bytes()) for _, p in sources}) > 1:
            lines.append(f"{rel} | {', '.join(n for n, _ in sources)} -> {sources[-1][0]}")
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("mods", type=Path, nargs="*")
    args = parser.parse_args()
    try:
        lines = inspect(args.game, args.mods)
        args.output.write_text("\n".join(lines or ["No conflicting changes found."]) + "\n", encoding="utf-8")
    except (OSError, ValueError, zlib.error, struct.error) as exc:
        args.output.write_text(f"Conflict scan failed: {exc}\n", encoding="utf-8")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
