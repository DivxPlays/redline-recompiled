"""Shared CA2 / BKG archive helpers for Redline Recompiled mod builders.

Every mod builder (eventmod.py, mod_merge_loader.py, per-mod build scripts)
uses these functions so archive reading, writing and delta-patching live in
one place instead of being duplicated in every tool.

Archive format (CA2):
  - 0xC0C0AAAA magic, then a header with an entry table, then the entry data.
  - The file on disk is a chain of 4 MiB zlib streams, each zero-padded to a
    2048-byte boundary. BKGDINST (chunk hashes) must match at runtime or the
    game refuses the archive ("dirty disc").

Sidecar index (BKG1):
  - <archive>.bkg next to <archive>.ca2.  Header: magic "BKG1", version,
    chunk count, last uncompressed chunk length.  Entries: offset,
    compressed length, SHA-1 of the uncompressed chunk.
"""

import hashlib
import os
import struct
import sys
import zlib

MAGIC = 0xC0C0AAAA
CHUNK_SIZE = 4 * 1024 * 1024  # 4 MiB
ALIGN = 2048
BKG_MAGIC = b"BKG1"
BKG_HEADER = "<4s2I"          # magic, version, chunk_count, last_ulen
BKG_ENTRY = "<2I20s"          # offset, comp_len, sha1(20 bytes)


# ---------------------------------------------------------------------------
# Archive read / write
# ---------------------------------------------------------------------------

def unpack_ca2(path):
    """Dekomprimiere eine .ca2/.cab-Datei in die kompletten Archiv-Bytes.

    Liest die zlib-Stream-Kette auf der Platte, konkateniert die
    dekomprimierten Chunks und prüft das CA2-Magic.  Rückgabe: bytes.
    """
    with open(path, "rb") as f:
        raw = f.read()
    pos = 0
    chunks = []
    while pos < len(raw) and raw[pos : pos + 1] == b"\x78":
        z = zlib.decompressobj()
        u = z.decompress(raw[pos:])
        if not z.eof:
            raise ValueError(f"{path}: incomplete zlib stream")
        used = len(raw) - pos - len(z.unused_data)
        pad = len(z.unused_data) - len(z.unused_data.lstrip(b"\0"))
        chunks.append(u)
        pos += used + pad
    data = b"".join(chunks)
    if len(data) < 4 or struct.unpack_from("<I", data, 0)[0] != MAGIC:
        raise ValueError(f"{path}: invalid CA2 magic")
    return data


def unpack_ca2_chunks(path):
    """Wie unpack_ca2, aber Rückgabe: Liste von (offset, comp_bytes, uncomp_bytes)."""
    with open(path, "rb") as f:
        raw = f.read()
    pos = 0
    chunks = []
    while pos < len(raw) and raw[pos : pos + 1] == b"\x78":
        z = zlib.decompressobj()
        u = z.decompress(raw[pos:])
        if not z.eof:
            raise ValueError(f"{path}: incomplete zlib stream")
        used = len(raw) - pos - len(z.unused_data)
        pad = len(z.unused_data) - len(z.unused_data.lstrip(b"\0"))
        chunks.append((pos, raw[pos : pos + used], u))
        pos += used + pad
    data = b"".join(u for _, _, u in chunks)
    if len(data) < 4 or struct.unpack_from("<I", data, 0)[0] != MAGIC:
        raise ValueError(f"{path}: invalid CA2 magic")
    return chunks


def pack_ca2(archive_bytes, out_path):
    """Packe Archiv-Bytes in eine .ca2-Datei (Kette von zlib-Streams).

    Schreibt daneben out_path + ".bkg" (BKG1-Manifest mit allen Chunk-Metadaten).
    """
    os.makedirs(os.path.dirname(os.path.abspath(out_path)) or ".", exist_ok=True)
    chunks = []
    pos = 0
    with open(out_path, "wb") as f:
        for off in range(0, len(archive_bytes), CHUNK_SIZE):
            chunk = archive_bytes[off : off + CHUNK_SIZE]
            co = zlib.compressobj(9)
            z = co.compress(chunk) + co.flush()
            pad = (-len(z)) % ALIGN
            chunks.append((pos, len(z), hashlib.sha1(chunk).digest()))
            f.write(z)
            if pad:
                f.write(b"\0" * pad)
            pos += len(z) + pad
    nchunks = len(chunks)
    last_ulen = len(archive_bytes) - (nchunks - 1) * CHUNK_SIZE if nchunks else 0
    with open(out_path + ".bkg", "wb") as bf:
        bf.write(struct.pack(BKG_HEADER, BKG_MAGIC, nchunks, last_ulen))
        for _, clen, sha1 in chunks:
            bf.write(struct.pack(BKG_ENTRY, _, clen, sha1))
    return chunks


