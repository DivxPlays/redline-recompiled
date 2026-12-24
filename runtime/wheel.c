/* Steering wheels (beta: no real one was at hand, only SDL's virtual one).
 *
 * To SDL a wheel is a joystick, and in Xbox mode a gamepad as well, which hle_xinput.c leaves to this file. Here it
 * drives the car as the Xbox's own wheels did: hle_ForzaHumanControls puts its steering and pedals in the car's controls
 * and sets the game's steering mode for wheels, without the pad's dead zone, slow turning and small lock; a replay
 * keeps both. Its buttons press what the keyboard's keys do (hle_xinput.c).
 *
 * No list says which axis is a wheel's brake, nor which end of it is up: makers, drivers and modes differ, and a wrong
 * guess holds the throttle down. So Recomp Settings > STEERING WHEEL learns each control from the player using it, on any
 * joystick (pedals often are one of their own), and a pedal does nothing until it was seen released once: an axis reads
 * 0, half way, until its device first reports.
 *
 * The force feedback is worked out from the front tyres (wheel_force), and lasts 150 ms without news from the car: a
 * pause, a menu, a replay or the finish ends it.
 */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "wheel.h"
#include "xbox.h"

enum { DEVS = 8, AXES = 16 };
enum { AXIS, BUTTON, HAT };
typedef struct {
    int dev;        /* USB vendor << 16 | product */
    int code;       /* which of several such (a Fanatec base is two) << 16 | AXIS.. << 12 | which one of those; -1: none.
                     * shortcut: several are told apart by which came first, by serial number if that turns out to change */
    int rest, full; /* a pedal's axis released and all the way down; steering: full -1 if left lowers the axis, 1 if not */
} Control;
typedef struct {
    SDL_Joystick *j;
    SDL_JoystickID id;
    int dev, nth, wheel, xinput, naxes, nbuttons, nhats;
    char name[64];
    int16_t axis[AXES];
    uint32_t button[4];
    uint8_t hat[4];
    /* while a control is learned */
    int noted;
    uint32_t held[4];
    uint8_t hat_held[4];
    int16_t first[AXES], lo[AXES], hi[AXES], last[AXES];
    uint64_t moved[AXES];
} Dev;

static SRWLOCK g_lock = SRWLOCK_INIT; /* the controls and g_now; never held during an SDL call, which may take long */
static Control g_ctl[WHEEL_CONTROLS];
static struct {
    float steer, gas, brake; /* steer -1 (left) to 1 */
    uint32_t buttons, found; /* a bit per WDO_; a bit per control whose device is there */
    int front;               /* our window has the focus: else all reads as let go */
    char name[64];
} g_now;
static Dev g_dev[DEVS]; /* the input thread's */
static int g_on, g_custom, g_armed[WC_BUTTON];
static volatile LONG g_stage, g_reset, g_off, g_pulling, g_feels, g_steers; /* the last: the wheel steers, not a pad */
static DWORD g_thread; /* the input thread */
static volatile uint64_t g_found_at;
static volatile int g_range = -1, g_dead, g_strength, g_reverse; /* as Recomp Settings has them */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---------------- the arithmetic ---------------- */

/* the axis as steering, right +: `range` percent of the wheel's turn is full lock, `dead` percent of that is none */
static float steer_of(int raw, int left, int range, int dead) {
    float x = raw / 32767.0f * (left < 0 ? 100.0f : -100.0f) / range, d = dead / 100.0f;
    float a = clampf((fabsf(x) - d) / (1 - d), 0, 1);
    return x < 0 ? -a : a;
}

/* the axis as a pedal: 5% at either end is all or nothing, for noise and a pedal not pressed quite as far as when it was
 * learned. The game wants an exact 0 to let the car reverse and to hold it at a standstill */
static float pedal_of(int raw, int rest, int full) {
    return rest == full ? 0 : clampf(((raw - rest) / (float)(full - rest) - 0.05f) / 0.9f, 0, 1);
}

/* The pull at the wheel's rim, -1 to 1, + to the right. The game's tyres know their sideways force but no torque that
 * turns the wheel back; a tyre has that because the force acts a little behind its middle, and ever less so the nearer
 * it gets to sliding. That distance is the bracket here, so the wheel goes light as the front tyres lose their grip.
 * The numbers are chosen; a road car then peaks at 0.7, and none runs into a hard limit. The game counts in hundreds of
 * kg and N. Nothing below walking pace, where its slip means little */
static float pull_of(float side, float slip, float mass, float speed) {
    if (!isfinite(side) || !isfinite(slip) || !isfinite(speed) || !(mass > 1)) return 0;
    float pull = side / (0.5f * mass * 9.80665f) * (0.25f + 0.75f * clampf(1 - fabsf(slip) / 1.3f, 0, 1));
    return -pull / sqrtf(1 + pull * pull) * clampf((speed - 2) / 8, 0, 1);
}

