"""Incremental build: runtime/*.c -> build/redline.exe (no game code), recomp/*.c -> build/forza_recomp.dll (the
lifted game, which the exe loads; x86.h).

A source is recompiled when its .obj is missing or was made from another text of the source or of a header it depends
on (lifted code: runtime/x86.h and recomp/funcs.h; runtime code: runtime/*.h), or with other flags or another zig.
Stale files compile in one parallel cl /MP run.

With --zig it builds with zig (clang, lld, mingw-w64 and Windows' own C runtime: nothing to install), from
build/tools/ (the launcher fetches it); players' builds use it, Visual Studio is for development.

Usage: python tools/build.py              the game (build/redline.exe and build/forza_recomp.dll)
       python tools/build.py --runtime    only build/redline.exe and its exports (needs no game files)
       python tools/build.py --launcher   only the launcher (RedlineLauncher.exe at the root; needs no game files)
       python tools/build.py --zig        the game, with zig instead of Visual Studio
"""
import concurrent.futures
import ctypes
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = None
PROFILE_ID = None
VSWHERE = os.path.expandvars(r"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe")
# 4101/4102 unused locals/labels, 4244/4146 narrowing and unsigned negation are inherent to lifted code
CFLAGS = ["/nologo", "/c", "/MP", "/O2", "/W3", "/wd4101", "/wd4102", "/wd4244", "/wd4146", "/wd4100",
          "/D_CRT_SECURE_NO_WARNINGS", "/Iruntime", "/Irecomp", "/Ithird_party/SDL3/include", "/Ithird_party/dlss/include",
          "/Ithird_party/fsr/api/include",  # the FSR SDK's own layout: its headers include each other by it
          "/Ithird_party/fsr/upscalers/include", "/Ithird_party/zlib/zlib-1.3.1"]
# the upscalers' vendor files (tools/fetch_sdks.py downloads them: not in the repository) and the DLLs the game needs
SDK_DLLS = ["third_party/dlss/bin/nvngx_dlss.dll", "third_party/fsr/bin/amd_fidelityfx_loader_dx12.dll",
            "third_party/fsr/bin/amd_fidelityfx_upscaler_dx12.dll"]

ZIG = os.path.join(ROOT, "build", "tools", "zig-0.14.1", "zig-x86_64-windows-0.14.1", "zig.exe")
ZIG_FLAGS = ["-target", "x86_64-windows-gnu", "-O2", "-g", "-gcodeview", "-D_CRT_SECURE_NO_WARNINGS", "-Iruntime",
             "-Irecomp", "-Ithird_party/SDL3/include", "-Ithird_party/dlss/include", "-Ithird_party/fsr/api/include",
             "-Ithird_party/fsr/upscalers/include", "-Ithird_party/zlib/zlib-1.3.1", "-Wno-everything"]
# what the runtime's #pragma comment(lib) names, which zig's linker does not read (onecore and synchronization by the
# API sets that hold VirtualAlloc2, MapViewOfFile3 and WaitOnAddress)
ZIG_LIBS = ["-ld3d11", "-ld3d12", "-ld3dcompiler_47", "-ldbghelp", "-ldxgi", "-ldxguid", "-lgdi32", "-lmfplat",
            "-lmfreadwrite", "-lmfuuid", "-lole32", "-lshell32", "-lshlwapi", "-luser32", "-lwindowscodecs", "-lwinmm",
            "-lapi-ms-win-core-memory-l1-1-6", "-lapi-ms-win-core-synch-l1-2-0"]
# NGX's static library (DLSS) asks for Visual Studio's runtime libraries; what it uses is in runtime/msvc_shim.c
NGX_DEFAULTLIBS = ["libLIBCMT.a", "liblibcpmt.a", "libOLDNAMES.a", "libuuid.a"]


