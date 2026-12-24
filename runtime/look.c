/* Mouse look: in a race the mouse turns player 1's view, from each of the four driving cameras.
 *
 * Not through the right stick: past 45 degrees the game turns its look in steps of 45. The two chase cameras have a turn
 * (+0x28) and a height (+0x38) of their makers' that nothing else sets. The hood and bumper cameras have none, so what
 * they look at is moved once they have worked it out. render.c's window keeps the mouse in the picture and hands its
 * moves on. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>

#include "xbox.h"

#define PER_COUNT 0.0012f /* radians: 55 degrees an inch of an 800 dpi mouse */
#define REST 1.5f         /* seconds without a move before the view swings back */
#define SWING 6.0f        /* how fast it does: most of the way in half a second */

static int g_mode, g_invert; /* MOUSE LOOK: 0 off, 1 swings back, 2 stays */
static float g_speed = 1;
static volatile LONG g_x, g_y, g_front; /* moved since the last frame; the middle button pressed (the window's thread) */
static float g_yaw, g_pitch;            /* to the right, up */
static int g_mine;                      /* the cameras updating now are player 1's */

void look_set_mode(int mode) { g_mode = mode; }
void look_set_speed(int percent) { g_speed = percent / 100.0f; }
void look_set_invert(int on) { g_invert = on; }
int look_on(void) { return g_mode != 0; }
void look_moved(int x, int y) { InterlockedExchangeAdd(&g_x, x), InterlockedExchangeAdd(&g_y, y); }
void look_front(void) { InterlockedExchange(&g_front, 1); }

static void swing(float *at, float *v, float dt) { /* a spring to 0 that never passes it */
    *v -= (SWING * SWING * *at + 2 * SWING * *v) * dt;
    *at += *v * dt;
}

/* before a camera manager's update (photo.c's hle_ForzaCameras). dt: the game's time step, 0 while paused */
void look_cameras(uint32_t mgr, float dt, uint32_t input) {
    static uint32_t last;
    static float rest, yaw_v, pitch_v, ahead;
    static int back;
    if (!(g_mine = !M32(input + 0x20))) return; /* split screen's player 2 */
    float x = (float)InterlockedExchange(&g_x, 0), y = (float)InterlockedExchange(&g_y, 0);
    uint32_t vt = M32(M32(mgr + 0xCA0));
    int front = InterlockedExchange(&g_front, 0), on = g_mode && forza_racing() && /* not in the countdown's shots of the car */
        (vt == 0x499CF4 || vt == 0x499D30 || vt == 0x499D6C || vt == 0x499DA8);
    if (last != mgr) last = mgr, g_yaw = g_pitch = yaw_v = pitch_v = 0; /* another race */
    if (dt > 0.1f) dt = 0.1f;
    if (dt > 0) {
        if (front) ahead = 1; /* a second: most of the way, whatever the hand on the button does */
        if (on && (x || y)) {
            g_yaw = remainderf(g_yaw + x * PER_COUNT * g_speed, 6.2831853f); /* the short way back from behind */
            g_pitch += (g_invert ? y : -y) * PER_COUNT * g_speed;
            rest = 0;
            if (ahead <= 0) yaw_v = pitch_v = 0, back = 0;
        } else if ((rest += dt) > REST && g_mode == 1) back = 1;
        if (ahead > 0 || !on) back = 1;
        ahead -= dt;
        if (back) swing(&g_yaw, &yaw_v, dt), swing(&g_pitch, &pitch_v, dt);
    }
}

/* player 1's angle up or down, within what the camera updating now allows (looking up from the bumper is under the road
 * for a chase camera) */
static float pitch(float lowest, float highest) {
    if (!g_mine) return 0;
    return g_pitch = g_pitch < lowest ? lowest : g_pitch > highest ? highest : g_pitch;
}

/* how much higher the road is that far from the car, in that direction, by how the car stands (0xCFDE0) */
static float slope(uint32_t car, float angle, float away) {
    return -away * (MF32(car + 0x1C) * cosf(angle) + MF32(car + 0x24) * sinf(angle)) / MF32(car + 0x20);
}

/* 0xD3240, the chase cameras' update (thiscall): the camera is at +8, the car at +0x14. A change of camera starts the new
 * one with a turn of 0 and updates it in the same frame, so it is set here. The height on a slope follows slowly (+0x30);
 * a turn moves it at once, as the game does it for the stick (+0x98), or the camera would dip into a hill */
extern GuestFn o_000D3240;
void hle_ForzaChaseCamera(X86Ctx *c) {
    uint32_t cam = c->ecx, car = M32(cam + 4) + 0x10;
    float yaw = g_mine ? g_yaw : 0, was = MF32(cam + 0x28), stick = MF32(cam + 0x20) - MF32(cam + 0x98);
    float away = hypotf(MF32(cam + 8) - MF32(cam + 0x14), MF32(cam + 0x10) - MF32(cam + 0x1C));
    if (was != -yaw && MF32(car + 0x20) > 0.7f) {
        c->ecx = car;
        if (guest_call(c, 0xE4530, 0, NULL) >= 3) /* its wheels on the road */
            MF32(cam + 0x30) += slope(car, stick - yaw, away) - slope(car, stick + was, away);
        c->ecx = cam;
    }
    MF32(cam + 0x28) = -yaw, MF32(cam + 0x38) = -away * tanf(pitch(-0.7f, 0.1f));
    o_000D3240(c);
}

/* 0xD6510, the hood and bumper cameras' update (thiscall): where they are, +0x14, and what they look at, +0x20 */
extern GuestFn o_000D6510;
void hle_ForzaHoodCamera(X86Ctx *c) {
    uint32_t cam = c->ecx, up = M32(cam + 4) + 0x2C; /* the car's */
    o_000D6510(c);
    float nod = pitch(-0.5f, 0.5f), v[3], side[3];
    if (!g_mine || (!g_yaw && !nod)) return;
    for (int i = 0; i < 3; i++) v[i] = MF32(cam + 0x20 + 4 * i) - MF32(cam + 0x14 + 4 * i);
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        side[i] = MF32(up + 4 * j) * v[k] - MF32(up + 4 * k) * v[j];
    }
    for (int i = 0; i < 3; i++)
        MF32(cam + 0x20 + 4 * i) = MF32(cam + 0x14 + 4 * i) + MF32(up + 4 * i) * sinf(nod) +
                                   (v[i] * cosf(g_yaw) + side[i] * sinf(g_yaw)) * cosf(nod);
}
