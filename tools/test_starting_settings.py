"""python tools/test_starting_settings.py: the launcher's starting settings (launcher.cpp's starting_settings) without a
build: what each size of graphics card gets, and that nobody who has played, or chosen anything, has a byte of recomp.ini
changed. Needs Visual Studio's compiler, as tools/build.py --launcher does."""
import os
import shutil
import stat
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build

HARNESS = r'''
#define WinMain launcher_main
#include "launcher.cpp"
int main(int argc, char **argv) { /* ROOT SOURCE MB, or nothing: this PC's card */
    char card[256] = "Test card", sum[256];
    if (argc < 4) return printf("%u MB %s\n", card_memory(card, sizeof card), card), 0;
    snprintf(g_root, sizeof g_root, "%s", argv[1]);
    snprintf(g_rini, sizeof g_rini, "%s\\build\\recomp.ini", g_root);
    snprintf(g_source, sizeof g_source, "%s", argv[2]);
    if (new_player()) starting_settings(card, (unsigned)atoi(argv[3]));
    settings_summary(sum, sizeof sum);
    printf("%s\n", sum);
    return 0;
}
'''
NEW = "[recomp]\r\nlanguage=1\r\n"  # what the launcher writes at its first start
STRONG = NEW + "videomode=1080\r\nanisotropy=16\r\n"
MIDDLE = STRONG + "renderscale=1\r\n"

with tempfile.TemporaryDirectory() as d:
    cpp, exe = os.path.join(d, "harness.cpp"), os.path.join(d, "t.exe")
    open(cpp, "w").write(HARNESS)
    os.chdir(build.ROOT)
    env = {k.upper(): v for k, v in build.msvc_env().items()}
    r = subprocess.run([shutil.which("cl", path=env["PATH"]), "/nologo", "/W3", "/D_CRT_SECURE_NO_WARNINGS", "/Ilauncher", cpp,
                        "/Fo" + os.path.join(d, "t.obj"), "/Fe" + exe], env=env, capture_output=True, text=True)
    assert not r.returncode, r.stdout
    n = 0

    def after(mb, ini=NEW, there=(), source=None, times=1, readonly=False):
        """recomp.ini after the build of a folder that has these files (a / at the end: folders)"""
        global n
        n += 1
        root = os.path.join(d, "Zoë %d" % n)
        path = os.path.join(root, "build", "recomp.ini")
        os.makedirs(os.path.dirname(path))
        for name in there:
            os.makedirs(os.path.join(root, os.path.dirname(name)), exist_ok=True)
            if not name.endswith("/"):
                open(os.path.join(root, name), "w").close()
        if ini is not None:
            open(path, "wb").write(ini.encode())
        if readonly:
            os.chmod(path, stat.S_IREAD)
        for _ in range(times):  # started from another folder: nothing may be looked for in the current one
            r = subprocess.run([exe, root, os.path.join(root, source or "Forza.iso"), str(mb)], cwd=d, capture_output=True, timeout=60)
            assert not r.returncode, (r.returncode, r.stderr)
        after.summary = r.stdout.decode()
        if readonly:
            os.chmod(path, stat.S_IWRITE)
        return open(path, "rb").read().decode() if os.path.exists(path) else None

    # new players, by the card: 24, 8, 6, 4, 3 and 2 GB, and one whose memory is shared or can't be told
    for mb, want, summary in ((24138, STRONG, "1080i  ·  Render 2x"), (8100, STRONG, "1080i  ·  Render 2x"), (6036, STRONG, "1080i  ·  Render 2x"),
                              (5500, STRONG, "1080i  ·  Render 2x"), (5499, MIDDLE, "1080i  ·  Render 1x"), (4018, MIDDLE, "1080i  ·  Render 1x"),
                              (3500, MIDDLE, "1080i  ·  Render 1x"), (3499, NEW, "480p  ·  Render 2x"), (2021, NEW, "480p  ·  Render 2x"),
                              (0, NEW, "480p  ·  Render 2x")):
        assert after(mb) == want, mb
        assert after.summary.startswith(summary), (mb, after.summary)
    assert after(24138, there=("game/Forza.xbe",)) == STRONG  # the disc unpacked there first
    assert after(24138, there=("My discs/Forza/Forza.xbe",), source=r"My discs\Forza") == STRONG
    assert after(4018, times=2) == MIDDLE  # built again after the compiler stopped
    assert after(24138, there=("build/redline.exe",)) == STRONG  # 0.2.0 to 0.3.0's first build, stopped: the DLL comes last
    assert after(24138, there=("build/forza_recomp.lib",)) == STRONG  # 0.1.0's, stopped: there, the exe came last
    assert after(4018, ini=None) == MIDDLE.replace("language=1\r\n", "")  # build deleted while the launcher is open

    # everyone else keeps every byte
    built = ("build/redline.exe", "build/forza_recomp.dll")
    for what, args in {
        "0.1.0": dict(there=("build/redline.exe", "build/forza_recomp.lib")),  # nor built_version.txt or launcher.ini
        "0.2.x and 0.3.0": dict(there=built),
        "480p chosen": dict(there=built, ini=NEW + "videomode=480\r\n"),
        "build deleted, saves kept": dict(there=("hdd/Partition1/",)),
        "a new folder for the old game's": dict(there=("My discs/Forza/Forza.xbe", "My discs/hdd/"), source=r"My discs\Forza"),
        "settings copied over": dict(ini=NEW + "renderscale=1\r\n"),
        "one choice, no language": dict(ini="[recomp]\r\nrenderscale=1\r\n"),
        "a window moved": dict(ini="[recomp]\r\nwindow_w=1706\r\nlanguage=1\r\n"),
        "no recomp.ini": dict(ini=None, there=built),
        "a recomp.ini Windows won't let us write": dict(readonly=True),
    }.items():
        for mb in (24138, 4018):
            assert after(mb, **args) == args.get("ini", NEW), (what, mb)

    # this PC's cards, as the game would pick them: the fast one, and the one that saves power
    for gpu in ("", "low"):
        print("this PC's card:", subprocess.run([exe], env=dict(os.environ, RENDER_GPU=gpu), capture_output=True, text=True, timeout=60).stdout.strip())
print("ok")