def vcvars():
    """vcvars64.bat of the newest Visual Studio with the C++ tools, as vswhere finds it."""
    if os.path.exists(VSWHERE):
        out = subprocess.run([VSWHERE, "-latest", "-products", "*", "-requires",
                              "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-find",
                              r"VC\Auxiliary\Build\vcvars64.bat"], capture_output=True, text=True).stdout.split("\n")
        if out[0].strip():
            return out[0].strip()
    cache = os.path.join(ROOT, "build", "vcvars.json")
    if os.path.exists(cache):
        saved = json.load(open(cache))
        bat = saved.get("vcvars", "")
        if bat and os.path.exists(bat) and has_cl(saved.get("env", {})):
            return bat
    for root in (os.environ.get("ProgramFiles"), os.environ.get("ProgramFiles(x86)")):
        if not root:
            continue
        found = sorted(glob.glob(os.path.join(root, "Microsoft Visual Studio", "*", "*", "VC", "Auxiliary", "Build", "vcvars64.bat")), reverse=True)
        if found:
            return found[0]
    sys.exit("Visual Studio's C++ build tools were not found (https://visualstudio.microsoft.com/visual-cpp-build-tools/)")


def has_cl(env):
    return shutil.which("cl", path=env.get("PATH") or env.get("Path")) is not None


def msvc_env():
    """Environment after vcvars64.bat, cached in build/vcvars.json while it is the same vcvars64.bat and cl.exe is still
    there (a Visual Studio installed, updated or removed after a failed try made the old one wrong: GitHub #18)."""
    bat = vcvars()
    cache = os.path.join(ROOT, "build", "vcvars.json")
    if os.path.exists(cache):
        saved = json.load(open(cache))
        if saved.get("vcvars") == bat and has_cl(saved.get("env", {})):
            return saved["env"]
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    mark = "--- environment ---"  # /d: no cmd AutoRun scripts; what vcvars64 prints is kept to say why it failed
    out = subprocess.run(f'cmd /d /c ""{bat}" & echo {mark}& set"', capture_output=True, text=True, shell=True)
    said, _, sets = out.stdout.partition(mark)
    env = dict(line.split("=", 1) for line in sets.splitlines() if "=" in line)
    if "INCLUDE" not in env or not has_cl(env):
        sys.exit(f"{bat} did not set up the C++ compiler (cl.exe). It said:\n{said.strip()}\n{out.stderr.strip()}\n"
                 "Repair or reinstall \"Desktop development with C++\" in the Visual Studio Installer.")
    json.dump({"vcvars": bat, "env": env}, open(cache, "w"))
    return env


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def stale(sources, obj_dir, deps, ext=".obj", flags=()):
    """The sources to compile: with no object, or one made from something else, as obj_dir/made_from.json tells. Not by
    file times: a release's files carry its time, which can be older than the player's last build, and the old objects
    then passed for the new version's. They go before the new note is written, so that after a build stopped part way
    the missing ones are what is left to compile, and none of an older version can be linked."""
    note = os.path.join(obj_dir, "made_from.json")
    try:
        with open(note) as f:
            made = json.load(f)
    except (OSError, ValueError):  # none (0.3.0 and before), or not whole
        made = {}
    common = [os.path.basename(os.path.dirname(ZIG)), CFLAGS, ZIG_FLAGS, list(flags), *map(digest, sorted(deps))]
    common = hashlib.sha256(repr(common).encode()).hexdigest()
    out = []
    for src in sources:
        name = os.path.splitext(os.path.basename(src))[0] + ext
        obj, of = os.path.join(obj_dir, name), digest(src) + common
        # older than its source: a commit from before these notes was built in between (with Visual Studio)
        if made.get(name) != of or not os.path.exists(obj) or os.path.getmtime(obj) < os.path.getmtime(src):
            out.append(src)
            if os.path.exists(obj):
                os.remove(obj)
        made[name] = of
    if out:
        with open(note + ".part", "w") as f:
            json.dump(made, f)
        os.replace(note + ".part", note)
    return out


def run(cmd, env):
    # resolve against MSVC's PATH: CreateProcess searches ours, where Git's coreutils `link` may come first
    exe = shutil.which(cmd[0], path=env.get("PATH") or env.get("Path"))
    if not exe:
        sys.exit(f"{cmd[0]} not found on the MSVC PATH")
    # MSVC tools can emit text in the active Windows code page, not UTF-8. Decode lossily so an
    # unrepresentable diagnostic doesn't break the reader thread and leave stdout as None.
    r = subprocess.run([exe, *cmd[1:]], cwd=ROOT, env=env, capture_output=True, encoding="mbcs", errors="replace")
    lines = [l for l in ((r.stdout or "") + (r.stderr or "")).splitlines()
             if l.strip() and not l.strip().endswith(".c")]  # cl echoes every file name
    if lines:
        print("\n".join(lines))
    if r.returncode:
        sys.exit(f"{cmd[0]} failed")


