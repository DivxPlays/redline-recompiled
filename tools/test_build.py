"""python tools/test_build.py: what build.py compiles after an update, whatever the files' times say, and after a stop
part way"""
import contextlib
import os
import tempfile

import build

RELEASE, BUILT = 1e9, 2e9  # an update's files can be older than the build they are unzipped over


def put(path, text, when=RELEASE):
    with open(path, "w") as f:
        f.write(text)
    os.utime(path, (when, when))


def compiled(stop=3, cpp=True):
    """what one build compiles; stopped (the launcher's Cancel) after so many files"""
    todo = build.stale(["a.c", "b.c"], "obj", ["x.h"], ".o")
    todo += build.stale(["c.cpp"], "obj", ["x.h"], ".o") if cpp else []
    for src in todo[:stop]:
        put("obj/" + src[0] + ".o", src, BUILT)
    return todo


with tempfile.TemporaryDirectory() as d, contextlib.chdir(d):
    os.mkdir("obj")
    for f in "a.c", "b.c", "c.cpp", "x.h":
        put(f, "0.4.0")
        put("obj/" + f[0] + ".o", "0.3.0's", BUILT)  # it left no note of what they were made from
    assert compiled() == ["a.c", "b.c", "c.cpp"], "0.3.0's objects would be linked into 0.4.0"
    assert compiled() == []
    put("a.c", "0.4.1")
    assert compiled() == ["a.c"], "a patch left out"
    os.utime("x.h", (BUILT + 9, BUILT + 9))  # an update with the same x86.h: the lifted code takes minutes
    assert compiled() == []
    put("obj/b.o", "0.3.0's", BUILT + 1)  # back to 0.3.0, whose build.py keeps no note, and to this version again
    put("b.c", "0.4.0", BUILT + 2)  # (lift.py's files: written anew when their text changes)
    assert compiled() == ["b.c"], "0.3.0's object under this version's note"
    put("x.h", "0.4.2")
    assert compiled(stop=1) == ["a.c", "b.c", "c.cpp"]
    assert not os.path.exists("obj/b.o"), "an old object left to link after a stop"
    assert compiled(stop=1) == ["b.c", "c.cpp"]  # Try again carries on
    put("x.h", "0.4.3")  # the next version, before that one was whole
    assert compiled() == ["a.c", "b.c", "c.cpp"]
    os.remove("obj/b.o")
    assert compiled() == ["b.c"]

    os.makedirs("build"), os.makedirs("third_party/SDL3/lib")
    build.SDK_DLLS = ["big.dll"]
    put("third_party/SDL3/lib/SDL3.dll", "sdl"), put("big.dll", "whole"), put("build/big.dll", "who\0\0", BUILT)
    build.copy_dlls()
    with open("build/big.dll") as f:
        assert f.read() == "whole", "a copy cut short by a stop stays for good"
print("ok")