def read_bkg(path):
    """Lese eine .bkg-Datei.

    Rückgabe: (chunk_count, last_ulen, [(offset, clen, sha1), ...]).
    Gibt (0, 0, []) zurück, wenn die Datei fehlt oder ungültig ist.
    """
    if not os.path.exists(path):
        return 0, 0, []
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 12:
        return 0, 0, []
    magic, cn, last_ulen = struct.unpack_from(BKG_HEADER, data, 0)
    if magic != BKG_MAGIC:
        return 0, 0, []
    entries = []
    if len(data) != 12 + cn * 28:
        raise ValueError(f"{path}: invalid BKG length")
    for i in range(cn):
        off, clen, sha1 = struct.unpack_from(BKG_ENTRY, data, 12 + i * 28)
        entries.append((off, clen, sha1))
    return cn, last_ulen, entries


def write_bkg(path, entries, last_ulen):
    """Schreibe eine .bkg-Datei mit den gegebenen Chunk-Einträgen.

    entries: Liste von (offset, clen, sha1).
    """
    os.makedirs(os.path.dirname(os.path.abspath(path)) or ".", exist_ok=True)
    with open(path, "wb") as bf:
        bf.write(struct.pack(BKG_HEADER, BKG_MAGIC, len(entries), last_ulen))
        for off, clen, sha1 in entries:
            bf.write(struct.pack(BKG_ENTRY, off, clen, sha1))


def make_bkg_bytes(ca2_path):
    """Erzeuge BKG1-Bytes für eine vorhandene .ca2-Datei (Rückgabe: bytes)."""
    chunks = unpack_ca2_chunks(ca2_path)
    last_ulen = len(chunks[-1][2]) if chunks else 0
    out = bytearray(struct.pack(BKG_HEADER, BKG_MAGIC, len(chunks), last_ulen))
    for offset, compressed, u in chunks:
        out.extend(struct.pack(BKG_ENTRY, offset, len(compressed), hashlib.sha1(u).digest()))
    return bytes(out)


# ---------------------------------------------------------------------------
# CA2 entry table
# ---------------------------------------------------------------------------

ENTRY_TABLE_OFFSET = 0x12E
ENTRY_SIZE = 24  # hash, off, stored, size, name_off, hdr


def parse_archive(data):
    """Parse eine CA2-Datei (als bytes). Rückgabe: (count, entries).

    Jeder Eintrag: [index, hash, off, stored, size, name_off, hdr, name].
    """
    count = struct.unpack_from("<I", data, 8)[0]
    names_at = ENTRY_TABLE_OFFSET + 24 * count + 4
    entries = []
    for i in range(count):
        h, off, stored, size, name_off, hdr = struct.unpack_from(
            "<6I", data, ENTRY_TABLE_OFFSET + 24 * i
        )
        end = data.find(b"\0", names_at + name_off)
        name = data[names_at + name_off : end].decode("latin-1")
        entries.append([i, h, off, stored, size, name_off, hdr, name])
    return count, entries


def read_member(data, entry):
    """Return the uncompressed bytes for an entry from parse_archive()."""
    _, _, off, stored, size, _, _, _ = entry
    raw = data[off:off + stored]
    if len(raw) != stored or stored > size:
        raise ValueError("Invalid archive member size")
    result = zlib.decompress(raw) if stored < size else raw
    if len(result) != size:
        raise ValueError("Invalid decoded member size")
    return result