static void selftest(void) {
    int ok = steer_of(-32767, -1, 100, 0) == -1 && steer_of(-32767, 1, 100, 0) == 1 && steer_of(0, -1, 30, 0) == 0 &&
             fabsf(steer_of(4915, -1, 30, 0) - 0.5f) < 0.001f && steer_of(32767, -1, 30, 10) == 1 && /* 15% of a turn */
             steer_of(983, -1, 30, 10) == 0 && steer_of(-32768, -1, 100, 0) == -1 &&
             pedal_of(32767, 32767, -32768) == 0 && pedal_of(-32768, 32767, -32768) == 1 && /* inverted */
             fabsf(pedal_of(0, 32767, -32768) - 0.5f) < 0.001f && pedal_of(-20000, 0, 32767) == 0 && /* two on one axis */
             pedal_of(32767, 0, 32767) == 1 && pedal_of(5, 7, 7) == 0 &&
             pull_of(80, 0.5f, 12, 30) < -0.5f && pull_of(-80, -0.5f, 12, 30) > 0.5f && pull_of(999, 0, 12, 30) > -1 &&
             fabsf(pull_of(80, 1.5f, 12, 30)) < fabsf(pull_of(80, 0.5f, 12, 30)) && pull_of(80, 0.5f, 12, 1) == 0 &&
             pull_of(NAN, 0, 12, 30) == 0 && pull_of(80, 0, 0, 30) == 0;
    if (!ok) fprintf(stderr, "steering wheel self-test failed\n"), fatal_exit(1);
}

/* ---------------- controls ---------------- */

static Dev *dev_of(const Control *c) {
    for (int i = 0; i < DEVS && c->code >= 0; i++)
        if (g_dev[i].j && g_dev[i].dev == c->dev && g_dev[i].nth == c->code >> 16) return &g_dev[i];
    return NULL;
}

static int raw_axis(const Control *c) {
    Dev *d = dev_of(c);
    int k = c->code & 0xFFF;
    return d && k < d->naxes ? d->axis[k] : 0;
}

static int pressed(const Control *c) {
    Dev *d = dev_of(c);
    int k = c->code & 0xFFF, kind = c->code >> 12 & 15;
    if (!d) return 0;
    if (kind == BUTTON) return k < d->nbuttons && d->button[k / 32] >> k % 32 & 1;
    return kind == HAT && k / 4 < d->nhats && d->hat[k / 4] >> k % 4 & 1;
}

static const char *key(int i) {
    static const char *const analog[] = {"steer", "gas", "brake"};
    return i < WC_BUTTON ? analog[i] : input_wheel_key(i - WC_BUTTON);
}

/* recomp.ini: wheel_<control>, wheel_<control>_dev, _rest and _full, all saved together once one is the player's */
static void load_or_save(int save) {
    static const char *const part[] = {"", "_dev", "_rest", "_full"};
    for (int i = 0; i < WHEEL_CONTROLS; i++) {
        int *v[] = {&g_ctl[i].code, &g_ctl[i].dev, &g_ctl[i].rest, &g_ctl[i].full};
        for (int k = 0; k < (i < WC_BUTTON ? 4 : 2); k++) {
            char name[64];
            snprintf(name, sizeof name, "wheel_%s%s", key(i), part[k]);
            if (!save) *v[k] = cfg_saved(name, k ? 0 : -1);
            else if (cfg_saved(name, ~*v[k]) != *v[k]) cfg_save(name, *v[k]); /* 5 ms each */
        }
    }
}

/* Until the player sets one: the first wheel's first axis steers, and its buttons are guessed (Logitech's and an Xbox
 * wheel's known, others' first four for the menus). Pedals only where the driver fixes them: XInput's triggers */
static void defaults(const Dev *d) {
    enum { A, B, X, Y, RIGHT, LEFT, START, UP };
    static const int8_t make[4][UP] = {{0, 1, 2, 3, 5, 4, 7},   /* XInput */
                                       {0, 1, 2, 3, 4, 5, 6},   /* Logitech G920, G923 for Xbox */
                                       {0, 2, 1, 3, 4, 5, 9},   /* Logitech, PlayStation's buttons */
                                       {0, 1, 2, 3, -1, -1, -1}};
    static const uint8_t does[WHEEL_BUTTONS] = {
        [WDO_GEAR_UP] = RIGHT, [WDO_GEAR_DOWN] = LEFT, [WDO_EBRAKE] = A, [WDO_LOOK_BACK] = Y, [WDO_LOOK_LEFT] = UP + 3,
        [WDO_LOOK_RIGHT] = UP + 1, [WDO_CAMERA] = B, [WDO_HUD] = X, [WDO_PAUSE] = START, [WDO_SELECT] = A, [WDO_BACK] = B,
        [WDO_UP] = UP, [WDO_RIGHT] = UP + 1, [WDO_DOWN] = UP + 2, [WDO_LEFT] = UP + 3, [WDO_X] = X, [WDO_Y] = Y,
        [WDO_BLACK] = RIGHT, [WDO_WHITE] = LEFT, [WDO_START] = START};
    int m = d->xinput ? 0 : d->dev == 0x046DC262 || d->dev == 0x046DC26E ? 1 : d->dev >> 16 == 0x046D ? 2 : 3;
    int which = d->nth << 16;
    g_ctl[WC_STEER] = (Control){d->dev, which | AXIS << 12, 0, -1};
    if (d->xinput) {
        g_ctl[WC_GAS] = (Control){d->dev, which | AXIS << 12 | 5, -32768, 32767};
        g_ctl[WC_BRAKE] = (Control){d->dev, which | AXIS << 12 | 2, -32768, 32767};
    }
    for (int b = 0; b < WHEEL_BUTTONS; b++) {
        int k = does[b];
        g_ctl[WC_BUTTON + b] =
            k >= UP ? (Control){d->dev, which | HAT << 12 | (k - UP), 0, 0}
            : make[m][k] < 0 || (m == 3 && b < WDO_SELECT) ? (Control){0, -1, 0, 0} /* a paddle there may be button 0 */
                                                          : (Control){d->dev, which | BUTTON << 12 | make[m][k], 0, 0};
    }
}