def icon(env):
    """build/redline.res: the emblem (launcher/redline.ico, from tools/make_icon.py) for both programs' icons."""
    os.makedirs("build", exist_ok=True)
    run(["rc", "/nologo", "/fo", "build\\redline.res", "launcher\\redline.rc"], env)
    return "build\\redline.res"


def launcher(env):
    os.makedirs("build/launcher", exist_ok=True)
    output = os.environ.get("REDLINE_LAUNCHER_OUTPUT", "RedlineLauncher.exe")
    run(["cl", "/nologo", "/O2", "/W3", "/D_CRT_SECURE_NO_WARNINGS", "/Fobuild\\launcher\\", "launcher/launcher.cpp",
         "/link", "/SUBSYSTEM:WINDOWS", "/out:" + output, icon(env)], env)
    print("built " + output)


def exports():
    """build/redline.def: what the game DLL imports from the runtime (x86.h's RT_API): its helpers, the guest lock's
    waiter count, and every hle_ function the lifter calls in place of a game function."""
    names = ["x86_call_indirect", "x86_unimpl", "trace_enter", "x86_fault", "x86_ld80", "x86_st80", "x86_rdtsc",
             "x86_out", "x86_in", "x86_cpuid", "mmio_read", "mmio_write", "gil_yield", "g_gil_waiters DATA"]
    hle_path = f"runtime/profiles/{PROFILE}/hle.txt"
    for line in open(hle_path):  # the selected XBE's HLE list: `Name` or `0xVA Name`, # comments
        if line.split("#")[0].split():
            names.append("hle_" + line.split("#")[0].split()[-1])
    text = "EXPORTS\n" + "".join(f"    {n}\n" for n in names)
    path = f"build/{PROFILE}/redline.def"
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if not os.path.exists(path) or open(path).read() != text:
        open(path, "w").write(text)
    return path


def sdks():
    if not all(os.path.exists(f) for f in SDK_DLLS + ["third_party/dlss/lib/nvsdk_ngx_s.lib"]):
        if subprocess.run([sys.executable, "tools/fetch_sdks.py"]).returncode:
            sys.exit(1)  # its last line says why, and is the launcher's headline: no traceback after it


def copy_dlls():
    """the DLLs the game runs with, beside it"""
    shutil.copy2("third_party/SDL3/lib/SDL3.dll", "build/SDL3.dll")
    for dll in SDK_DLLS:
        dest = os.path.join("build", os.path.basename(dll))
        # !=, not <: a copy gets the DLL's time last, so one cut short by a stop has a newer time (and the full size)
        if not os.path.exists(dest) or os.path.getmtime(dest) != os.path.getmtime(dll):
            shutil.copy2(dll, dest)


def runtime(env):
    """build/redline.exe (the runtime, no game code) and build/redline.lib, its exports for the game DLL."""
    sdks()
    obj_dir = f"build/runtime/{PROFILE}"
    flags = [*CFLAGS, f"/DRECOMP_FORZA_PROFILE={PROFILE_ID}"]
    headers = glob.glob("runtime/*.h") + ["recomp/bspatch.h"]
    # Include bspatch.c and zlib sources for binary diff patching and CA2 writing
    zlib_sources = sorted(glob.glob("third_party/zlib/zlib-1.3.1/*.c"))
    todo = stale(sorted(glob.glob("runtime/*.c")) + ["recomp/bspatch.c"] + zlib_sources, obj_dir, headers)
    if todo:
        os.makedirs(obj_dir, exist_ok=True)
        run(["cl", *flags, "/Z7", f"/Fo{obj_dir}\\", f"/Fd{obj_dir}\\", *todo], env)
    cpp = sorted(glob.glob("runtime/*.cpp"))  # the parts the vendors' C++ headers need (dlss.cpp, fsr3.cpp)
    todo = stale(cpp, obj_dir, headers)
    if todo:
        os.makedirs(obj_dir, exist_ok=True)
        run(["cl", *flags, "/EHsc", "/Z7", f"/Fo{obj_dir}\\", f"/Fd{obj_dir}\\", *todo], env)
    # a Windows program: no console window beside the game (its output goes to the launcher's log)
    run(["link", "/nologo", "/DEBUG", "/MAP:build\\redline.map", "/SUBSYSTEM:WINDOWS", "/ENTRY:mainCRTStartup", "/out:build\\redline.exe",
         f"/DEF:{exports()}", *glob.glob(f"{obj_dir}/*.obj"), "third_party/SDL3/lib/SDL3.lib",
         "third_party/dlss/lib/nvsdk_ngx_s.lib", icon(env)],
        env)
    copy_dlls()
    print("built build\\redline.exe")


