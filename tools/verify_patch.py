from pathlib import Path
#!/usr/bin/env python3
"""Verify the CheatMod patch: BKG manifest + chunk 0 decompression + CareerCarGift check."""
import struct
import zlib

PATCH_DIR = str(Path(__file__).resolve().parents[1] / 'mods/CheatMod/media/cabs')

# Verify .bkg file
bkg_path = f"{PATCH_DIR}\\Mega.bkg"
bkg = open(bkg_path, "rb").read()
magic = bkg[0:4]
cn, last_ulen = struct.unpack_from("<2I", bkg, 4)
print(f"BKG: magic={magic}, chunk_count={cn}, last_ulen={last_ulen}")
for i in range(cn):
    off, clen, sha1 = struct.unpack_from("<2I20s", bkg, 12 + i * 28)
    print(f"  Chunk {i}: offset=0x{off:06X}, comp_len={clen}, sha1={sha1.hex()}")

# Verify .0000 file decompresses correctly
chunk0_path = f"{PATCH_DIR}\\Mega.0000"
chunk0 = open(chunk0_path, "rb").read()
u = zlib.decompress(chunk0)
print(f"\nChunk 0 decompressed: {len(u)} bytes")
print(f"First 4 bytes (magic): 0x{struct.unpack_from('<I', u, 0)[0]:08X}")

# Check that CareerCarGift is in the decompressed chunk 0
p = 0
count = 0
while True:
    p = u.find(b"\x78\xda", p)
    if p == -1:
        break
    try:
        z = zlib.decompressobj()
        data = z.decompress(u[p : p + 200000])
        if b"RarityRegionDef" in data:
            cg = data.count(b'CareerCarGift="true"')
            tr = data.count(b"<Rewards")
            print(f"  Rarity XML at 0x{p:06X}: CareerCarGift=\"true\" x{cg}, <Rewards> x{tr}")
            count += 1
    except Exception:
        pass
    p += 1
print(f"\nTotal RarityRegionDef XMLs with CareerCarGift=\"true\": {count}")