static void set_control(int i, const Dev *d, int code, int rest, int full) {
    Control c = {d->dev, d->nth << 16 | code, rest, full};
    AcquireSRWLockExclusive(&g_lock);
    for (int k = WC_BUTTON; k < WHEEL_CONTROLS; k++) /* a button has one job in a race and one in menus */
        if (i >= WC_BUTTON && (k < WC_BUTTON + WDO_SELECT) == (i < WC_BUTTON + WDO_SELECT) && g_ctl[k].dev == c.dev && g_ctl[k].code == c.code)
            g_ctl[k].code = -1;
    g_ctl[i] = c;
    ReleaseSRWLockExclusive(&g_lock);
    if (i < WC_BUTTON) g_armed[i] = 0;
    g_custom = 1;
    load_or_save(1);
    cfg_save("wheel_custom", 1);
    fprintf(stderr, "[input] wheel %s: %s %d of %s (%08X), %d to %d\n", key(i), code >> 12 == AXIS ? "axis" : code >> 12 == HAT ? "hat" : "button",
            code & 0xFFF, d->name, (unsigned)d->dev, rest, full);
}

/* ---------------- learning a control ---------------- */

/* The next control the player uses becomes control i. Steering: the first axis to go an eighth of its length, to the
 * left as asked. A pedal: the first to go a quarter and come back to where it began, still for 0.3 s; which end that is
 * says which way it works. A value of 0 is no start: the device may not have reported yet */
static int learn(int i, uint64_t now, int begins) {
    static int back;
    int was = begins || back;
    back = pressed(&g_ctl[WC_BUTTON + WDO_BACK]);
    if (i < WC_BUTTON && back && !was) return 1; /* chosen by mistake: it is the way out, as in the menus */
    for (int k = 0; k < DEVS; k++) {
        Dev *d = &g_dev[k];
        if (!d->j) continue;
        if (!d->noted) {
            memcpy(d->held, d->button, sizeof d->held), memcpy(d->hat_held, d->hat, sizeof d->hat_held);
            memset(d->first, 0, sizeof d->first);
            d->noted = 1;
        }
        for (int b = 0; b < d->nbuttons && i >= WC_BUTTON; b++)
            if ((d->button[b / 32] & ~d->held[b / 32]) >> b % 32 & 1) return set_control(i, d, BUTTON << 12 | b, 0, 0), 1;
        for (int b = 0; b < 4 * d->nhats && i >= WC_BUTTON; b++)
            if ((d->hat[b / 4] & ~d->hat_held[b / 4]) >> b % 4 & 1) return set_control(i, d, HAT << 12 | b, 0, 0), 1;
        for (int b = 0; b < 4; b++) d->held[b] &= d->button[b], d->hat_held[b] &= d->hat[b]; /* let go: counts next time */
        for (int a = 0; a < d->naxes && i < WC_BUTTON; a++) {
            int v = d->axis[a];
            if (!d->first[a]) {
                if (v) d->first[a] = d->lo[a] = d->hi[a] = d->last[a] = (int16_t)v, d->moved[a] = now;
                continue;
            }
            if (v < d->lo[a]) d->lo[a] = (int16_t)v;
            if (v > d->hi[a]) d->hi[a] = (int16_t)v;
            if (abs(v - d->last[a]) > 650) d->last[a] = (int16_t)v, d->moved[a] = now;
            if (i == WC_STEER) {
                if (abs(v - d->first[a]) > 8192) return set_control(i, d, AXIS << 12 | a, 0, v < d->first[a] ? -1 : 1), 1;
                continue;
            }
            int went = d->hi[a] - d->lo[a], high = d->hi[a] - d->first[a] < d->first[a] - d->lo[a];
            if (went < 16384 || (dev_of(&g_ctl[WC_STEER]) == d && (g_ctl[WC_STEER].code & 0xFFF) == a)) continue;
            g_stage = 1;
            if (abs(v - (high ? d->hi[a] : d->lo[a])) < went / 5 && now - d->moved[a] >= 300)
                return set_control(i, d, AXIS << 12 | a, v, high ? d->lo[a] : d->hi[a]), 1;
        }
    }
    return 0;
}

