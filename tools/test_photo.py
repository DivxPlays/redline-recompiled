"""python tools/test_photo.py: runtime/photo.c without the game: the free camera placed where the picture was and handed
back as it was, how it flies and how far, and the pictures: every pixel, their names, and a folder that can't be written.
Needs Visual Studio's compiler, as tools/build.py does, and Pillow."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build

HARNESS = r'''
#include "photo.c"
#undef NDEBUG
#include <assert.h>
uint8_t *g_mem;
void thread_name(const char *f, ...) {}
void look_cameras(uint32_t mgr, float dt, uint32_t input) {}
enum { MGR = 0x10000, CAR = 0x20000, CAM = MGR + FREE_AT, STACK = 0x30000 };
static int stops, starts, updates;
uint32_t guest_call(X86Ctx *c, uint32_t f, int n, const uint32_t *a) {
    if (f == 0xD7980) { /* a switch of cameras puts the free one 15 m ahead of the car, looking back */
        assert(c->ecx == MGR && n == 3 && a[1] == CAR);
        M32(MGR + 0x50) = a[0], M32(MGR + 0x58) = a[1];
        if (a[0] == FREE_CAM) MF32(CAM + 4) = 1015, MF32(CAM + 8) = 5, MF32(CAM + 12) = 0, MF32(CAM + 0x10) = -1, MF32(CAM + 0x14) = 0, MF32(CAM + 0x18) = 0, MF32(CAM + 0x1C) = 0.7854f, MF32(CAM + 0x20) = 0.3f;
    } else assert(c->ecx == SOUND && (f == 0x19FB0 ? ++stops : f == 0x1A060 ? ++starts : 0));
    return 0;
}
static void original(X86Ctx *c) { /* another car: its camera starts again */
    assert(c->ecx == MGR), updates++;
    if (M32(MGR + 0x58) != M32(c->esp + 4)) MF32(CAM + 0x10) = 0, MF32(CAM + 0x14) = 0, MF32(CAM + 0x18) = -1, M32(MGR + 0x58) = M32(c->esp + 4);
}
GuestFn o_000D9950 = original;
int forza_view(float v[3]) { v[0] = 0.5f; return 1; }
static void frame(void) {
    X86Ctx c = {0};
    c.ecx = MGR, c.esp = STACK, M32(STACK + 4) = CAR;
    hle_ForzaCameras(&c);
}
#define NEAR(a, b) assert(fabsf((a) - (b)) < 0.01f)
static void camera(float speed) {
    MF32(CAR + 0x14) = 1000, MF32(CAR + 0x18) = 5, MF32(CAR + 0x1C) = 0;
    MF32(MGR + 0xCC0) = 990, MF32(MGR + 0xCC4) = 7, MF32(MGR + 0xCC8) = -20; /* a TV camera's place, looking along +z */
    MF32(MGR + 0x18) = 0, MF32(MGR + 0x28) = 0, MF32(MGR + 0x38) = 1;
    M32(MGR + 0x50) = 15, MF32(TIME_SCALE) = speed, stops = starts = 0;
    photo_toggle(), photo_toggle(), frame(); /* pressed twice before a frame: nothing */
    assert(!photo_on() && M32(MGR + 0x50) == 15 && MF32(TIME_SCALE) == speed);
    photo_toggle(), frame();
    assert(photo_on() && M32(MGR + 0x50) == FREE_CAM && MF32(TIME_SCALE) == 0 && M8(HIDDEN) == 1 && stops == (speed != 0));
    NEAR(MF32(CAM + 4), 990), NEAR(MF32(CAM + 8), 7), NEAR(MF32(CAM + 12), -20), NEAR(MF32(CAM + 0x18), 1), NEAR(MF32(CAM + 0x1C), 0.5f);
    photo_toggle(), frame();
    assert(!photo_on() && M32(MGR + 0x50) == 15 && MF32(TIME_SCALE) == speed && M8(HIDDEN) == 0 && starts == (speed != 0));
}
static void pits(void) {
    M32(MGR + 0x50) = PIT_CAM, photo_toggle(), frame();
    assert(!photo_on() && M32(MGR + 0x50) == PIT_CAM);
    M32(MGR + 0x50) = 15, M32(CAR + PIT_STOP) = 1, photo_toggle(), frame(); /* its first frame */
    assert(!photo_on() && M32(MGR + 0x50) == 15);
    M32(CAR + PIT_STOP) = 0;
}
static void flight(void) {
    PhotoMove ahead = {.ahead = 1}, side = {.side = 1}, turn = {.turn = 1}, in = {.zoom = 1}, out = {.zoom = -1}, tilt = {.tilt = 1}, level = {.level = 1}, up = {.pitch = 1};
    photo_toggle(), frame();
    fly(CAM, CAR, &ahead, 0.1f), NEAR(MF32(CAM + 12), -18); /* 2 m in a tenth of a second */
    fly(CAM, CAR, &side, 0.1f), NEAR(MF32(CAM + 4), 992);
    MF32(CAM + 0x20) = 0;
    fly(CAM, CAR, &tilt, 0.1f), NEAR(MF32(CAM + 0x20), 0.06f);
    fly(CAM, CAR, &level, 0.1f), NEAR(MF32(CAM + 0x20), 0);
    fly(CAM, CAR, &turn, 0.1f), assert(MF32(CAM + 0x10) > 0.05f); /* to the right */
    for (int i = 0; i < 1000; i++) fly(CAM, CAR, &in, 0.1f);
    NEAR(MF32(CAM + 0x1C), 0.09f);
    for (int i = 0; i < 1000; i++) fly(CAM, CAR, &out, 0.1f);
    NEAR(MF32(CAM + 0x1C), 1.75f);
    for (int i = 0; i < 1000; i++) fly(CAM, CAR, &up, 0.1f);
    assert(MF32(CAM + 0x14) > 0.99f && MF32(CAM + 0x14) < 1); /* never straight up, where left and right meet */
    float height = MF32(CAM + 8);
    fly(CAM, CAR, &ahead, 0.1f), NEAR(MF32(CAM + 8), height); /* level, looking up or not */
    for (int i = 0; i < 1000; i++) fly(CAM, CAR, &ahead, 0.1f);
    NEAR(hypotf(hypotf(MF32(CAM + 4) - 1000, MF32(CAM + 8) - 5), MF32(CAM + 12)), 100);
    M32(MGR + 0x58) = 0x28000, frame(), frame(); /* the replay changed to this car a moment ago */
    NEAR(MF32(CAM + 0x18), -1);
    photo_stop(); /* the replay went away under it */
    assert(!photo_on() && M8(HIDDEN) == 0);
}
int main(int argc, char **argv) {
    g_mem = VirtualAlloc(NULL, 0x600000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    camera(1), camera(0), camera(-4), pits();
    flight();
    enum { W = 131, H = 150, PITCH = 640 }; /* an odd width and a height past two blocks of rows */
    uint8_t *px = malloc(PITCH * H);
    memset(px, 0xCD, PITCH * H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) px[y * PITCH + x * 4] = (uint8_t)x, px[y * PITCH + x * 4 + 1] = (uint8_t)y, px[y * PITCH + x * 4 + 2] = (uint8_t)(x ^ y);
    assert(!*photo_note());
    Photo p[3];
    for (int i = 0; i < 3; i++) p[i] = (Photo){px, PITCH, W, H}, photo_save(&p[i]);
    photo_finish();
    assert(p[0].done && p[1].done && p[2].done);
    printf("%s\n", photo_note());
    Photo none = {px, PITCH, 0, H}; /* a file made, then not written */
    photo_save(&none), photo_finish();
    printf("%s\n", photo_note());
    return 0;
}
'''

with tempfile.TemporaryDirectory() as d:
    c, exe = os.path.join(d, "harness.c"), os.path.join(d, "t.exe")
    open(c, "w").write(HARNESS)
    os.chdir(build.ROOT)
    env = {k.upper(): v for k, v in build.msvc_env().items()}
    r = subprocess.run([shutil.which("cl", path=env["PATH"]), "/nologo", "/W3", "/wd4244", "/wd4305", "/D_CRT_SECURE_NO_WARNINGS",
                        "/Iruntime", c, "/Fo" + os.path.join(d, "t.obj"), "/Fe" + exe], env=env, capture_output=True, text=True)
    assert not r.returncode, r.stdout

    def run(folder):
        r = subprocess.run([exe], env=dict(os.environ, PHOTODIR=folder), capture_output=True, text=True, timeout=60)
        assert not r.returncode, (r.returncode, r.stdout, r.stderr)
        return [line.split()[0] for line in r.stdout.splitlines()]

    out = os.path.join(d, "\u65e5\u672c pictures")  # a folder outside the system's own letters
    assert run(out) == ["Saved", "The"]  # "The picture could not be saved", and nothing left of it
    names = sorted(os.listdir(out))
    assert len(names) == 3 and all(re.fullmatch(r"Redline \d{4}-\d\d-\d\d \d\d-\d\d-\d\d( \([23]\))?\.png", n) for n in names), names
    for n in names:
        with Image.open(os.path.join(out, n)) as im:
            assert im.size == (131, 150) and im.mode == "RGB", (im.size, im.mode)
            assert all(im.getpixel((x, y)) == (x ^ y, y, x) for y in range(150) for x in range(131))
    assert run(os.path.join(d, "missing", "folder")) == ["The", "The"]
print("ok")