def game(env):
    """build/forza_recomp.dll: the lifted code in recomp/, importing the runtime's exports (build/redline.lib)."""
    recomp = sorted(glob.glob("recomp/*.c"))
    obj_dir = f"build/recomp/{PROFILE}"
    os.makedirs(obj_dir, exist_ok=True)
    todo = stale(recomp, obj_dir, ["runtime/x86.h", "recomp/funcs.h"])  # all lifted code includes
    dll = "build/forza_recomp.dll"
    if todo:
        print(f"compiling {len(todo)} of {len(recomp)} recomp files")
        # /Zi: line info maps a host crash address back to the lifted line and its guest-address comment
        run(["cl", *CFLAGS, "/DGAME_DLL", "/Z7", "/FS", "/Fobuild\\recomp\\", "/Fdbuild\\recomp\\", *todo], env)
    parts = [*glob.glob("build/recomp/*.obj"), "build/redline.lib"]
    # not only after compiling: a build stopped before this link has nothing left to compile
    if not os.path.exists(dll) or os.path.getmtime(dll) < max(map(os.path.getmtime, parts)):
        run(["link", "/nologo", "/DLL", "/DEBUG", f"/out:{dll}", *parts], env)
    print("built build\\forza_recomp.dll")


def zig(args):
    """run zig; its output, and stop if it failed"""
    r = subprocess.run([ZIG, *args], cwd=ROOT, capture_output=True, text=True)
    if (r.stdout + r.stderr).strip():
        print((r.stdout + r.stderr).strip())
    if r.returncode:
        sys.exit(f"zig {args[0]} failed")


def jobs():
    """compiles at once: one a CPU, as free memory allows (the biggest lifted file took 1.4 GB with clang)"""
    class Mem(ctypes.Structure):
        _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + \
                   [(n, ctypes.c_ulonglong) for n in ("total", "avail", "tpage", "apage", "tvirt", "avirt", "ext")]
    m = Mem(length=ctypes.sizeof(Mem))
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
    return max(1, min(os.cpu_count() or 1, int(m.avail / 1.5e9)))


def zig_compile(sources, obj_dir, flags):
    """each source to obj_dir/<name>.o, several at once; stops with the first failing file's errors"""
    def one(src):
        obj = os.path.join(obj_dir, os.path.splitext(os.path.basename(src))[0] + ".o")
        return src, subprocess.run([ZIG, "c++" if src.endswith(".cpp") else "cc", *ZIG_FLAGS, *flags, "-c", src,
                                    "-o", obj], cwd=ROOT, capture_output=True, text=True)
    with concurrent.futures.ThreadPoolExecutor(jobs()) as pool:
        failed = [(src, r) for src, r in pool.map(one, sources) if r.returncode]
    if failed:
        print((failed[0][1].stdout + failed[0][1].stderr).strip())
        sys.exit(f"zig failed on {failed[0][0]}")


def zig_runtime():
    """build/redline.exe and build/redline.lib with zig: no Visual Studio, and Windows' own C runtime"""
    sdks()
    obj_dir = f"build/zig/{PROFILE}/runtime"
    for d in ("build/zig/rt", "build/zig/stubs"):
        os.makedirs(d, exist_ok=True)
    profile_flags = [f"-DRECOMP_FORZA_PROFILE={PROFILE_ID}"]
    zlib_sources = sorted(glob.glob("third_party/zlib/zlib-1.3.1/*.c"))
    runtime_sources = sorted(glob.glob("runtime/*.c") + glob.glob("runtime/*.cpp") + ["recomp/bspatch.c"] + zlib_sources)
    runtime_headers = glob.glob("runtime/*.h") + ["recomp/bspatch.h"] + glob.glob("third_party/zlib/zlib-1.3.1/*.h")
    todo = stale(runtime_sources, "build/zig/rt", runtime_headers, ".o", profile_flags)
    if todo:
        zig_compile(todo, "build/zig/rt", profile_flags)
    for lib in NGX_DEFAULTLIBS:  # empty: what NGX takes from them is in msvc_shim.c
        if not os.path.exists(f"build/zig/stubs/{lib}"):
            zig(["ar", "rcs", f"build/zig/stubs/{lib}"])
    zig(["c++", "-target", "x86_64-windows-gnu", "-g", "-o", "build/redline.exe", *sorted(glob.glob("build/zig/rt/*.o")),
         exports(), "launcher/redline.rc", "third_party/SDL3/lib/SDL3.lib", "third_party/dlss/lib/nvsdk_ngx_s.lib",
         "-Lbuild/zig/stubs", *ZIG_LIBS, "-Wl,--subsystem,windows"])
    zig(["dlltool", "-d", exports(), "-l", "build/redline.lib", "-D", "redline.exe", "-m", "i386:x86-64"])
    copy_dlls()
    print("built build\\redline.exe")


