"""python tools/test_music.py: runtime/music.c without the game: which folders and songs it lists and under what names, a
song byte for byte, a file that is no song, and the choice a profile keeps as folders come and go. Needs Visual
Studio's compiler, as tools/build.py does."""
import os
import shutil
import subprocess
import sys
import tempfile
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build

HARNESS = r'''
#include "music.c"
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
uint8_t *g_mem;
static uint32_t top = 0x1000;
static void (*thunk[32])(X86Ctx *);
static int nthunk;
uint32_t guest_alloc(uint32_t n, uint32_t align) { top = (top + align - 1) & ~(align - 1); return (top += n) - n; }
uint32_t guest_free(uint32_t va) { return va; }
uint32_t hle_thunk(void (*fn)(X86Ctx *c)) { thunk[nthunk] = fn; return nthunk++; }
void gil_release(void) {}
void gil_acquire(void) {}
void thread_name(const char *f, ...) {}
int cfg_get(const char *env, const char *key, int def) { return def; }
static void none(X86Ctx *c) { ret(c, 0xFFFFFFFF, 1); } /* no soundtracks of an Xbox's */
static void saved(X86Ctx *c) { M32(c->ecx) = M32(CHOSEN); }
static void loaded(X86Ctx *c) { M32(CHOSEN) = M32(c->ecx); }
GuestFn o_00265CDF = none, o_00265CC0, o_00265D96, o_00265FBE, o_00411E76, o_00077450 = saved, o_000774A0 = loaded;
static uint32_t call(void (*fn)(X86Ctx *), int n, const uint32_t *a) {
    X86Ctx c = {0};
    c.esp = 0xF000;
    for (int i = 0; i < n; i++) M32(c.esp + 4 + 4 * i) = a[i];
    fn(&c);
    if (c.esp != 0xF004 + 4 * n) printf("STACK %s\n", "wrong"), exit(1);
    return c.eax;
}
#define CALL(fn, ...) call(fn, sizeof((uint32_t[]){__VA_ARGS__}) / 4, (uint32_t[]){__VA_ARGS__})
int main(int argc, char **argv) {
    enum { DATA = 0x800, LIST = 0x2000, ENTRY = 0x3000, BLOCK = 0x900, PKT = 0xA00, BUF = 0x10000 };
    g_mem = VirtualAlloc(NULL, 0x600000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    top = 0x20000;
    /* the game's list: the disc's, then what XAPI gives */
    M32(LIST) = ENTRY;
    int n = 1;
    uint32_t h = CALL(hle_XFindFirstSoundtrack, DATA);
    for (int ok = h != 0xFFFFFFFF; ok; ok = CALL(hle_XFindNextSoundtrack, h, DATA), n++) {
        M32(LIST + 4 * n) = ENTRY + 0x38 * n;
        M32(ENTRY + 0x38 * n + 0x1C) = M32(DATA);
        printf("set %d", M32(DATA + 4));
        for (int i = 0; M16(DATA + 0xC + 2 * i); i++) printf(" %04X", M16(DATA + 0xC + 2 * i));
        printf("\n");
    }
    M32(0x57662C) = LIST, M32(0x576630) = LIST + 4 * n;
    FILE *first = fopen("first.pcm", "wb"); /* the first soundtrack, as the game gets it */
    for (int set = 1; set < n; set++) /* every song to its end, in 16 KB packets as the game does */
        for (uint32_t i = 0; CALL(hle_XGetSoundtrackSongInfo, M32(ENTRY + 0x38 * set + 0x1C), i, DATA, DATA + 4, 0, 0); i++) {
            uint32_t handle = CALL(hle_XOpenSoundtrackSong, M32(DATA), 1), full = 0, loud = 0, done = 1;
            M32(PKT + 4) = handle;
            CALL(hle_WmaCreateDecoder, PKT, DATA + 8);
            uint32_t o = M32(DATA + 8), vt = M32(o);
            while (done) {
                do CALL(thunk[M32(vt + 0xC)], o, DATA + 12), Sleep(M32(DATA + 12) ? 0 : 1);
                while (!M32(DATA + 12));
                M32(PKT + 0x20) = BUF, M32(PKT + 0x24) = 0x4000, M32(PKT + 0x28) = DATA + 16, M32(PKT + 0x2C) = DATA + 20;
                CALL(thunk[M32(vt + 0x10)], o, 0, PKT + 0x20);
                if ((done = M32(DATA + 16)) == 0x4000) full++; /* the game drops one that is not full */
                if (done && set == 1) fwrite(g_mem + BUF, 1, done, first);
                for (int k = 0; k < 0x4000; k += 2) loud += done && abs((int16_t)M16(BUF + k)) > 500;
            }
            CALL(thunk[M32(vt + 4)], o);
            printf("song %d packets %u loud %u\n", set, full, loud);
        }
    fclose(first);
    /* argv: the place to choose and save, or the value an earlier run saved */
    X86Ctx c = {0};
    c.ecx = BLOCK;
    if (argc > 2) M32(CHOSEN) = atoi(argv[2]), hle_ForzaAudioSave(&c), printf("saved %u\n", M32(BLOCK));
    else M32(BLOCK) = strtoul(argv[1], NULL, 10), hle_ForzaAudioLoad(&c), printf("chosen %u\n", M32(CHOSEN));
    return 0;
}
'''