/* ---------------- force feedback (the input thread) ---------------- */

static SDL_Haptic *g_haptic;
static SDL_HapticEffectID g_pull_fx, g_damper_fx;
static SDL_HapticEffect g_pull_e;
static Dev *g_haptic_dev;
static int g_haptic_tried;
static volatile float g_pull;       /* as the car last had it */
static volatile uint64_t g_pull_at; /* when */

static void force_stop(void) {
    if (g_pulling && g_haptic) SDL_StopHapticEffects(g_haptic);
    g_pulling = 0;
}

static void force_close(void) {
    force_stop();
    if (g_haptic) SDL_CloseHaptic(g_haptic); /* before its joystick */
    g_haptic = NULL, g_haptic_dev = NULL, g_haptic_tried = 0;
}

static int force_run(void) {
    g_pulling = 1;
    return SDL_RunHapticEffect(g_haptic, g_pull_fx, 1) && (g_damper_fx < 0 || SDL_RunHapticEffect(g_haptic, g_damper_fx, 1));
}

/* One long constant force, whose level then follows the car: started anew for each change, some wheels drop out. Some
 * refuse a direction and take it on the steering axis only (T150); others take that too, but only a direction moves them
 * (OpenFFBoard), so that goes first. The damper is the wheel's own brake on fast movement,
 * against swinging to and fro */
static void force_open(Dev *steer) {
    g_haptic_tried = 1;
    for (int k = -1; k < DEVS && !g_haptic; k++) { /* the motor may be on the base's other half */
        Dev *d = k < 0 ? steer : &g_dev[k];
        if (!d->j || d->dev != steer->dev || (k >= 0 && d == steer) || !(g_haptic = SDL_OpenHapticFromJoystick(d->j))) continue;
        Uint32 can = SDL_GetHapticFeatures(g_haptic);
        SDL_StopHapticEffects(g_haptic); /* the wheel's own spring */
        g_pull_fx = g_damper_fx = -1;
        for (int way = 0; way < 2 && g_pull_fx < 0 && can & SDL_HAPTIC_CONSTANT; way++) {
            SDL_zero(g_pull_e);
            g_pull_e.type = SDL_HAPTIC_CONSTANT;
            g_pull_e.constant.direction.type = way ? SDL_HAPTIC_STEERING_AXIS : SDL_HAPTIC_CARTESIAN;
            g_pull_e.constant.direction.dir[0] = !way;
            g_pull_e.constant.length = SDL_HAPTIC_INFINITY;
            g_pull_fx = SDL_CreateHapticEffect(g_haptic, &g_pull_e);
        }
        if (g_pull_fx >= 0 && can & SDL_HAPTIC_DAMPER) {
            SDL_HapticEffect e;
            SDL_zero(e);
            e.type = SDL_HAPTIC_DAMPER;
            e.condition.direction = g_pull_e.constant.direction;
            e.condition.length = SDL_HAPTIC_INFINITY;
            e.condition.left_sat[0] = e.condition.right_sat[0] = 0xFFFF;
            e.condition.left_coeff[0] = e.condition.right_coeff[0] = (Sint16)(0.2f * 32767 * g_strength / 100);
            g_damper_fx = SDL_CreateHapticEffect(g_haptic, &e);
        }
        int ok = g_pull_fx >= 0 && force_run();
        fprintf(stderr, "[wheel] force feedback on %s: features %08X, damper %s, %s\n", d->name, (unsigned)can,
                g_damper_fx >= 0 ? "yes" : "no", ok ? "ok" : SDL_GetError());
        if (ok) g_haptic_dev = d;
        else SDL_CloseHaptic(g_haptic), g_haptic = NULL;
    }
    g_pulling = g_haptic != NULL;
    if (!g_haptic) fprintf(stderr, "[wheel] no force feedback: %s\n", SDL_GetError());
}

