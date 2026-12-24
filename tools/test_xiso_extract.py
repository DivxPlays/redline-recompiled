"""python tools/test_xiso_extract.py: unpacking a made-up disc image whole, after a stop part way, and cut short"""
import contextlib
import io
import os
import struct
import tempfile

import xiso_extract
from xiso_extract import MAGIC, SECTOR

FILES = {"default.xbe": b"XBEH" + b"d" * 3000, "Forza.xbe": b"XBEH" + b"f" * 5000, "media/a.dat": b"a" * 4000, "media/b.dat": b""}


def image():
    """an XISO: the volume descriptor at sector 32, the folders' tables, then the files"""
    blobs, at = {}, 40
    for name, data in FILES.items():
        blobs[name], at = at, at + len(data) // SECTOR + 1

    def table(entries):
        """(name, sector, size, attributes) of each; each one's right branch is the next"""
        out = b""
        for i, (name, *at_size_attr) in enumerate(entries):
            n = (14 + len(name) + 3) // 4 * 4
            right = (len(out) + n) // 4 if i + 1 < len(entries) else 0
            out += (struct.pack("<HHIIBB", 0, right, *at_size_attr, len(name)) + name.encode()).ljust(n, b"\0")
        return out
    media = table([(n, blobs["media/" + n], len(FILES["media/" + n]), 0) for n in ("a.dat", "b.dat")])
    root = table([("Forza.xbe", blobs["Forza.xbe"], len(FILES["Forza.xbe"]), 0),  # first, as on the disc
                  ("default.xbe", blobs["default.xbe"], len(FILES["default.xbe"]), 0), ("media", 34, len(media), 0x10)])
    img = bytearray(at * SECTOR)
    for where, data in ((32 * SECTOR, MAGIC + struct.pack("<II", 33, len(root))), (32 * SECTOR + 0x7EC, MAGIC),
                        (33 * SECTOR, root), (34 * SECTOR, media), *((blobs[n] * SECTOR, FILES[n]) for n in FILES)):
        img[where:where + len(data)] = data
    return bytes(img), blobs


def unpack(iso, out):
    """what it says it unpacked, or the message it stopped with"""
    try:
        with contextlib.redirect_stdout(io.StringIO()) as said:
            xiso_extract.extract(iso, out)
        return said.getvalue().split(" files")[0]
    except SystemExit as e:
        return str(e)


def read(name):
    with open(name, "rb") as f:
        return f.read()


def write(name, data):
    with open(name, "wb") as f:
        f.write(data)


def have(out):
    return {os.path.relpath(os.path.join(r, f), out).replace("\\", "/"): read(os.path.join(r, f))
            for r, _, fs in os.walk(out) for f in fs}


with tempfile.TemporaryDirectory() as d:
    iso, out, (img, blobs) = os.path.join(d, "x.iso"), os.path.join(d, "game"), image()
    write(iso, img)
    assert unpack(iso, out) == "extracted 4" and have(out) == FILES
    # nothing missing: a file the player changed stays
    write(os.path.join(out, "media", "a.dat"), b"mod")
    assert unpack(iso, out) == "extracted 0" and have(out)["media/a.dat"] == b"mod"
    # nor does it go when another file is missing
    os.remove(os.path.join(out, "default.xbe"))
    assert unpack(iso, out) == "extracted 1" and have(out) == {**FILES, "media/a.dat": b"mod"}
    # nor when it is the last one there, as a file cut short would be
    os.remove(os.path.join(out, "media", "b.dat"))
    assert unpack(iso, out) == "extracted 1" and have(out) == {**FILES, "media/a.dat": b"mod"}
    # stopped part way by 0.3.0, which wrote in the disc's order: the last file cut short, the ones after it never reached
    os.remove(os.path.join(out, "media", "b.dat"))
    write(os.path.join(out, "media", "a.dat"), FILES["media/a.dat"][:3])
    assert unpack(iso, out) == "extracted 2" and have(out) == FILES
    # another disc's files under the same names
    write(os.path.join(out, "Forza.xbe"), b"XBEHother"), write(os.path.join(out, "media", "a.dat"), b"o" * 9000)
    assert unpack(iso, out) == "extracted 4" and have(out) == FILES
    # an image that ends early: said, and no Forza.xbe to make the folder look whole
    out = os.path.join(d, "cut")
    write(iso, img[:blobs["media/a.dat"] * SECTOR + 100])
    assert "incomplete" in unpack(iso, out) and "Forza.xbe" not in have(out)
print("ok")
