"""python tools/test_texpack.py: esrgan()'s failures (tools/texpack.py), with a stand-in for Real-ESRGAN; clamp() and
what goes from a pack made by an older version"""
import contextlib
import io
import os
import sys
import tempfile

import numpy as np
from PIL import Image

import texextract
import texpack

FAKE = '''import os, sys
a = sys.argv[1:]; mode = os.environ["FAKE"]; small = "64" in a
print("[0 Some Card]  queueC=0[1]", file=sys.stderr)
for f in ("a", "b"):
    if mode == "never" or mode in ("memory", "quiet", "always") and (mode == "always" or not small) and f == "b":
        if mode == "never": print("invalid gpu device", file=sys.stderr); sys.exit(-1)
        print("vkAllocateMemory failed -2", file=sys.stderr)
        if mode != "quiet": os._exit(5)
    print(f"{f}.png -> {f}.png done", file=sys.stderr)
'''


def run(exe, mode):
    """(pictures told of, whether it ended in small pieces, the message it stopped with)"""
    os.environ["FAKE"], told, why = mode, [], ""
    texpack.small.clear()
    try:
        texpack.esrgan(exe, "in", os.path.join(os.path.dirname(exe), "out"), None, lambda: told.append(1))
    except SystemExit as e:
        why = str(e)
    return len(told), bool(texpack.small), why


with tempfile.TemporaryDirectory() as d:
    open(os.path.join(d, "fake.py"), "w").write(FAKE)
    exe = os.path.join(d, "fake.cmd")
    open(exe, "w").write(f'@"{sys.executable}" "{os.path.join(d, "fake.py")}" %*\n')
    assert run(exe, "fine") == (2, False, "")
    assert run(exe, "memory") == (2, True, "")  # crashed, then done in small pieces; no picture counted twice
    assert run(exe, "quiet") == (2, True, "")  # exit code 0 after a failed allocation is a failure too
    told, small, why = run(exe, "always")
    assert small and told == 1 and "ran out of graphics memory" in why and "vkAllocateMemory failed -2" in why, why
    told, small, why = run(exe, "never")
    assert not small and "runs Vulkan" in why, why
o = Image.fromarray(np.full((8, 8, 3), 200, np.uint8))
o.putpixel((6, 6), (100, 100, 100))
u = np.full((32, 32, 3), 210, np.uint8)
u[4, 4], u[26, 26] = 20, 120
c = np.asarray(texpack.clamp(o, Image.fromarray(u)))
assert (c[4, 4] == 200).all() and (c[26, 26] == 120).all() and c.max() == 200  # the invented line goes, a real one stays

A, B, C = "A" * 16, "B" * 16, "C" * 16


def pack(files, redo=(A, B)):
    """drop_old() over a pack of {file: age in seconds}: what is left of it; everything else must have been set aside"""
    with tempfile.TemporaryDirectory() as d:
        out, aside = os.path.join(d, "textures", "redline4x"), os.path.join(d, "replaced_textures")
        for where in out, aside:
            os.makedirs(where)
        open(os.path.join(aside, A + ".png"), "w").close()  # an earlier one of the same name stays too
        for f, age in files.items():
            open(os.path.join(out, f), "w").close()
            os.utime(os.path.join(out, f), (1e9 - age, 1e9 - age))
        with contextlib.redirect_stdout(io.StringIO()):
            texpack.drop_old(out, set(redo))
        left = set(os.listdir(out))
        assert {f.rstrip("~") for f in os.listdir(aside)} == set(files) - left | {A + ".png"}
        assert len(os.listdir(aside)) == len(set(files) - left) + 1
        return left


old = {A + ".png": 50, B + ".jpg": 50, C + ".jpg": 50}
assert pack(old) == {C + ".jpg", "v2.txt"}  # stopped part way: marked now
assert pack({**old, "aliases.txt": 40}) == {C + ".jpg", "aliases.txt"}  # whole: marked once it is up to date
assert pack({**old, "aliases.txt": 40, B + ".jpg": 5}) == {B + ".jpg", C + ".jpg", "aliases.txt"}  # made since, or the player's
assert pack({**old, "aliases.txt": 40, "v2.txt": 30}) == {*old, "aliases.txt", "v2.txt"}
assert pack({**old, A + " backup.psd": 60, "aliases.txt": 40}) == {C + ".jpg", A + " backup.psd", "aliases.txt"}

with tempfile.TemporaryDirectory() as d:  # what a stop left in the dump is made again; a list cut short is no crash
    for f, n in (A, 0), (B, 128), (C, 200):
        with open(os.path.join(d, f + ".dds"), "wb") as o:
            o.write(b"x" * n)
    assert texextract.Extractor(d).have == {C}
    for args in ["no game here", d], [d, d]:  # the game's folder is gone, or is something else: said, no list touched
        with open(os.path.join(d, "nopack.txt"), "w") as o:
            o.write(A)
        sys.argv = ["texextract.py", *args]
        try:
            texextract.main()
            raise AssertionError("no game files, and it went on")
        except SystemExit as e:
            assert "drive connected" in str(e.code)
        with open(os.path.join(d, "nopack.txt")) as f:
            assert f.read() == A

for name, want in (("media\\Fonts\\all\\Arial_16.xpr", 1), ("media\\cabs\\MegaXPR.ca2\\hud\\hud_m1r2t.xpr", 1),
                   ("media\\cabs\\MegaXPR.ca2\\hud\\damage_hud.xpr", 0), ("a.ca2\\frontend\\bkgd_main.xpr", 2),
                   ("a.ca2\\frontend\\bkgd_dealership\\bkgd_bmw.xpr", 2), ("a.ca2\\frontend\\gfx_large_decal_bkgd.xpr", 0)):
    assert (1 if texextract.NOPACK.search(name) else 2 if texextract.SOFT.search(name) else 0) == want, name
print("ok")