static void force_tick(int front, const uint16_t rumble[2], uint64_t now) {
    static uint64_t since, last, checked, begun;
    static float pull;
    static int sent, strength;
    static Dev *on;
    Dev *steer = dev_of(&g_ctl[WC_STEER]);
    if (strength != g_strength || on != steer) strength = g_strength, on = steer, force_close(); /* the damper is made for it */
    if (!strength || !front || !steer || steer->xinput || now > g_pull_at + 150) {
        force_stop(), since = 0, pull = 0;
        return;
    }
    if (!g_haptic && !g_haptic_tried) force_open(steer), sent = 0;
    if (!since) since = begun = checked = last = now;
    if (now - last < 8) return;
    /* 60 ms: the game's wheel mode has two rules for the front wheels, and as a corner opens it may flip between them
     * every few ms (0xE4064). The Xbox's wheels had no motor to rattle with that */
    float ms = (float)(now - last), step = (g_pull - pull) * ms / (ms + 60);
    last = now;
    pull += clampf(step, -0.01f * ms, 0.01f * ms); /* 0.1 s from none to full at the quickest */
    /* kerbs, bumps and crashes: the pad's motors as a buzz, which pulls neither way for long */
    float buzz = (0.2f * rumble[0] + 0.1f * rumble[1]) / 65535 * (now / 16 % 2 ? 1 : -1);
    float level = clampf(pull + buzz, -1, 1) * clampf((now - since) / 1000.0f, 0, 1) * strength / 100 * (g_reverse ? -1 : 1);
    int v = (int)(-32767 * level); /* SDL's + comes from the right, and so pushes left */
    static uint64_t logged;
    if (g_feels && now - logged >= 250) logged = now, fprintf(stderr, "[wheel] force %+.3f (pull %+.3f, buzz %.3f)\n", level, pull, fabsf(buzz));
    if (!g_haptic) return;
    if (abs(v - sent) >= 128 || (!v && sent)) { /* before a start: or it jerked to the pull from before a pause */
        sent = v;
        g_pull_e.constant.level = (Sint16)v;
        SDL_UpdateHapticEffect(g_haptic, g_pull_fx, &g_pull_e);
    }
    if (now - checked >= 500) { /* another program or the driver may have ended it, and some drivers end it after 35 s */
        checked = now;
        int state = SDL_GetHapticFeatures(g_haptic) & SDL_HAPTIC_STATUS;
        if (!g_pulling || now - begun > 20000 || (state && !SDL_GetHapticEffectStatus(g_haptic, g_pull_fx))) {
            if (state && g_pulling && now - begun <= 20000) SDL_StopHapticEffects(g_haptic); /* the spring is back too */
            force_run(), begun = now;
        }
    } else if (!g_pulling) force_run(), begun = now;
}

/* the game's end: called by whoever ends it, and heeded by the input thread, which may be waiting for a lock the other
 * holds: not for long */
void wheel_off(void) {
    InterlockedExchange(&g_off, 1);
    if (GetCurrentThreadId() == g_thread) force_stop(); /* it crashed itself */
    for (int i = 0; i < 20 && g_pulling; i++) Sleep(5);
}

void wheel_heed_off(void) {
    if (g_off && g_pulling) force_stop();
}

/* ---------------- devices (the input thread) ---------------- */

static void close_dev(Dev *d) {
    fprintf(stderr, "[wheel] %s: disconnected\n", d->name);
    if (d == g_haptic_dev || d == dev_of(&g_ctl[WC_STEER])) force_close();
    SDL_CloseJoystick(d->j);
    for (int i = 0; i < WC_BUTTON; i++)
        if (!g_custom || dev_of(&g_ctl[i]) == d) g_armed[i] = 0;
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < WHEEL_CONTROLS && !g_custom; i++) g_ctl[i].code = -1; /* another may be the first now */
    memset(d, 0, sizeof *d);
    ReleaseSRWLockExclusive(&g_lock);
}

/* opens the wheels, what the player's controls are on, and to learn one every joystick; tried again every 2 s, as another
 * program may have had it */
static void open_devs(int all) {
    static SDL_JoystickID failed;
    int n = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&n);
    for (int i = 0; i < n; i++) {
        int dev = SDL_GetJoystickVendorForID(ids[i]) << 16 | SDL_GetJoystickProductForID(ids[i]), nth = 0, want = wheel_takes(ids[i]);
        Dev *d = NULL;
        for (int k = 0; k < DEVS; k++) /* the first number that is free: one replugged gets its own back */
            if (g_dev[k].j && g_dev[k].dev == dev && g_dev[k].nth == nth) nth++, k = -1;
        for (int k = 0; k < WHEEL_CONTROLS; k++) want |= g_ctl[k].code >= 0 && g_ctl[k].dev == dev;
        if (!want && !all) continue;
        if (SDL_IsGamepad(ids[i]) && !wheel_takes(ids[i])) continue; /* the gamepad code has it */
        for (int k = 0; k < DEVS; k++) {
            if (g_dev[k].j && g_dev[k].id == ids[i]) want = -1;
            if (!g_dev[k].j && !d) d = &g_dev[k];
        }
        if (want < 0 || !d) continue;
        SDL_Joystick *j = SDL_OpenJoystick(ids[i]); /* 50 ms */
        if (!j) {
            if (failed != ids[i]) fprintf(stderr, "[wheel] %s (%08X) does not open: %s\n", SDL_GetJoystickNameForID(ids[i]), (unsigned)dev, SDL_GetError());
            failed = ids[i];
            continue;
        }
        *d = (Dev){.j = j, .id = ids[i], .dev = dev, .nth = nth, .wheel = wheel_takes(ids[i]),
                   .xinput = SDL_GetJoystickGUIDForID(ids[i]).data[14] == 'x', .naxes = SDL_min(SDL_GetNumJoystickAxes(j), AXES),
                   .nbuttons = SDL_min(SDL_GetNumJoystickButtons(j), 128), .nhats = SDL_min(SDL_GetNumJoystickHats(j), 4)};
        g_haptic_tried = 0; /* the motor may be on this one */
        const char *name = SDL_GetJoystickName(j);
        snprintf(d->name, sizeof d->name, "%s", name ? name : "Wheel");
        fprintf(stderr, "[wheel] found %s (%08X #%d): %s%s, %d buttons, %d hats, motor %s, axes", d->name, (unsigned)dev, nth + 1,
                d->wheel ? "a wheel" : "a joystick", d->xinput ? " in Xbox mode" : "", d->nbuttons, d->nhats,
                SDL_IsJoystickHaptic(j) ? "yes" : "no");
        for (int a = 0; a < d->naxes; a++) fprintf(stderr, " %d", SDL_GetJoystickAxis(j, a));
        fprintf(stderr, "\n");
        if (d->wheel && !g_found_at) g_found_at = SDL_GetTicks();
    }
    SDL_free(ids);
}