def zig_game():
    """build/forza_recomp.dll with zig"""
    obj_dir = f"build/zig/{PROFILE}/recomp"
    os.makedirs(obj_dir, exist_ok=True)
    recomp = sorted(glob.glob("recomp/*.c"))
    game_flags = ["-DGAME_DLL"]
    todo = stale(recomp, "build/zig/game", ["runtime/x86.h", "recomp/funcs.h"], ".o", game_flags)
    dll = "build/forza_recomp.dll"
    if todo:
        print(f"compiling {len(todo)} of {len(recomp)} recomp files, {jobs()} at a time")
        zig_compile(todo, "build/zig/game", game_flags)
    if todo or not os.path.exists(dll) or os.path.getmtime(dll) < os.path.getmtime("build/redline.lib"):
        zig(["cc", "-target", "x86_64-windows-gnu", "-shared", "-g", "-o", dll,
             "-Wl,--export-all-symbols",
             *sorted(glob.glob(f"{obj_dir}/*.o")), "build/redline.lib"])
    print("built build\\forza_recomp.dll")


def stamp():
    """build/built_version.txt: the version this game build is of. The launcher builds again when it is not its own
    (an update changes the game too, #25)."""
    v = re.search(r'RECOMP_VERSION "([^"]+)"', open("runtime/version.h").read()).group(1)
    with open("build/built_version.txt", "w") as f:
        f.write(f"{v}\n{PROFILE}\n")


def select_profile():
    """Select the guest address set by exact XBE SHA-1, or honor an explicit build profile."""
    global PROFILE, PROFILE_ID
    args = sys.argv[1:]
    xbe = "game/Forza.xbe" if os.path.exists("game/Forza.xbe") else "game/default.xbe"
    detected = None
    if os.path.exists(xbe):
        digest = hashlib.sha1(open(xbe, "rb").read()).hexdigest()
        header = open("runtime/forza_addresses.h").read()
        hashes = {name.lower(): re.search(rf'#define FORZA_SHA1_{name} "([0-9a-f]+)"', header).group(1)
                  for name in ("USA", "WORLD")}
        detected = next((name for name, value in hashes.items() if digest == value), None)
        if not detected:
            sys.exit(f"Unsupported Forza.xbe SHA-1 {digest}; select a supported disc in the launcher")
    if "--profile" in args:
        i = args.index("--profile")
        if i + 1 >= len(args) or args[i + 1] not in ("usa", "world"):
            sys.exit("--profile must be usa or world")
        PROFILE = args[i + 1]
    else:
        if detected:
            PROFILE = detected
        elif "--runtime" in args:
            PROFILE = "usa"  # runtime-only builds do not lift or run any game's code
        else:
            sys.exit("No Forza.xbe in game/. Build from the launcher or pass --profile usa|world")
    PROFILE_ID = 1 if PROFILE == "usa" else 2


def main():
    os.chdir(ROOT)
    if "--launcher" in sys.argv:
        launcher(msvc_env())
        return
    select_profile()
    if "--zig" in sys.argv:
        if not os.path.exists(ZIG):
            sys.exit(f"{ZIG} was not found: the launcher fetches it (Build)")
        zig_runtime()
        if "--runtime" not in sys.argv:
            zig_game()
            stamp()
        return
    env = msvc_env()
    runtime(env)
    if "--runtime" not in sys.argv:
        game(env)
        stamp()


if __name__ == "__main__":
    main()

