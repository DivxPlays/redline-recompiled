#!/usr/bin/env python3
r"""Mod Merge Loader for Redline Recompiled.

Erstellt Mod-Patches, die nur die geänderten Chunks vs. Vanilla enthalten
(statt eines kompletten .ca2/.cab-Archivs), und merged mehrere Patches
zu einem einzigen Archiv.

Ein Patch-Verzeichnis sieht so aus:
    mods\\MeinMod\\
        media\\cabs\\Mega.ca2.bkg     <-- BKG1-Manifest (nur geänderte Chunks)
        media\\cabs\\Mega.ca2.0000    <-- Ersatz-Chunk 0 (roh, komprimiert)
        media\\cabs\\Mega.ca2.0007    <-- Ersatz-Chunk 7 (roh, komprimiert)

Befehle:
    patch  <vanilla.ca2> <modded.ca2> <out_mod_dir/>
           Erzeugt einen Patch mit nur den geänderten Chunks.

    merge  <patch_dir1> <patch_dir2> ... <out_dir/>
           Merged mehrere Patch-Verzeichnisse (späteres Verzeichnis gewinnt
           pro Chunk-Index).

    build  <vanilla.ca2> <patch_dir1> <patch_dir2> ... <out.ca2> <out.bkg>
           Baut ein komplettes Archiv aus Vanilla + Patches (späteres Patch
           gewinnt pro Chunk-Index). Das resultierende .ca2/.bkg kann direkt
           unter mods\<mod>\media\cabs\ abgelegt werden.

Hintergrund:
    Forzas BKGDINST-Tabelle (XBE-Section) prüft beim Start die Chunk-Hashes
    jedes installierten Archivs (hdd\Partition4\mega.cab etc.). Stimmt eine
    Hash nicht, wirft das Spiel einen dirty-disc-Fehler und lädt das Archiv
    nicht. mods_bkgdinst() in runtime/file.c patcht die BKGDINST-Tabelle im
    Speicher mit den Chunk-Metadaten aus den .bkg-Sidecars der aktiven Mods.
    Dieser Merge-Loader erlaubt es, dass mehrere Mods gleichzeitig Chunks
    desselben Archivs ersetzen – ohne dass je ein Mod ein komplettes Archiv
    vorhalten muss.
"""

import hashlib
import os
import re
import struct
import sys
import zlib

CHUNK_SIZE = 4 * 1024 * 1024  # 4 MiB
ALIGN = 2048
CA2_MAGIC = 0xC0C0AAAA
BKG_MAGIC = b"BKG1"
BKG_HEADER = "<4s2I"          # magic, version, chunk_count, last_ulen
BKG_ENTRY = "<2I20s"          # offset, comp_len, sha1(20 bytes)


# ---------------------------------------------------------------------------
# Archive helpers (zlib stream chain, same format as tools/eventmod.py)
# ---------------------------------------------------------------------------

from ca2_archive import (unpack_ca2_chunks as unpack_ca2, pack_ca2, read_bkg,
                         write_bkg, chunk_data_path, archive_base_of, build_ca2_delta)


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------

def cmd_patch(vanilla_path, modded_path, output_dir):
    """Erzeuge einen Patch mit nur den geänderten Chunks."""
    data = b"".join(chunk[2] for chunk in unpack_ca2(modded_path))
    base = os.path.splitext(os.path.basename(vanilla_path))[0]
    changed = build_ca2_delta(vanilla_path, data, output_dir, base)
    print(f"[mod-merge-loader] patch: {len(changed)} chunks changed -> {output_dir}")


def _patch_entries(patch_dir):
    """Liest ein Patch-Verzeichnis und gibt zurück:
    (archive_base, [(chunk_index, offset, clen, sha1, cpath), ...])
    
    Die Ersatzdateien heißen <archive_base>.XXXX (XXXX = Archiv-Chunk-Index).
    Wir matchen sie zu den .bkg-Einträgen per SHA-1 des dekomprimierten Chunks,
    sodass auch bei nicht aufeinanderfolgenden Chunk-Indizes die richtige
    Ersatzdatei gefunden wird.
    """
    bkg_path = None
    for fn in os.listdir(patch_dir):
        if fn.lower().endswith(".bkg"):
            bkg_path = os.path.join(patch_dir, fn)
            break
    if not bkg_path:
        return None, []

    cn, lu, entries = read_bkg(bkg_path)
    if cn == 0:
        return None, []

    bkg_name = os.path.basename(bkg_path)  # z.B. "Mega.ca2.bkg"
    if bkg_name.lower().endswith(".bkg"):
        bkg_name = bkg_name[:-4]  # -> "Mega.ca2" (Erweiterung behalten)
    archive_base = bkg_name

    # Baue Mapping: sha1(dekomprimiert) -> (chunk_index, cpath)
    # chunk_index wird aus dem Dateinamen <base>.XXXX geparst.
    chunk_by_sha1 = {}
    for fn in os.listdir(patch_dir):
        if fn.lower().endswith(".bkg"):
            continue
        cpath = os.path.join(patch_dir, fn)
        if not os.path.isfile(cpath):
            continue
        # Parse chunk index from filename: <archive_base>.XXXX (z.B. "Mega.ca2.0000")
        m = re.match(r".*\.(\d{4})$", fn)
        chunk_index = int(m.group(1)) if m else None
        try:
            with open(cpath, "rb") as f:
                comp = f.read()
            u = zlib.decompress(comp)
            chunk_by_sha1[hashlib.sha1(u).digest()] = (chunk_index, cpath)
        except Exception:
            continue

    result = []
    for off, clen, sha1 in entries:
        entry = chunk_by_sha1.get(sha1)
        if entry:
            chunk_index, cpath = entry
            result.append((chunk_index, off, clen, sha1, cpath))

    return archive_base, result