/* TESTWHEEL=<file>: a wheel of SDL's own making, a G29 by its number, and a joystick of its own for one pedal. The file
 * holds the wheel's two axes, the joystick's two, the hat and the buttons held; without the file they are unplugged */
static void test_wheel(void) {
    static const char *path;
    static SDL_Joystick *j[2];
    static SDL_JoystickID id[2];
    static int init;
    if (!init) path = getenv("TESTWHEEL"), init = 1;
    if (!path) return;
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        for (int i = 0; i < 2 && GetLastError() == ERROR_FILE_NOT_FOUND; i++)
            if (j[i]) SDL_CloseJoystick(j[i]), SDL_DetachVirtualJoystick(id[i]), j[i] = NULL;
        return;
    }
    char text[256];
    DWORD got = 0;
    ReadFile(h, text, sizeof text - 1, &got, NULL);
    CloseHandle(h);
    text[got] = 0;
    for (int i = 0; i < 2; i++)
        if (!j[i]) {
            SDL_VirtualJoystickDesc d;
            SDL_INIT_INTERFACE(&d);
            d.type = i ? SDL_JOYSTICK_TYPE_UNKNOWN : SDL_JOYSTICK_TYPE_WHEEL;
            d.vendor_id = 0x046D, d.product_id = i ? 0x1234 : 0xC24F, d.name = i ? "Test pedals" : "Test wheel";
            d.naxes = 2, d.nbuttons = i ? 0 : 24, d.nhats = !i;
            j[i] = SDL_OpenJoystick(id[i] = SDL_AttachVirtualJoystick(&d));
        }
    int v, used, k = 0;
    uint32_t down = 0;
    for (const char *t = text; sscanf(t, "%d%n", &v, &used) == 1; t += used, k++)
        if (k < 4) SDL_SetJoystickVirtualAxis(j[k / 2], k % 2, (Sint16)v);
        else if (k == 4) SDL_SetJoystickVirtualHat(j[0], 0, (Uint8)v);
        else if (v >= 0 && v < 24) down |= 1u << v;
    for (int b = 0; b < 24 && k > 4; b++) SDL_SetJoystickVirtualButton(j[0], b, down >> b & 1);
}

static void read_settings(void) {
    g_range = cfg_get("WHEELRANGE", "wheel_range", 0), g_dead = cfg_get("WHEELDEAD", "wheel_dead", 0);
    g_strength = cfg_get("WHEELFORCE", "wheel_force", 0), g_reverse = cfg_get("WHEELREVERSE", "wheel_reverse", 0);
}
void wheel_set_range(int v) { g_range = v; }
void wheel_set_dead(int v) { g_dead = v; }
void wheel_set_force(int v) { g_strength = v; }
void wheel_set_reverse(int v) { g_reverse = v; }

void wheel_start(void) {
    selftest();
    g_thread = GetCurrentThreadId();
    atexit(wheel_off);
    for (int i = 0; i < WHEEL_CONTROLS; i++) g_ctl[i].code = -1;
    if (!(g_on = cfg_get("WHEEL", "wheel", 1))) return;
    read_settings();
    if ((g_custom = cfg_saved("wheel_custom", 0) == 1)) load_or_save(0);
    g_feels = getenv("INPUTLOG") != NULL;
    /* wheels newer than SDL's own list: Moza, VRS, Thrustmaster (TS-PC, T80), Xbox 360 ones */
    SDL_SetHint(SDL_HINT_JOYSTICK_WHEEL_DEVICES,
                "0x346e/0x0010,0x346e/0x0012,0x346e/0x0014,0x346e/0x0015,0x346e/0x0016,0x0483/0xa44c,0x044f/0xb655,"
                "0x044f/0xb668,0x044f/0xb66a,0x044f/0xb689,0x045e/0x02a2,0x24c6/0x5b00,0x24c6/0x5b03");
    /* before the joysticks, or SDL may not take their motors in; apart from them, as it may fail */
    if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) fprintf(stderr, "[wheel] no force feedback: %s\n", SDL_GetError());
}

