"""Convert a legacy BDF1 patch into a CA2 replacement and its BKG index.

Usage: python tools/make_patch.py vanilla.ca2 legacy.bdf output.ca2
Requires bsdiff4. The destination must not already exist.
"""
import hashlib
from pathlib import Path
import struct
import sys
import zlib

from eventmod import MAGIC, make_bkg_bytes, pack_ca2


def convert(vanilla, patch, output):
    import bsdiff4

    vanilla, patch, output = map(Path, (vanilla, patch, output))
    if output.exists() or Path(str(output) + ".bkg").exists():
        raise ValueError("Destination already exists")
    old = vanilla.read_bytes()
    data = patch.read_bytes()
    if len(data) < 50 or data[:6] != b"BDF1\x01\x00":
        raise ValueError("Unsupported patch header")
    if hashlib.sha256(old).digest() != data[6:38]:
        raise ValueError("Vanilla SHA-256 does not match")
    count = struct.unpack_from("<I", data, 46)[0]
    offset = 50 + count * 28
    if offset + 8 > len(data):
        raise ValueError("Truncated patch")
    result = bsdiff4.patch(old, data[offset:])
    if len(result) != struct.unpack_from("<Q", data, 38)[0]:
        raise ValueError("Unexpected patch result size")
    if result[:4] == struct.pack("<I", MAGIC):
        pack_ca2(result, str(output))
    elif result[:1] == b"\x78":
        # Verify the complete CA2 stream before accepting a compressed result.
        pos, chunks = 0, []
        while pos < len(result) and result[pos:pos + 1] == b"\x78":
            z = zlib.decompressobj()
            chunks.append(z.decompress(result[pos:]))
            if not z.eof:
                raise ValueError("Incomplete CA2 stream")
            used = len(result) - pos - len(z.unused_data)
            pad = len(z.unused_data) - len(z.unused_data.lstrip(b"\0"))
            pos += used + pad
        if not chunks or chunks[0][:4] != struct.pack("<I", MAGIC):
            raise ValueError("Invalid CA2 archive")
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(result)
        Path(str(output) + ".bkg").write_bytes(make_bkg_bytes(str(output)))
    else:
        raise ValueError("Patch does not produce a CA2 archive")
    print(f"Converted to {output} and {output}.bkg")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    try:
        convert(*sys.argv[1:])
    except (ValueError, OSError, ImportError) as exc:
        sys.exit(str(exc))