def tone(path, seconds, rate, channels):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(channels), w.setsampwidth(2), w.setframerate(rate)
        w.writeframes(b"".join((9000 if i // 50 % 2 else -9000).to_bytes(2, "little", signed=True) * channels
                               for i in range(int(seconds * rate))))


with tempfile.TemporaryDirectory() as d:
    m = os.path.join(d, "music")
    os.makedirs(os.path.join(d, "build"))
    c = os.path.join(d, "harness.c")
    open(c, "w").write(HARNESS)
    exe = os.path.join(d, "build", "t.exe")
    os.chdir(build.ROOT)
    env = {k.upper(): v for k, v in build.msvc_env().items()}
    r = subprocess.run([shutil.which("cl", path=env["PATH"]), "/nologo", "/W3", "/wd4244", "/D_CRT_SECURE_NO_WARNINGS",
                        "/Iruntime", c, "/Fo" + os.path.join(d, "t.obj"), "/Fe" + exe], env=env, capture_output=True, text=True)
    assert not r.returncode, r.stdout

    def run(*args):
        r = subprocess.run([exe, *map(str, args)], cwd=d, capture_output=True, text=True, timeout=60)
        assert not r.returncode, (r.returncode, r.stdout, r.stderr)
        lines = r.stdout.splitlines()
        sets = [(int(x.split()[1]), "".join(chr(int(h, 16)) for h in x.split()[2:])) for x in lines if x.startswith("set")]
        songs = [tuple(map(int, x.split()[1::2])) for x in lines if x.startswith("song")]
        return sets, songs, int(lines[-1].split()[1])

    # no folder: made, and nothing listed; a place past the end is the disc's
    assert run(3) == ([], [], 0) and os.path.isdir(m)

    sound = os.urandom(5 * 176400)  # longer than the two seconds kept ready
    with wave.open(os.path.join(m, "loose.wav"), "wb") as w:
        w.setnchannels(2), w.setsampwidth(2), w.setframerate(44100), w.writeframes(sound)
    tone(os.path.join(m, "b set", "disc 1", "x.wav"), 3, 22050, 1)
    tone(os.path.join(m, "\u0141\u00f3dz\u0301", "x.wav"), .5, 48000, 2)  # a barred L, and z with a loose accent
    tone(os.path.join(m, "\u65e5\u672c", "x.wav"), .5, 44100, 2)
    tone(os.path.join(m, "x" * 40, "x.WAV"), .5, 44100, 2)
    os.makedirs(os.path.join(m, "empty"))
    for name in ("cover.jpg", "._x.wav", "bad.mp3"):
        open(os.path.join(m, "b set", name), "w").write("no music")
    sets, songs, key = run("save", 2)
    assert sets == [(1, "My music"), (2, "b set"), (1, "L\u00f3dz"), (1, "Soundtrack 5"), (1, "x" * 31)], sets
    with open(os.path.join(d, "first.pcm"), "rb") as f:
        assert f.read() == sound + bytes(-len(sound) % 16384)
    # 176400 bytes a second whatever the file's own rate, in packets of 16384 filled up at the end
    want = {3: .5, 4: .5, 5: .5}
    for s, packets, loud in songs:
        if s > 2:
            assert packets == -(-want[s] * 176400 // 16384) and abs(loud / (want[s] * 88200) - 1) < .05, (s, packets, loud)
    assert sorted((p, bool(l)) for s, p, l in songs if s == 2) == [(11, False), (33, True)], songs  # bad.mp3: a silent second
    # the choice (b set) follows its folder; gone, it is the disc's
    assert key >> 31 and run(key)[2] == 2
    tone(os.path.join(m, "a set", "x.wav"), .1, 44100, 2)
    assert run(key)[2] == 3
    os.rename(os.path.join(m, "b set"), os.path.join(m, "c set"))
    assert run(key)[2] == 0 and run(1)[2] == 1 and run(99)[2] == 0
print("music: ok")