int wheel_takes(uint32_t id) { return g_on && SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_WHEEL; }

int wheel_tick(int front, const uint16_t rumble[2], int learning) {
    static uint64_t looked;
    static int was_learning = -1;
    static uint32_t was;
    if (!g_on) return 0;
    uint64_t now = SDL_GetTicks();
    test_wheel();
    for (int i = 0; i < DEVS; i++)
        if (g_dev[i].j && !SDL_JoystickConnected(g_dev[i].j)) close_dev(&g_dev[i]);
    int begins = learning >= 0 && learning != was_learning;
    if (begins || !looked || now - looked > 2000) open_devs(begins), looked = SDL_GetTicks();
    for (int i = 0; i < DEVS && begins; i++) g_dev[i].noted = 0;
    if (begins) g_stage = 0;
    was_learning = learning;

    for (int i = 0; i < DEVS; i++) {
        Dev *d = &g_dev[i];
        if (!d->j) continue;
        for (int a = 0; a < d->naxes; a++) d->axis[a] = SDL_GetJoystickAxis(d->j, a);
        memset(d->button, 0, sizeof d->button);
        for (int b = 0; b < d->nbuttons; b++) d->button[b / 32] |= (uint32_t)SDL_GetJoystickButton(d->j, b) << b % 32;
        for (int h = 0; h < d->nhats; h++) d->hat[h] = SDL_GetJoystickHat(d->j, h);
    }
    if (InterlockedExchange(&g_reset, 0)) {
        cfg_save("wheel_custom", 0), g_custom = 0;
        AcquireSRWLockExclusive(&g_lock);
        for (int i = 0; i < WHEEL_CONTROLS; i++) g_ctl[i].code = -1;
        ReleaseSRWLockExclusive(&g_lock);
    }
    for (int i = 0; i < DEVS && !g_custom && g_ctl[WC_STEER].code < 0; i++)
        if (g_dev[i].j && g_dev[i].wheel && g_dev[i].naxes) {
            AcquireSRWLockExclusive(&g_lock);
            defaults(&g_dev[i]);
            ReleaseSRWLockExclusive(&g_lock);
        }
    int done = learning >= 0 && learn(learning, now, begins);

    float v[WC_BUTTON] = {0};
    uint32_t down = 0, found = 0;
    Dev *steer = dev_of(&g_ctl[WC_STEER]);
    for (int i = 0; i < WHEEL_CONTROLS; i++)
        if (dev_of(&g_ctl[i])) found |= 1u << i;
    if (front && steer) /* AUTO: 270 of the 900 degrees most turn, as the Xbox's wheels did; an Xbox-mode one is short */
        v[0] = steer_of(raw_axis(&g_ctl[WC_STEER]), g_ctl[WC_STEER].full, g_range > 0 ? g_range : steer->xinput ? 100 : 30, g_dead);
    for (int i = WC_GAS; i <= WC_BRAKE; i++) {
        const Control *c = &g_ctl[i];
        int raw = raw_axis(c);
        if (found >> i & 1 && abs(raw - c->rest) <= abs(c->full - c->rest) / 10) g_armed[i] = 1; /* seen released */
        if (front && found >> i & 1 && g_armed[i]) v[i] = pedal_of(raw, c->rest, c->full);
    }
    for (int b = 0; b < WHEEL_BUTTONS && front; b++) down |= (uint32_t)pressed(&g_ctl[WC_BUTTON + b]) << b;
    if (down & ~was) forza_skip_splash();
    was = down;
    AcquireSRWLockExclusive(&g_lock);
    g_now.steer = v[WC_STEER], g_now.gas = v[WC_GAS], g_now.brake = v[WC_BRAKE], g_now.buttons = down, g_now.found = found, g_now.front = front;
    snprintf(g_now.name, sizeof g_now.name, "%s", steer ? steer->name : "");
    ReleaseSRWLockExclusive(&g_lock);

    static uint16_t sent[2];
    static uint64_t resend;
    if (steer && steer->xinput) { /* its motors are a pad's */
        static const uint16_t still[2];
        const uint16_t *r = front && !g_off ? rumble : still;
        if (r[0] != sent[0] || r[1] != sent[1] || ((r[0] || r[1]) && now >= resend))
            SDL_RumbleJoystick(steer->j, r[0], r[1], 1000), sent[0] = r[0], sent[1] = r[1], resend = now + 500;
    }
    force_tick(front && !g_off, rumble, now);
    return done;
}

/* ---------------- the game's side ---------------- */