def cmd_merge(patch_dirs, output_dir):
    """Merged mehrere Patch-Verzeichnisse (späteres Verzeichnis gewinnt pro Chunk-Offset)."""
    merged = {}  # offset -> (cpath, offset, clen, sha1)
    last_ulen = 0
    archive_base = None

    for patch_dir in patch_dirs:
        base, entries = _patch_entries(patch_dir)
        if base is None:
            continue
        if archive_base is not None and base.lower() != archive_base.lower():
            raise ValueError("Patch directories refer to different archives")
        archive_base = base
        # last_ulen vom letzten Patch übernehmen
        bkg_path = None
        for fn in os.listdir(patch_dir):
            if fn.lower().endswith(".bkg"):
                bkg_path = os.path.join(patch_dir, fn)
                break
        if bkg_path:
            _, lu, _ = read_bkg(bkg_path)
            last_ulen = lu

        for chunk_index, off, clen, sha1, cpath in entries:
            merged[off] = (cpath, off, clen, sha1, chunk_index)

    os.makedirs(output_dir, exist_ok=True)
    if archive_base is None:
        sys.exit("merge: keine .bkg-Dateien in den Patch-Verzeichnissen gefunden")

    # Sortiere nach Offset und schreibe
    sorted_offs = sorted(merged.keys())
    out_entries = []
    for off in sorted_offs:
        cpath, _, clen, sha1, chunk_index = merged[off]
        if os.path.isfile(cpath):
            with open(cpath, "rb") as f:
                chunk_data = f.read()
            if chunk_index is None:
                raise ValueError("Invalid chunk filename")
            out_cpath = chunk_data_path(output_dir, archive_base, chunk_index)
            with open(out_cpath, "wb") as f:
                f.write(chunk_data)
            out_entries.append((off, len(chunk_data), sha1))

    write_bkg(os.path.join(output_dir, archive_base + ".bkg"), out_entries, last_ulen)
    print(
        f"[mod-merge-loader] merge: {len(out_entries)} chunks -> {output_dir}"
    )


def cmd_build(vanilla_path, patch_dirs, output_ca2, output_bkg):
    """Baue ein komplettes Archiv aus Vanilla + Patches (späteres Patch gewinnt)."""
    vanilla = unpack_ca2(vanilla_path)
    nchunks = len(vanilla)
    merged = list(vanilla)  # (offset, comp_bytes, uncomp_bytes)

    for patch_dir in patch_dirs:
        base, entries = _patch_entries(patch_dir)
        if base is None:
            continue

        for chunk_index, off, clen, sha1, cpath in entries:
            if chunk_index is None or chunk_index >= nchunks:
                continue
            if os.path.isfile(cpath):
                with open(cpath, "rb") as f:
                    chunk_data = f.read()
                u = zlib.decompress(chunk_data)
                voff, vcomp, vunc = merged[chunk_index]
                merged[chunk_index] = (voff, chunk_data, u)

    archive_bytes = b"".join(u for _, _, u in merged)
    pack_ca2(archive_bytes, output_ca2)
    # pack_ca2 schreibt schon output_ca2.bkg; wenn output_bkg anders heißt, kopieren
    if output_bkg != output_ca2 + ".bkg":
        import shutil
        shutil.copy(output_ca2 + ".bkg", output_bkg)
    print(
        f"[mod-merge-loader] build: {nchunks} chunks -> {output_ca2} (+ {output_bkg})"
    )


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)

    cmd = sys.argv[1]
    try:
        if cmd == "patch" and len(sys.argv) == 5:
            cmd_patch(sys.argv[2], sys.argv[3], sys.argv[4])
        elif cmd == "merge" and len(sys.argv) >= 4:
            cmd_merge(sys.argv[2:-1], sys.argv[-1])
        elif cmd == "build" and len(sys.argv) >= 6:
            cmd_build(sys.argv[2], sys.argv[3:-2], sys.argv[-2], sys.argv[-1])
        else:
            print("Unbekannter Befehl oder falsche Argumentanzahl")
            print(__doc__)
            sys.exit(1)
    except FileNotFoundError as e:
        sys.exit(f"[mod-merge-loader] datei nicht gefunden: {e}")
    except Exception as e:  # noqa: BLE001
        sys.exit(f"[mod-merge-loader] fehler: {e}")


if __name__ == "__main__":
    main()
