"""python tools/test_look.py: runtime/look.c without the game: which way and how far the mouse turns each kind of camera,
its limits, the swing back, and what must not move it (a pause, split screen's player 2, the countdown's cameras, MOUSE
LOOK off).
Needs Visual Studio's compiler, as tools/build.py does."""
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build

HARNESS = r'''
#include "look.c"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
uint8_t *g_mem;
enum { MGR = 0x10000, MGR2 = 0x12000, CAR = 0x20000, CAM = 0x30000, P1 = 0x40000, P2 = 0x41000 };
static int racing = 1;
int forza_racing(void) { return racing; }
static void original(X86Ctx *c) { /* on the bonnet, looking ahead along +z */
    (void)c, MF32(CAM + 0x14) = 5, MF32(CAM + 0x18) = 1, MF32(CAM + 0x1C) = 9, MF32(CAM + 0x20) = 5, MF32(CAM + 0x24) = 1, MF32(CAM + 0x28) = 10;
}
static void chase(X86Ctx *c) { (void)c; }
GuestFn o_000D6510 = original, o_000D3240 = chase;
static int wheels = 4; /* on the road */
uint32_t guest_call(X86Ctx *c, uint32_t f, int n, const uint32_t *a) { (void)n, (void)a, assert(f == 0xE4530 && c->ecx == CAR + 0x10); return wheels; }
static void update(void) { /* the camera's, inside its manager's */
    X86Ctx c = {0};
    if (M32(CAM) == 0x499CF4 || M32(CAM) == 0x499D30) c.ecx = CAM, hle_ForzaChaseCamera(&c), assert(c.ecx == CAM);
}
static void frames(int n, float dt) { while (n--) look_cameras(MGR, dt, P1), update(); }
static void hood(float x, float y, float z) { /* which way it looks */
    X86Ctx c = {0};
    c.ecx = CAM, hle_ForzaHoodCamera(&c);
    float a = MF32(CAM + 0x20) - 5, b = MF32(CAM + 0x24) - 1, d = MF32(CAM + 0x28) - 9;
    if (fabsf(a - x) + fabsf(b - y) + fabsf(d - z) > 0.01f) printf("looks %f %f %f, not %f %f %f\n", a, b, d, x, y, z), exit(1);
}
#define NEAR(a, b) assert(fabsf((a) - (b)) < 0.01f)
#define QUARTER 1309 /* counts: 90 degrees */
int main(void) {
    const float dt = 1 / 60.0f;
    g_mem = VirtualAlloc(NULL, 0x100000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    M32(P2 + 0x20) = 1, M32(MGR + 0xCA0) = M32(MGR2 + 0xCA0) = CAM, M32(CAM + 4) = CAR, MF32(CAR + 0x30) = 1; /* upright */
    MF32(CAM + 8) = 5, MF32(CAM + 0x10) = 4, MF32(CAM + 0x14) = 5, MF32(CAM + 0x1C) = 9; /* 5 m behind */

    M32(CAM) = 0x499CF4; /* the near chase camera; MOUSE LOOK off: as the game has it */
    look_moved(500, 500), look_front(), frames(1, dt);
    assert(MF32(CAM + 0x28) == 0 && MF32(CAM + 0x38) == 0);

    look_set_mode(2), frames(70, dt);
    look_moved(QUARTER / 2, 0), look_moved(QUARTER / 2, 0), frames(1, dt), NEAR(MF32(CAM + 0x28), -1.5708f);
    look_moved(0, 400), frames(1, dt), NEAR(MF32(CAM + 0x38), 5 * tanf(0.48f)); /* towards the player: over the car */
    look_moved(0, 99999), frames(1, dt), NEAR(MF32(CAM + 0x38), 5 * tanf(0.7f));
    look_moved(0, -99999), frames(1, dt), NEAR(MF32(CAM + 0x38), -5 * tanf(0.1f)); /* never under the road */
    frames(60 * 60, dt), NEAR(MF32(CAM + 0x28), -1.5708f); /* STAYS, a minute on */
    look_moved(300, 300), frames(100, 0), NEAR(MF32(CAM + 0x28), -1.5708f); /* paused */
    frames(1, dt), NEAR(MF32(CAM + 0x28), -1.5708f); /* and that move is gone, not saved up */
    MF32(CAM + 0x28) = 7, look_moved(100, 0), look_cameras(MGR2, dt, P2), update(), assert(MF32(CAM + 0x28) == 0 && MF32(CAM + 0x38) == 0); /* player 2's */
    M32(CAM) = 0x499D6C, hood(0, 0, 1); /* and their bonnet's */
    frames(1, dt), look_moved(-100, 0), frames(1, dt), look_front(), frames(120, dt), hood(0, 0, 1); /* the middle button */

    look_moved(QUARTER, 0), frames(1, dt), hood(1, 0, 0); /* to the right */
    look_moved(-2 * QUARTER, 0), frames(1, dt), hood(-1, 0, 0);
    look_moved(QUARTER, -99999), frames(1, dt), hood(0, sinf(0.5f), cosf(0.5f)); /* up */
    look_set_invert(1), look_moved(0, -99999), frames(1, dt), hood(0, -sinf(0.5f), cosf(0.5f));
    look_set_invert(0), look_set_speed(50), look_front(), frames(120, dt), look_moved(QUARTER, 0), frames(1, dt), hood(sinf(0.7854f), 0, cosf(0.7854f));
    look_set_speed(100), look_front(), frames(120, dt);

    look_set_mode(1), look_moved(QUARTER * 5 / 2, 0), frames(1, dt); /* 225 degrees to the right is 135 to the left */
    M32(CAM) = 0x499D30, frames(80, dt), NEAR(MF32(CAM + 0x28), 2.3562f); /* 1.3 s: still there */
    float was = MF32(CAM + 0x28);
    for (int i = 0; i < 120; i++) { /* then back the short way, never past the front */
        frames(1, dt);
        assert(MF32(CAM + 0x28) <= was && MF32(CAM + 0x28) >= 0), was = MF32(CAM + 0x28);
    }
    NEAR(was, 0);
    look_moved(QUARTER, 0), frames(1, dt), NEAR(MF32(CAM + 0x28), -1.5708f);
    frames(100, dt), frames(1, 5), assert(MF32(CAM + 0x28) < 0 && MF32(CAM + 0x28) > -1.5f); /* a hitch of 5 s on the way back */
    look_front(), frames(120, dt), look_moved(QUARTER, 0), frames(1, dt);
    racing = 0, frames(5, dt), assert(MF32(CAM + 0x28) > -1.55f), frames(120, dt), NEAR(MF32(CAM + 0x28), 0); /* the race is over */
    racing = 1, look_moved(QUARTER, 0), frames(1, dt), look_cameras(MGR2, dt, P1), update(), NEAR(MF32(CAM + 0x28), 0); /* another race */

    look_set_mode(2), frames(1, dt), look_moved(QUARTER, 0), frames(1, dt);
    MF32(CAM + 0x28) = MF32(CAM + 0x38) = 0, update(), NEAR(MF32(CAM + 0x28), -1.5708f); /* just started: in its first frame */
    M32(CAM) = 0x499DA8, look_moved(0, -99999), look_cameras(MGR, dt, P1), hood(cosf(0.5f), sinf(0.5f), 0);
    MF32(CAM + 8) = 5, MF32(CAM + 0x10) = 4, MF32(CAM + 0x14) = 5, MF32(CAM + 0x1C) = 9; /* looking up from the bumper, then behind the car */
    M32(CAM) = 0x499CF4, update(), NEAR(MF32(CAM + 0x38), -5 * tanf(0.1f)); /* its first frame: over the road */
    look_front(), frames(1, dt);
    for (int i = 0; i < 59; i++) look_moved(i % 2 ? 1 : -1, 0), frames(1, dt); /* a shaking hand on the button */
    assert(fabsf(MF32(CAM + 0x28)) < 0.05f), look_front(), frames(120, dt);
    look_moved(QUARTER, 0), frames(1, dt), NEAR(MF32(CAM + 0x28), -1.5708f), look_front(), frames(120, dt);
    M32(CAM) = 0x49A5AC, look_moved(QUARTER, 0), frames(9, dt), M32(CAM) = 0x499CF4, frames(1, dt), NEAR(MF32(CAM + 0x28), 0); /* the countdown's */

    /* up a hill of 1 in 10, 5 m behind: half a metre lower than the car, and a turn to its front moves the camera at once */
    MF32(CAR + 0x2C) = 0, MF32(CAR + 0x30) = 0.995f, MF32(CAR + 0x34) = -0.0995f, MF32(CAM + 0x20) = -1.5708f, MF32(CAM + 0x30) = -0.5f;
    look_moved(2 * QUARTER, 0), frames(1, dt), NEAR(MF32(CAM + 0x30), 0.5f);
    wheels = 2, look_front(), frames(120, dt), NEAR(MF32(CAM + 0x30), 0.5f); /* in the air: the game's own */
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
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    assert not r.returncode, (r.returncode, r.stdout, r.stderr)
print("ok")