uint32_t wheel_buttons(void) {
    AcquireSRWLockShared(&g_lock);
    uint32_t b = g_now.buttons;
    ReleaseSRWLockShared(&g_lock);
    return b;
}

/* The pedals always work. Whoever steered last steers: the game treats a pad and a wheel differently, so not both at
 * once; turning the wheel takes over, a stick or a key that steers takes it back */
int wheel_drive(int other, float *steer, float *gas, float *brake) {
    static int seen;
    static float at;
    AcquireSRWLockShared(&g_lock);
    *steer = g_now.steer, *gas = g_now.gas, *brake = g_now.brake;
    int there = g_now.front && g_now.found >> WC_STEER & 1;
    ReleaseSRWLockShared(&g_lock);
    if (other) g_steers = 0;
    if (!there) return seen = 0; /* perhaps only for a moment: g_steers stays as it was */
    if (!other && seen && fabsf(*steer - at) > 0.03f) g_steers = 1;
    if (g_steers || other || !seen) at = *steer; /* one left lying off the middle has not been turned */
    seen = 1;
    return g_steers;
}

/* only while the wheel steers: else its own force would turn a wheel nobody holds, and that would steer the car */
int wheel_forceful(void) { return g_strength > 0 && g_steers; }
void wheel_force(float side, float slip, float mass, float speed) {
    g_pull = pull_of(side, slip, mass, speed), g_pull_at = SDL_GetTicks();
}

void wheel_reset(void) { InterlockedExchange(&g_reset, 1); }

/* a row of Recomp Settings > STEERING WHEEL: what a control is set to and reads now, or what to do while it is learned */
void wheel_text(int i, int desc, int learning, char *t, size_t n) {
    AcquireSRWLockShared(&g_lock);
    Control c = g_ctl[i];
    float v = i == WC_STEER ? g_now.steer : i == WC_GAS ? g_now.gas : g_now.brake;
    int there = g_now.found >> i & 1, kind = c.code >> 12 & 15, k = c.code & 0xFFF, pct = (int)(fabsf(v) * 100 + 0.5f);
    char name[64], what[32];
    memcpy(name, g_now.name, sizeof name);
    ReleaseSRWLockShared(&g_lock);
    if (desc) {
        for (char *p = name; *p; p++)
            if (*p < 32 || *p > 126) *p = '?';
        if (i == WC_STEER && *name) snprintf(t, n, "%.36s. If it steers the wrong way, select this and turn it left.", name);
        else if (i == WC_STEER) snprintf(t, n, "No steering wheel found. Set it to PC mode, not Xbox mode, then select this and turn it left.");
        else if (i < WC_BUTTON) snprintf(t, n, "Foot off, select, press it all the way down, let it go. Then this shows how far it is down.");
        else snprintf(t, n, "%s Select, then press the wheel's button for it.", i < WC_BUTTON + WDO_SELECT ? "In a race." : "In menus.");
        return;
    }
    static const char *const hat[] = {"UP", "RIGHT", "DOWN", "LEFT"};
    if (learning) snprintf(what, sizeof what, i == WC_STEER ? "TURN IT LEFT" : i < WC_BUTTON && g_stage ? "LET IT GO" : "PRESS IT");
    else if (c.code < 0) snprintf(what, sizeof what, i == WC_STEER ? "NO WHEEL" : i < WC_BUTTON ? "NOT SET" : "NONE");
    else if (!there) snprintf(what, sizeof what, "NOT FOUND");
    else if (i == WC_STEER) snprintf(what, sizeof what, pct ? "%d%% %s" : "MIDDLE", pct, v < 0 ? "LEFT" : "RIGHT");
    else if (i < WC_BUTTON) snprintf(what, sizeof what, "%d%%", pct);
    else if (kind == HAT) snprintf(what, sizeof what, "HAT %s", hat[k % 4]);
    else snprintf(what, sizeof what, "BUTTON %d", k + 1); /* from 1, as Windows counts them */
    const char *label = i == WC_STEER ? "STEERING" : i == WC_GAS ? "ACCELERATOR" : i == WC_BRAKE ? "BRAKE" : input_wheel_label(i - WC_BUTTON);
    const char *end = strstr(label, " BUTTON"); /* "BLACK BUTTON": a row holds 24 letters */
    snprintf(t, n, "%s%.*s: %s", i >= WC_BUTTON + WDO_SELECT ? "MENU " : "", end ? (int)(end - label) : 99, label, what);
}

/* a wheel whose pedals are not set yet: said on screen for the first while, but not over a race */
void wheel_hint(char *t, size_t n) {
    AcquireSRWLockShared(&g_lock);
    int need = g_now.found & 1 && (g_ctl[WC_GAS].code < 0 || g_ctl[WC_BRAKE].code < 0);
    ReleaseSRWLockShared(&g_lock);
    if (!need || SDL_GetTicks() - g_found_at > 90000 || forza_race_view()) return;
    snprintf(t, n, "Steering wheel found. Set it up in Recomp Settings > Steering Wheel");
}