def replace_members(data, replacements):
    """Rebuild the table after replacing named members with uncompressed bytes."""
    _, entries = parse_archive(data)
    if not entries:
        raise ValueError("Empty archive")
    unknown = set(replacements) - {e[-1] for e in entries}
    if unknown:
        raise ValueError(f"Unknown archive members: {sorted(unknown)}")
    ordered = sorted(entries, key=lambda e: e[2])
    first = ordered[0][2]
    header = bytearray(data[:first])
    body = bytearray()
    total = first
    for idx, h, off, stored, size, name_off, flags, name in ordered:
        if name in replacements:
            raw = replacements[name]
            compressed = zlib.compress(raw, 9)
            blob = compressed if len(compressed) < len(raw) else raw
            size = len(raw)
        else:
            blob = data[off:off + stored]
        struct.pack_into("<6I", header, ENTRY_TABLE_OFFSET + ENTRY_SIZE * idx,
                         h, first + len(body), len(blob), size, name_off, flags)
        body.extend(blob)
        total += size
    struct.pack_into("<II", header, 16, first + len(body), total)
    return bytes(header + body)


# ---------------------------------------------------------------------------
# Chunk-file naming for patches
# ---------------------------------------------------------------------------

def chunk_data_path(patch_dir, archive_base, chunk_index):
    """Pfad zur Chunk-Ersatzdatei: <archive_base>.<chunk_index:04d>"""
    return os.path.join(patch_dir, f"{archive_base}.{chunk_index:04d}")


def archive_base_of(path):
    """Basisname ohne .ca2/.cab-Erweiterung."""
    for ext in (".ca2", ".cab"):
        if path.lower().endswith(ext):
            return path[: -len(ext)]
    return path


# ---------------------------------------------------------------------------
# Delta patch: write only changed chunks, when each fits its original slot
# ---------------------------------------------------------------------------

def build_ca2_delta(src_ca2, archive_bytes, out_dir, base_name):
    """Schreibe einen Delta-Patch nur für geänderte Chunks.

    src_ca2: Pfad zum Originalarchiv (zur Ermittlung der Chunk-Kapazitäten).
    archive_bytes: die kompletten, modifizierten Archiv-Bytes.
    out_dir: Zielverzeichnis.
    base_name: Basisname für die Ausgabe (z.B. "Mega" -> Mega.ca2.bkg + Mega.ca2.0000).

    Rückgabe: Liste der geänderten Chunk-Indizes.
    Wirft ValueError, wenn ein geänderter Chunk nicht in sein ursprüngliches
    komprimiertes Slot passt (dann muss ein vollständiger Ersatz geschrieben werden).
    """
    with open(src_ca2, "rb") as f:
        raw = f.read()
    original = []
    pos = 0
    while pos < len(raw) and raw[pos : pos + 1] == b"\x78":
        z = zlib.decompressobj()
        data = z.decompress(raw[pos:])
        if not z.eof:
            raise ValueError("Incomplete original CA2 stream")
        used = len(raw) - pos - len(z.unused_data)
        pad = len(z.unused_data) - len(z.unused_data.lstrip(b"\0"))
        original.append((data, pos, used))
        pos += used + pad

    chunks = [
        archive_bytes[i : i + CHUNK_SIZE]
        for i in range(0, len(archive_bytes), CHUNK_SIZE)
    ]
    if not chunks or len(chunks) != len(original):
        raise ValueError("CA2 chunk count changed")
    if os.path.exists(os.path.join(out_dir, f"{base_name}.ca2")):
        raise ValueError("Full CA2 already exists at the output path; rebuild the full archive")

    changed = []
    for i, (old, off, capacity) in enumerate(original):
        if old == chunks[i]:
            continue
        comp = zlib.compress(chunks[i], 9)
        if len(comp) > capacity:
            raise ValueError(f"Chunk {i} exceeds its original compressed size")
        changed.append((i, off, comp, hashlib.sha1(chunks[i]).digest()))

    # Validate every chunk before writing any output.
    os.makedirs(out_dir, exist_ok=True)
    for i, _, comp, _ in changed:
        with open(os.path.join(out_dir, f"{base_name}.ca2.{i:04d}"), "wb") as f:
            f.write(comp)
    last_ulen = len(chunks[-1]) if chunks else 0
    with open(os.path.join(out_dir, f"{base_name}.ca2.bkg"), "wb") as f:
        f.write(struct.pack(BKG_HEADER, BKG_MAGIC, len(changed), last_ulen))
        for i, off, comp, digest in changed:
            f.write(struct.pack(BKG_ENTRY, off, len(comp), digest))
    return [entry[0] for entry in changed]
