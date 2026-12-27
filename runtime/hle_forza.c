/* Forza-specific host replacements: the enhancements that need the game's own code to choose differently. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#include "photo.h"
#include "wheel.h"
#include "xbox.h"
#include "forza_addresses.h"

#define ARG(i) M32(c->esp + 4 + 4 * (i))

/* Forza's bool __thiscall DisplayMode::Supported(max_width): the check Forza's display-mode picker runs
 * over its table {width, height, progressive, widescreen}: 1920x1080i, 1280x720p, 720x480p/i wide, 640x480p/i.
 * Every caller caps the width at 640, so retail Forza never leaves 480 lines though the table and engine hold HD
 * modes. This is the original check with the cap raised to the VIDEOMODE asked for (720: 1280, 1080: 1920); the
 * video flags are the ones the kernel reports from the same settings (XGetVideoFlags >> 16: 1 widescreen, 2 720p,
 * 4 1080i, 8 480p). */
void hle_ForzaDisplayModeSupported(X86Ctx *c) {
    uint32_t mode = c->ecx, max_w = ARG(0), w = M32(mode), h = M32(mode + 4);
    int lines = cfg_video_lines(), progressive = M8(mode + 8), wide = M8(mode + 9), ok = 1;
    uint32_t flags = (cfg_widescreen() ? 1 : 0) | (lines >= 720 ? 2 | 8 : 0) | (lines >= 1080 ? 4 : 0);
    if (lines >= 1080) max_w = 1920;
    else if (lines >= 720) max_w = 1280;
    if ((int32_t)max_w > 0 && w > max_w) ok = 0;
    if (h == 480 && ((wide && !(flags & 1)) || (progressive && !(flags & 8)))) ok = 0;
    if (h == 720 && !(flags & 2)) ok = 0;
    if (h == 1080 && !(flags & 4)) ok = 0;
    c->eax = ok;
    c->esp += 8; /* return address and the argument */
}

/* Frame rate (FRAME RATE: 30, 60, 120, 144). The game paces itself by the refresh rate (FORZA_REFRESH_RATE: 60, 50
 * for PAL), vblanks per frame (FORZA_VBLANKS_PER_FRAME, 2 in the image), and from them D3D's presentation interval
 * and each frame's time step (FORZA_ADDR_FRAME_STEP divides vblanks per frame by refresh; its mode is
 * FORZA_FRAME_TIME_MODE): a fixed 1/30 s, so the game is locked at 30 and a
 * frame drawn late slows it. Above 30, vblanks per frame is 1 (ONE_OR_IMMEDIATE: every vblank may bring a frame), the
 * vblank runs at the rate chosen (thread.c), and the refresh the step divides by follows how many vblanks the last
 * frame actually took (144 / 3 = 48: 1/48 s), so the game keeps real time at whatever rate it manages. Not vblanks
 * per frame itself: the game rebuilds
 * its presentation interval from that, and a slow frame then locked it to every third vblank. */
int g_vblank_hz = 60; /* the emulated vblank's rate (thread.c) */
static int g_fps, g_autodrive;

/* FRAME RATE AUTO: the refresh rate of the screen the window opens on, so each frame is on screen for one refresh (60
 * a second on a 144 Hz screen without G-Sync / FreeSync showed each for 2 and 3 refreshes in turn: a judder). Windows
 * gives 59.94 Hz as 59; past 165 it is halved (240 -> 120), and 60 is the least. */
static int screen_rate(void) {
    DEVMODEA dm = {.dmSize = sizeof dm};
    int f = EnumDisplaySettingsA(render_screen(), ENUM_CURRENT_SETTINGS, &dm) ? (int)dm.dmDisplayFrequency : 60;
    static const int common[] = {60, 75, 90, 100, 120, 144, 165, 240}; /* 59 -> 60, 143 -> 144, 164 -> 165... */
    for (int i = 0; i < 8; i++)
        if (f + 1 == common[i]) f++;
    while (f > 165) f /= 2;
    return f < 60 ? 60 : f;
}

int forza_fps(void) { return g_fps; }

/* a key or button ends the start-up screens (#64): the shortest times they stay up, 1.8 s twice and 2.8 s, which only
 * they (000630F0) read, over and over */
static volatile LONG g_skip_splash;
void forza_skip_splash(void) {
    g_skip_splash = 1;
    MF64(0x491558u) = MF64(0x4914B0u) = 0;
}

static void set_fov(int percent), set_car_detail(int high);
void forza_init(void) {
    if (g_skip_splash) forza_skip_splash(); /* pressed before load_xbe, which wrote over those zeros */
    g_fps = cfg_get("FRAMERATE", "framerate", 0);
    if (!g_fps) fprintf(stderr, "[forza] frame rate: auto, %d (the screen's refresh rate)\n", g_fps = screen_rate());
    if (g_fps > 60) g_vblank_hz = g_fps;
    if (g_fps != 30) M32(FORZA_VBLANKS_PER_FRAME) = 1; /* before the game builds its presentation interval from it */
    g_autodrive = getenv("AUTODRIVE") != NULL;
    set_fov(cfg_get("FOV", "fov", 100)), set_car_detail(cfg_get("CARDETAIL", "cardetail", 0));
    look_set_mode(cfg_get("MOUSELOOK", "mouselook", 0)), look_set_speed(cfg_get("MOUSESPEED", "mousespeed", 100));
    look_set_invert(cfg_get("MOUSEINVERT", "mouseinvert", 0));
    /* ULTRAWIDE: the camera's aspect (0x554F00) comes from these, 16:9 and split-screen's 32:9 (0x95A54, 0x1DA9C0);
     * the game keeps the vertical view and sees more to the sides. The showroom's (0x33AB9E: viewport width / height
     * x 0x495CD4, the 4:3 aspect, which is how much wider a 16:9 screen shows a pixel than 640x480 does) too; the
     * 4:3 camera's other two reads of it (0x95A92, 0x1DA9E7) are for a 4:3 picture, which ULTRAWIDE leaves alone */
    MF32(FORZA_WIDEN_ASPECT_16_9) *= render_widen(), MF32(FORZA_WIDEN_ASPECT_32_9) *= render_widen(),
    MF32(FORZA_WIDEN_ASPECT_4_3) *= render_widen();
}

/* AUTODRIVE=1 (testing): the player's car drives itself. The human driver reads controls from the pad, and the game's
 * AI driver normally writes them again after the replay records them. Here the player's car runs without that second
 * driver, so it steps once, inside the human driver. The change is limited to the player's car and the AI's driving
 * mode (in its other mode it holds the car on the grid). This lets scripts finish races and check results, replays,
 * and career progression. The game's debug auto-driver wanders off the track, so the player's AI driver is used only
 * for the automated run. In ordinary play the AI takes over after the finish as usual.
 * shortcut: replays of automated races leave the race path after a while, so they confirm the results screen and
 * replay flow but not faithful replay behavior. Drivatar lessons are driven by hand because they lack the planning
 * list the AI expects. */
static uint16_t slip_ramp(float slip, float deadzone, float full_scale, float exponent) {
    if (!isfinite(slip) || slip <= deadzone) return 0;
    float t = (slip - deadzone) / (full_scale - deadzone);
    if (t > 1.0f) t = 1.0f;
    /* A concave curve brings more of the output into the first part of the ramp. */
    float strength = 1.5f * powf(t, exponent);
    if (strength > 1.0f) strength = 1.0f;
    return (uint16_t)(strength * 65535.0f);
}

static uint16_t brake_slip_rumble(float slip) {
    /* Early, progressive warning before the grip breaks. */
    return slip_ramp(slip, 2.0f, 25.0f, 0.60f);
}

static int trigger_gain_percent(void) {
    static int gain = -1;
    if (gain < 0) gain = cfg_get("TRIGGERGAIN", "triggergain", 150);
    return gain;
}

static uint16_t accel_slip_rumble(float slip) {
    /* Wheelspin starts earlier than before and builds strongly from low slip. */
    return slip_ramp(slip, 2.5f, 25.0f, 0.75f);
}
static uint32_t g_trigger_player_car;
static uint32_t g_trigger_seen_base[32];
/* The game's own four-wheel slip pass: aggregate its result once per four wheels. */
static GuestFn original_wheel_slip(void) {
    static GuestFn fn;
    if (!fn) {
        HMODULE game = GetModuleHandleA("forza_recomp.dll");
        if (game) fn = (GuestFn)GetProcAddress(game, FORZA_EXPORT_WHEEL_SLIP);
    }
    return fn;
}
void hle_ForzaWheelSlip(X86Ctx *c) {
    uint32_t base = ARG(0), wheel = ARG(1), result_ctx = c->ecx;
    int trace = getenv("TRIGGERTRACE") != NULL;
    GuestFn original = original_wheel_slip();
    if (!original) {
        fprintf(stderr, "[input] missing lifted wheel-slip function %s\n", FORZA_EXPORT_WHEEL_SLIP);
        return;
    }
    original(c);

    /* CarDrivers identifies the player's human driver. Ignore physics objects that link to other cars;
     * otherwise a later AI car with no slip overwrites the player's rumble request. */
    if (!forza_racing()) g_trigger_player_car = 0;
    if (!g_trigger_player_car || M32(base + 0x3250u) != g_trigger_player_car) return;

    static unsigned valid;
    static uint32_t old_wheel[4];
    static unsigned old_contact[4];
    static float old_l[4], old_d[4], old_r[4];
    static float batch_max, batch_driven_max, batch_handbrake_max;
    static unsigned batch_drivetrain;
    static float batch_l[4], batch_d[4];
    static unsigned batch_contact;
    static int last_trace_phase = -1;
    static ULONGLONG last_trace_log;
    /* The hook is called once per wheel, but its global call order can drift
     * when physics updates are interleaved. Derive the axle index from the
     * wheel object's address instead of assigning indices by call count. */
    uint32_t first_wheel = base + 0xE84u;
    if (wheel < first_wheel) return;
    uint32_t wheel_offset = wheel - first_wheel;
    if (wheel_offset % 0x2D8u != 0 || wheel_offset / 0x2D8u >= 4) return;
    unsigned i = wheel_offset / 0x2D8u;
    if (trace && i == 0) {
        unsigned n;
        for (n = 0; n < 32 && g_trigger_seen_base[n] && g_trigger_seen_base[n] != base; n++) {}
        if (n < 32 && !g_trigger_seen_base[n]) {
            g_trigger_seen_base[n] = base;
            int car_link = -1, physics_link = -1;
            if (g_trigger_player_car) {
                for (unsigned off = 0; off < 0x3000; off += 4) {
                    uint32_t ptr = M32(g_trigger_player_car + off);
                    if (ptr >= base && ptr < base + 0x1000u) { car_link = (int)off; break; }
                }
                for (unsigned off = 0; off < 0xE84; off += 4) {
                    uint32_t ptr = M32(base + off);
                    if (ptr >= g_trigger_player_car && ptr < g_trigger_player_car + 0x1000u) {
                        physics_link = (int)off; break;
                    }
                }
            }
            fprintf(stderr, "[trigger] wheel-context base=%08X player-car=%08X delta=%08X is-player=%d car-link=+%03X physics-link=+%03X\n",
                    base, g_trigger_player_car, base - g_trigger_player_car, base == g_trigger_player_car,
                    car_link, physics_link);
        }
    }
    float longitudinal = MF32(wheel + 0x1C8u), lateral = MF32(wheel + 0x1D0u);
    float computed = MF32(result_ctx + 0x2Cu);
    unsigned contact = M8(wheel + 0x134u) != 0;
    float combined_slip = sqrtf(longitudinal * longitudinal + lateral * lateral);
    /* The physics object starts 0x10 before the hook's base: wheel0 is base+0xEA4,
     * while the loaded drivetrain enum is root+0x1B1C (NonUpgradeData.Type). */
    unsigned drivetrain = M32(base + 0x1B0Cu); /* FWD=0, RWD=1, AWD=2 */
    if (i == 0) batch_drivetrain = drivetrain;
    batch_l[i] = longitudinal;
    batch_d[i] = lateral;
    if (contact) batch_contact |= 1u << i;
    if (contact && isfinite(combined_slip)) {
        if (combined_slip > batch_max) batch_max = combined_slip;
        /* The log confirms wheel indices 0/1 are the driven axle on FWD cars,
         * while indices 2/3 are the driven axle on RWD cars. */
        int driven = drivetrain > 2 || drivetrain == 2 || (drivetrain == 0 && i < 2) ||
                     (drivetrain == 1 && i >= 2);
        if (driven && combined_slip > batch_driven_max) batch_driven_max = combined_slip;
        if (i >= 2 && combined_slip > batch_handbrake_max) batch_handbrake_max = combined_slip;
    }

    if (trace && (!(valid & (1u << i)) || old_wheel[i] != wheel || old_contact[i] != contact ||
                  fabsf(old_l[i] - longitudinal) > 0.05f || fabsf(old_d[i] - lateral) > 0.1f ||
                  fabsf(old_r[i] - computed) > 0.1f)) {
        fprintf(stderr, "[trigger] game-wheel idx=%u base=%08X wheel=%08X contact=%u L=%.4f D=%.4f result=%.4f combined=%.4f\n",
                i, base, wheel, contact, longitudinal, lateral, computed, combined_slip);
        old_wheel[i] = wheel; old_contact[i] = contact;
        old_l[i] = longitudinal; old_d[i] = lateral; old_r[i] = computed;
        valid |= 1u << i;
    }

    if (i == 3) {
        float gained_brake = batch_max * (float)trigger_gain_percent() / 100.0f;
        uint8_t pedal_brake = 0, pedal_accel = 0, ebrake = 0;
        input_racing_actions(&pedal_brake, &pedal_accel, &ebrake);
        /* Gas rumble follows only the drivetrain's driven axle. */
        float accel_slip = batch_driven_max;
        float gained_accel = accel_slip * (float)trigger_gain_percent() / 100.0f;
        uint16_t brake = forza_racing() ? brake_slip_rumble(gained_brake) : 0;
        uint16_t accel = forza_racing() ? accel_slip_rumble(gained_accel) : 0;
        input_set_trigger_rumble(0, brake, accel);
        if (trace) {
            float max_lateral = 0.0f;
            for (unsigned w = 0; w < 4; w++)
                if ((batch_contact & (1u << w)) && fabsf(batch_d[w]) > max_lateral)
                    max_lateral = fabsf(batch_d[w]);
            int phase = ebrake >= 128 && max_lateral >= 2.0f ? 3
                      : pedal_accel >= 240 && pedal_brake < 40 ? 1
                      : pedal_brake >= 240 && pedal_accel < 40 ? 2
                      : ebrake >= 128 ? 6
                      : pedal_accel >= 128 && pedal_brake >= 128 ? 7
                      : pedal_accel >= 128 ? 4
                      : pedal_brake >= 128 ? 5 : 0;
            static const char *const phase_name[] = {
                "coast", "full-throttle", "full-brake", "handbrake-drift", "accelerating", "braking",
                "handbrake", "mixed-pedals"
            };
            ULONGLONG now = GetTickCount64();
            if (phase != last_trace_phase || now - last_trace_log >= 250) {
                fprintf(stderr, "[trigger] sample phase=%s gas=%u brake=%u handbrake=%u ",
                        phase_name[phase], pedal_accel, pedal_brake, ebrake);
                for (unsigned w = 0; w < 4; w++)
                    fprintf(stderr, "w%u=%s(%.3f,%.3f) ", w,
                            batch_contact & (1u << w) ? "" : "off/", batch_l[w], batch_d[w]);
                static const char *const drive_name[] = {"FWD", "RWD", "AWD"};
                fprintf(stderr, "drivetrain=%s(%u) all-max=%.3f driven-max=%.3f handbrake-rear-max=%.3f "
                                "rumble-brake=%u rumble-accel=%u racing=%d\n",
                        batch_drivetrain <= 2 ? drive_name[batch_drivetrain] : "unknown", batch_drivetrain,
                        batch_max, batch_driven_max, batch_handbrake_max, brake, accel, forza_racing());
                last_trace_phase = phase;
                last_trace_log = now;
            }
        }
        batch_max = batch_driven_max = batch_handbrake_max = 0.0f;
        batch_contact = 0;
    }
}
static uint32_t g_auto_car, g_auto_ai; /* the player's car and its AI during 0xB0A50 */

/* Force feedback, from player 1's car as the physics' last step left it: +0x10 is its body, with the mean sideways force
 * of each front tyre (+0xFE0, +0x12B8), their slip over the slip of most grip (+0x1010, +0x12E8), the mass, and the
 * speed along where it points */
static void feel(X86Ctx *c, uint32_t car) {
    uint32_t d = M32(car + 0xA0) + 0x10, ecx = c->ecx, edx = c->edx;
    if (!wheel_forceful() || !forza_racing() || d == 0x10 || M32(car + 0x14) || M32(car + 0x314)) return;
    c->ecx = car;
    int human = guest_call(c, 0x722E0, 0, NULL) != 0; /* not the AI that takes over after the finish */
    c->ecx = ecx, c->edx = edx;
    if (!human) return;
    float a = MF32(d + 0x1010), b = MF32(d + 0x12E8), v = 0;
    for (int k = 0; k < 12; k += 4) v += MF32(d + 0x34 + k) * MF32(d + 0x28 + k);
    wheel_force(MF32(d + 0xFE0) + MF32(d + 0x12B8), (a < 0 ? -a : a) > (b < 0 ? -b : b) ? a : b, MF32(d + 0xA0), v);
}

void hle_ForzaCarDrivers(X86Ctx *c) {
    uint32_t car = M32(c->esp + 4), human = M32(car + 0x40), ai = M32(car + 0x44);
    int player = human && M32(human) == FORZA_HUMAN_DRIVER_VTBL;
    achieve_car(car, player);
    if (player) {
        if (getenv("TRIGGERTRACE") && g_trigger_player_car != car)
            fprintf(stderr, "[trigger] player car=%08X human=%08X\n", car, human);
        g_trigger_player_car = car;
        feel(c, car);
    }
    if (!g_autodrive || !player || !ai) {
        FORZA_ORIG_CAR_DRIVERS(c);
        return;
    }
    g_auto_car = car, g_auto_ai = ai;
    M32(car + 0x44) = 0;
    FORZA_ORIG_CAR_DRIVERS(c);
    M32(car + 0x44) = ai;
    g_auto_car = g_auto_ai = 0;
}

extern GuestFn FORZA_ORIG_HUMAN_CONTROLS;
void hle_ForzaHumanControls(X86Ctx *c) {
    uint32_t self = c->ecx, car = M32(self + 0x18), ai = car && car == g_auto_car ? g_auto_ai : 0;
    if (car) g_trigger_player_car = car;
    if (!ai) { /* the car's controls: accelerator, brake, steering (127: full right), flags (bits 5-6: how it steers) */
        uint32_t ctl = M32(c->esp + 4), in = M32(c->esp + 8);
        float steer, gas, brake;
        FORZA_ORIG_HUMAN_CONTROLS(c);
        if (M32(in + 0x20) || M8(in + 4)) return; /* not player 1, or not heard now */
        int wheel = wheel_drive(M8(ctl + 2) != 0, &steer, &gas, &brake);
        if (gas * 255 > M8(ctl)) M8(ctl) = (uint8_t)(gas * 255);
        if (brake * 255 > M8(ctl + 1)) M8(ctl + 1) = (uint8_t)(brake * 255);
        if (wheel) { /* 1, as for the Xbox's wheels: no slow turning, and more lock than a pad gets. Replays keep it */
            M8(ctl + 2) = (uint8_t)(int8_t)(steer * 127);
            M8(ctl + 3) = (uint8_t)((M8(ctl + 3) & ~0x60) | 0x20);
        }
        return;
    }
    uint32_t ctl = M32(c->esp + 4), arg = M32(c->esp + 8), mode = M32(ai + 0x64); /* return address, the controls, the
                                                                                    * step's input */
    M32(ai + 0x64) = 0;
    M8(ai + 0x14) = 1; /* plan this step: the race loop shares planning among the cars, but not to this one */
    c->ecx = ai;
    guest_call(c, M32(M32(ai) + 0xC), 1, &arg);
    c->ecx = self;
    M32(ai + 0x64) = mode;
    if (M8(ctl + 3) & 0x60) { /* steering as a float (bits 5-6): into the byte a replay records */
        float f = MF32(ctl + 4), x = (f < 0 ? -f : f) - 1.0f;
        int v = (int)((1.0 - (double)x * x * x * x) * 127.0);
        v = v < 0 ? 0 : v > 127 ? 127 : v;
        M8(ctl + 2) = (uint8_t)(f < 0 ? -v : v);
        M8(ctl + 3) &= ~0x60;
        MF32(ctl + 4) = 0;
    }
    c->esp += 12; /* ret 8 */
}

/* The race view asks its camera manager for the field of view (up and down, radians, in st0) of the camera in use, once
 * a frame, and builds the picture and what is in view from it; the mirror, the map, the reflections and the showroom set
 * their own. FIELD OF VIEW (percent) widens the four cameras one drives with, by their vtables: near and far chase, hood
 * and bumper; TV, pre-race and pit cameras keep their shots. By the tangent, so the zoom with speed (53 to 64 degrees)
 * keeps its feel. */
static int g_fov = 100;
static double g_wider = 1; /* the race view's width over its camera's own */
static float g_own_fov;    /* that camera's own */
/* the race view's field of view, a near plane and its far plane (forza_view), and when. The game's near plane is 1 cm,
 * which leaves FSR's depth no precision; with 10 cm for the depth and for FSR alike, distances come out the same */
static float g_view[3] = {0, 0.1f};
static ULONGLONG g_view_at;
extern GuestFn o_000D2550, o_001E3290, o_001FA7B0;
void hle_ForzaCameraFov(X86Ctx *c) {
    uint32_t vt = M32(M32(c->ecx + 0xCA0));
    o_000D2550(c);
    g_own_fov = (float)ST(0), g_wider = 1;
    if (g_fov > 100 && (vt == 0x499CF4 || vt == 0x499D30 || vt == 0x499D6C || vt == 0x499DA8)) {
        const double half = 53 / 2.0 / 57.29578;
        g_wider = tan(half * g_fov / 100) / tan(half);
        ST(0) = 2 * atan(g_wider * tan(ST(0) / 2));
    }
    g_view[0] = (float)ST(0), g_view[2] = MF32(0x554EFC), g_view_at = GetTickCount64();
}

/* Two rules go by the size of things on the screen, and would show less in a wider view, as if the player had driven
 * away from it. The small things along the track (0x1E3290: is it in view, and large enough?) take the tangent of the
 * whole angle: at 40% wider and 100 mph, something a metre across would come up at 31 m, not 137. */
void hle_ForzaObjectShown(X86Ctx *c) {
    float now = MF32(0x5DA8B0);
    if (now == g_view[0]) MF32(0x5DA8B0) = g_own_fov; /* the race view's, not the mirror's */
    o_001E3290(c);
    MF32(0x5DA8B0) = now;
}
/* And the other cars' detail (below; ecx = the car's model, its width on the screen), by ULTRAWIDE's width too */
void hle_ForzaCarSize(X86Ctx *c) {
    MF32(c->esp + 4) *= (float)(g_wider * render_widen());
    o_001FA7B0(c);
}
static void set_fov(int percent) { g_fov = percent < 100 ? 100 : percent > 140 ? 140 : percent; }

int forza_view(float v[3]) { /* any thread */
    memcpy(v, g_view, sizeof g_view);
    return g_view_at && GetTickCount64() - g_view_at < 250;
}

/* CAR DETAIL: the game picks which of a car's four models to draw (0x1FA630) by a rule per kind of car, from a table.
 * The other cars' rule goes by their size on the screen: the second model near, the fourth from about 23 m. HIGH gives
 * them the table's rule for "always the second"; the first looks the same from there and costs more. */
static void set_car_detail(int high) { M32(0x1FA798u) = high ? 0x1FA75Fu : 0x1FA669u; }

/* D3D's Lock2DSurface(pixel container, level, face, locked rect, rect, flags): the CPU is about to read or write a
 * surface; once D3D has waited for the GPU, a level 0 the game rendered to is copied back from its host target
 * (render.c), which is all that was ever drawn. Data (+4) is the surface's physical address. */
void render_readback(uint32_t addr, uint32_t fmt, uint32_t size);
extern GuestFn FORZA_ORIG_LOCK_2D_SURFACE;
void hle_Lock2DSurface(X86Ctx *c) {
    uint32_t p = ARG(0), level = ARG(1);
    FORZA_ORIG_LOCK_2D_SURFACE(c);
    if (!level) render_readback(M32(p + 4), M32(p + 0xC), M32(p + 0x10));
}

void forza_vblank(void) {
    static uint32_t shown, vblanks;
    if (g_fps == 30) return;
    uint32_t now = nv2a_display();
    vblanks++;
    if (now != shown) { /* a new frame on screen: the next ones step as long as it took (at most 1/15 s: loads) */
        uint32_t most = g_vblank_hz / 15; /* 4 vblanks at 60: held to 4 at 144 too, below 36 FPS the game ran slow */
        if (vblanks > most) vblanks = most;
        if (shown) M32(0x554F30u) = (g_vblank_hz + vblanks / 2) / vblanks; /* whole, rounded */
        shown = now, vblanks = 0;
    }
}

/* ---------------- Recomp Settings menu ----------------
 * Main menu items after OPTIONS: ACHIEVEMENTS (page 4), RECOMP SETTINGS and QUIT GAME. RECOMP SETTINGS opens a
 * screen built like Options: a title, then items added by the menu item constructor (label, description, icon, factory,
 * 0)) whose rows are this port's settings and pages of keyboard keys and controller buttons. A row's "factory" (called with ecx = the row's holder, which tells the rows apart) cycles its value in
 * recomp.ini, starts waiting for a new key, or opens a page; one that returns no screen is taken as a return to this
 * one. Menu text is a LocString {own text, -, string table FORZA_STRINGS, u16 id} resolved by the table's Lookup
 * whenever it is drawn, so ids from 0xF000 up are answered here, with the values as saved. */
extern GuestFn FORZA_ORIG_STRING_LOOKUP; /* lifted originals for the selected XBE */
extern GuestFn FORZA_ORIG_MAIN_MENU;
extern GuestFn FORZA_ORIG_UI_SWITCH;

#define STRINGS FORZA_STRINGS
#define MY_ID 0xF000u     /* 0: entry and title, 1: its description, then label and description per row
                           * (the game's own string tables stop at id 10010) */
#define SLOTS 512 /* ids: 2 per row; their strings take SLOTS * 384 bytes of guest memory */

typedef struct {
    const char *key, *label, *desc; /* descriptions get three lines of about 37 characters */
    int def, n, values[8];
    const char *names[8];
    void (*apply)(int value); /* now, or NULL: at the next start */
} Setting;
static const Setting g_settings[] = {
    {"language", "LANGUAGE", "The language of the game's menus and text. Takes effect the next time the game starts.",
     1, 8, {1, 3, 4, 5, 6, 2, 7, 8}, {"ENGLISH", "GERMAN", "FRENCH", "SPANISH", "ITALIAN", "JAPANESE", "KOREAN", "CHINESE"},
     NULL},
    {"widescreen", "WIDESCREEN", "Native 16:9 picture instead of 4:3; 720p and 1080i are always 16:9. Takes effect at the next start.",
     1, 2, {1, 0}, {"ON", "OFF"}, NULL},
    {"ultrawide", "ULTRAWIDE", "A wider view on an ultrawide screen; the HUD at its edges, menus 16:9. Takes effect at the next start.",
     0, 2, {0, 1}, {"OFF", "ON"}, NULL},
    {"menusides", "MENU SIDES", "With ULTRAWIDE: the menus' sides filled from their picture, blurred, or black as before.",
     1, 2, {1, 0}, {"FILLED", "BLACK"}, render_menusides},
    {"videomode", "VIDEO MODE", "Render resolution; 720p and 1080i are HD: sharper, but slower. Takes effect at the next start.",
     480, 3, {480, 720, 1080}, {"480P", "720P", "1080I"}, NULL},
    {"renderscale", "RENDER SCALE", "Draws each frame this many times larger; sharper, but slower. Takes effect at the next start.",
     DEF_RENDERSCALE, 4, {1, 2, 3, 4}, {"1X", "2X", "3X", "4X"}, NULL},
    {"fullscreen", "FULLSCREEN", "Borderless: fills the whole screen, with no title bar or frame. Alt+Enter switches it too.",
     0, 2, {0, 1}, {"OFF", "ON"}, render_fullscreen},
    {"anisotropy", "TEXTURE FILTER", "Anisotropic filtering keeps the road and other textures sharp at a distance.",
     DEF_ANISOTROPY, 5, {1, 2, 4, 8, 16}, {"OFF", "2X", "4X", "8X", "16X"}, render_anisotropy},
    {"fsr", "UPSCALING", "DLSS (NVIDIA RTX) and FSR 3 rebuild the picture from several frames; FSR 1 sharpens one.",
     DEF_FSR, 4, {1, 2, 3, 0}, {"FSR 1", "DLSS", "FSR 3", "BILINEAR"}, render_fsr},
    {"hdr", "HDR", "Experimental. The sun's glints and lights shine brighter than white, on a screen with HDR on in Windows.",
     0, 2, {0, 1}, {"OFF", "ON"}, render_hdr},
    {"hdrwhite", "HDR BRIGHTNESS", "How bright white text is, and the picture with it. Lower leaves the lights more room to shine.",
     0, 8, {0, 100, 150, 200, 250, 300, 400, 500},
     {"AUTO", "100 NITS", "150 NITS", "200 NITS", "250 NITS", "300 NITS", "400 NITS", "500 NITS"}, render_hdrwhite},
    {"hdrpeak", "HDR PEAK", "The brightest your screen can show. AUTO: what it tells Windows.",
     0, 8, {0, 400, 600, 800, 1000, 1500, 2000, 4000},
     {"AUTO", "400 NITS", "600 NITS", "800 NITS", "1000 NITS", "1500 NITS", "2000 NITS", "4000 NITS"}, render_hdrpeak},
    {"fov", "FIELD OF VIEW", "A wider view while driving, from every camera. The mirror and the replays' TV cameras keep theirs.",
     100, 5, {100, 110, 120, 130, 140}, {"ORIGINAL", "10% WIDER", "20% WIDER", "30% WIDER", "40% WIDER"}, set_fov},
    {"cardetail", "CAR DETAIL", "HIGH: the other cars keep their badges, mirrors and exhausts further away. A little slower in a pack.",
     0, 2, {0, 1}, {"ORIGINAL", "HIGH"}, set_car_detail},
    {"shadows", "SHADOW QUALITY", "HIGH: your car's shadow has a smooth edge, without steps. Needs RENDER SCALE 2X or more.",
     0, 2, {0, 1}, {"ORIGINAL", "HIGH"}, render_shadows},
    {"framerate", "FRAME RATE", "AUTO: the screen's refresh rate, so frames come evenly. 30 as on the Xbox. Takes effect at the next start.",
     0, 5, {0, 60, 120, 144, 30}, {"AUTO", "60", "120", "144", "30"}, NULL},
    {"prompts", "PROMPTS", "The buttons the game shows. AUTO follows the keyboard or controller last used.",
     0, 6, {0, 1, 2, 3, 5, 4}, {"AUTO", "KEYBOARD", "XBOX", "PLAYSTATION", "STEAM DECK", "ORIGINAL"}, input_set_prompts},
    {"shoulders", "SHIFT ON SHOULDERS", "Controllers in a race: RB shifts up, LB down; camera and HUD move to the right and left stick clicks.",
     0, 2, {0, 1}, {"OFF", "ON"}, input_set_shoulders},
    {"rumble", "RUMBLE STRENGTH", "How hard controllers rumble. Options > Controller Options turns it off.", 100, 4,
     {100, 75, 50, 25}, {"100%", "75%", "50%", "25%"}, input_set_rumble},
    {"mouselook", "MOUSE LOOK", "Look around with the mouse in a race; its middle button looks ahead again. Pause lets the mouse go.",
     0, 3, {0, 1, 2}, {"OFF", "SWINGS BACK", "STAYS"}, look_set_mode},
    {"mousespeed", "MOUSE SPEED", "MOUSE LOOK: how far the view turns as the mouse moves.", 100, 7,
     {25, 50, 75, 100, 150, 200, 300}, {"25%", "50%", "75%", "100%", "150%", "200%", "300%"}, look_set_speed},
    {"mouseinvert", "INVERT MOUSE", "MOUSE LOOK: pushing the mouse away looks down, not up.", 0, 2, {0, 1}, {"OFF", "ON"},
     look_set_invert},
    {"texpack", "TEXTURE PACK", "Replacement textures from the textures folder, such as the 4x upscaled pack.",
     1, 2, {1, 0}, {"ON", "OFF"}, render_texpack},
    {"videos", "UPSCALED VIDEOS", "The cutscenes upscaled 4x, from the videos folder, in place of the originals.",
     1, 2, {1, 0}, {"ON", "OFF"}, video_enable},
    {"enhaudio", "ENHANCED AUDIO", "Clearer, crisper sound, reverb for space, fuller bass and wider stereo. OFF: as the Xbox mixed it.",
     1, 2, {1, 0}, {"ON", "OFF"}, fx_enable},
    {"speakers", "SPEAKERS", "AUTO plays the game's 5.1 mix on 5.1 and 7.1 speakers. Takes effect at the next start.",
     0, 2, {0, 1}, {"AUTO", "STEREO"}, NULL},
    {"achsound", "ACHIEVEMENT SOUND", "The game's fanfare when an achievement pops up.", 1, 2, {1, 0}, {"ON", "OFF"},
     NULL}, /* read at each pop-up (audio.c) */
    {"texdump", "TEXTURE DUMP", "Saves every new texture to textures/dump, to make a texture pack from.",
     0, 2, {0, 1}, {"OFF", "ON"}, render_texdump},
    /* the WHEEL page's */
    {"wheel_range", "STEERING RANGE", "How much of the wheel's turn is full lock. AUTO: 30%, or 100% in Xbox mode. Lower turns the car sooner.",
     0, 8, {0, 20, 30, 40, 50, 65, 80, 100}, {"AUTO", "20%", "30%", "40%", "50%", "65%", "80%", "100%"}, wheel_set_range},
    {"wheel_dead", "DEAD ZONE", "How far the wheel turns before the car does, for a wheel with some play in the middle.",
     0, 7, {0, 1, 2, 3, 5, 8, 10}, {"NONE", "1%", "2%", "3%", "5%", "8%", "10%"}, wheel_set_dead},
    {"wheel_force", "FORCE FEEDBACK", "Experimental; not in Xbox mode. Pulls as the front tyres do. Start low, hands on it: some are very strong.",
     0, 6, {0, 10, 25, 50, 75, 100}, {"OFF", "10%", "25%", "50%", "75%", "100%"}, wheel_set_force},
    {"wheel_reverse", "REVERSE FORCES", "Turn this on if the wheel pulls into a corner instead of back to the middle.",
     0, 2, {0, 1}, {"OFF", "ON"}, wheel_set_reverse},
};
#define NWHEEL 4
#define NSETTINGS (int)(sizeof g_settings / sizeof g_settings[0] - NWHEEL)

static int setting_index(int i) { /* of the saved value; the first if it is none of them */
    const Setting *s = &g_settings[i];
    int v = cfg_saved(s->key, s->def);
    for (int k = 0; k < s->n; k++)
        if (s->values[k] == v) return k;
    return 0;
}

/* screens: 0 Recomp Settings, 1 driving keys, 2 menu keys, 3 quit, 4 achievements, 5 controller buttons, 6 mods,
 * 7 steering wheel, 8 its buttons; the rows of all of them in one list */
enum { R_SETTING, R_PAGE, R_KEY, R_QUIT, R_ACH, R_PAD, R_PADRESET, R_MOD, R_WHEEL, R_WHEELRESET, R_REPORT };
typedef struct {
    int screen, kind, i, menu;
} Row;
static Row g_rows[(SLOTS - 2) / 2];
static int g_nrows;
static void row(Row r) { /* a row past the ids there are is left out (said once): a player's 300 mods, say */
    if (g_nrows < (int)(sizeof g_rows / sizeof g_rows[0])) g_rows[g_nrows++] = r;
    else if (g_nrows++ == (int)(sizeof g_rows / sizeof g_rows[0]))
        fprintf(stderr, "[forza] Recomp Settings is full: the rows after %d are left out\n", g_nrows - 1);
}
static const char *const g_pages[9][2] = {
    {"", ""},
    {"DRIVING KEYS", "Keyboard keys for racing. The arrow keys also steer, accelerate and brake."},
    {"MENU KEYS", "Keyboard keys for the menus and the pause menu."},
    {"QUIT GAME", "Close the game and return to Windows."},
    {"ACHIEVEMENTS", "What this profile has earned, and how to earn the rest."},
    {"CONTROLLER BUTTONS", "A controller's buttons for racing. They stay yours in every controller layout."},
    {"MODS", "Players' mods: folders in the mods folder whose files take the place of the disc's."},
    {"STEERING WHEEL", "Set up your wheel and pedals here, once. This is new: tell us on GitHub how yours works."},
    {"WHEEL BUTTONS", "What the wheel's buttons do in a race, and below those, in the menus."}};
#define QUIT_ROW (NSETTINGS + 2) /* the main menu's QUIT GAME and its screen's title, listed on no screen (-1) */
#define ACH_ROW (NSETTINGS + 4)  /* the main menu's ACHIEVEMENTS, likewise */

static void build_rows(void) {
    if (g_nrows) return;
    for (int i = 0; i < NSETTINGS; i++) row((Row){0, R_SETTING, i, 0});
    row((Row){0, R_PAGE, 1, 0});
    row((Row){0, R_PAGE, 2, 0});
    row((Row){-1, R_PAGE, 3, 0});
    row((Row){3, R_QUIT, 0, 0});
    row((Row){-1, R_PAGE, 4, 0});
    for (int i = 0; i < achieve_count(); i++) row((Row){4, R_ACH, i, 0});
    for (int menu = 0; menu < 2; menu++)
        for (int k = 0; k < input_nbindings(menu); k++) row((Row){1 + menu, R_KEY, k, menu});
    row((Row){0, R_PAGE, 5, 0}); /* after MENU KEYS: screen 0's rows show in this list's order */
    row((Row){5, R_PADRESET, 0, 0});
    for (int a = 0; a < input_pad_actions(); a++) row((Row){5, R_PAD, a, 0});
    row((Row){0, R_PAGE, 7, 0});
    for (int i = 0; i < WC_BUTTON; i++) row((Row){7, R_WHEEL, i, 0});
    for (int i = 0; i < NWHEEL; i++) row((Row){7, R_SETTING, NSETTINGS + i, 0});
    row((Row){7, R_PAGE, 8, 0});
    row((Row){7, R_WHEELRESET, 0, 0});
    row((Row){7, R_REPORT, 1, 0});
    row((Row){0, R_REPORT, 0, 0});
    for (int i = WC_BUTTON; i < WHEEL_CONTROLS; i++) row((Row){8, R_WHEEL, i, 0});
    row((Row){-1, R_PAGE, 6, 0}); /* on the main menu, as ACHIEVEMENTS */
    for (int m = 0; m < (mods_count() ? mods_count() : 1); m++) row((Row){6, R_MOD, m, 0}); /* or none */
    if (g_nrows > (int)(sizeof g_rows / sizeof g_rows[0])) g_nrows = sizeof g_rows / sizeof g_rows[0];
}

static ULONGLONG g_reported; /* when a report was last opened */
static void my_text(uint32_t k, char *t, size_t n) {
    int r = (int)(k - 2) / 2;
    build_rows();
    if (k == 0) snprintf(t, n, "RECOMP SETTINGS");
    else if (k == 1) snprintf(t, n, "Settings of this PC version: display, keyboard keys and more.");
    else if (r >= g_nrows) t[0] = 0;
    else if (g_rows[r].kind == R_SETTING) {
        const Setting *s = &g_settings[g_rows[r].i];
        if (k % 2 == 0) snprintf(t, n, "%s: %s", s->label, s->names[setting_index(g_rows[r].i)]);
        else snprintf(t, n, "%s", s->desc);
    } else if (g_rows[r].kind == R_PAGE && g_rows[r].i == 4 && k % 2 == 0)
        snprintf(t, n, "ACHIEVEMENTS %d/%d", achieve_earned(), achieve_count()); /* "%d OF %d" wrapped on the menu */
    else if (g_rows[r].kind == R_PAGE) snprintf(t, n, "%s", g_pages[g_rows[r].i][k % 2]);
    else if (g_rows[r].kind == R_ACH) {
        if (k % 2) snprintf(t, n, "%s%s", achieve_has(g_rows[r].i) ? "Earned. " : "", achieve_desc(g_rows[r].i));
        else {
            snprintf(t, n, "%s", achieve_name(g_rows[r].i));
            for (char *q = t; *q; q++) *q = (char)toupper((unsigned char)*q);
        }
    }
    else if (g_rows[r].kind == R_QUIT) snprintf(t, n, k % 2 ? "Closes the game. Back returns to the main menu." : "YES, QUIT");
    else if (g_rows[r].kind == R_PADRESET)
        snprintf(t, n, k % 2 ? "THE GAME'S: as Options > Controller Options sets them, until you change one below. "
                                 "Select to go back to it."
                             : input_pad_is_custom() ? "LAYOUT: YOURS" : "LAYOUT: THE GAME'S");
    else if (g_rows[r].kind == R_MOD) {
        if (!mods_count())
            snprintf(t, n, k % 2 ? "Put each mod in its own folder in mods, beside the game folder, at the disc's paths."
                                 : "NO MODS FOUND");
        else if (k % 2) snprintf(t, n, "From mods\\%s. Turned on or off from the next start.", mods_name(g_rows[r].i));
        else {
            const char *name = mods_name(g_rows[r].i);
            int cut = strlen(name) > 19; /* a row holds 24 letters; its description has the name whole */
            snprintf(t, n, "%.*s%s: %s", cut ? 17 : 19, name, cut ? ".." : "", mods_on(g_rows[r].i) ? "ON" : "OFF");
            for (char *q = t; *q; q++) *q = (char)toupper((unsigned char)*q);
        }
    } else if (g_rows[r].kind == R_PAD) {
        if (k % 2) snprintf(t, n, "Select, then press its controller button (Start cancels). In races; menus keep theirs.");
        else input_pad_text(g_rows[r].i, t, n);
    } else if (g_rows[r].kind == R_WHEEL) wheel_text(g_rows[r].i, k % 2, input_wheel_waiting() == g_rows[r].i, t, n);
    else if (g_rows[r].kind == R_WHEELRESET)
        snprintf(t, n, k % 2 ? "Forgets the steering, pedals and buttons you set, and starts over with the wheel found."
                             : "RESET THE WHEEL");
    else if (g_rows[r].kind == R_REPORT && k % 2 == 0)
        snprintf(t, n, GetTickCount64() - g_reported < 5000 ? "SEE YOUR BROWSER" : g_rows[r].i ? "TELL US HOW IT WORKS" : "REPORT A PROBLEM");
    else if (g_rows[r].kind == R_REPORT)
        snprintf(t, n, "%s a GitHub issue in your browser, filled in. Nothing is sent until you submit it there.",
                 g_rows[r].i ? "Good or bad:" : "Opens");
    else if (k % 2 == 0) input_binding_text(g_rows[r].menu, g_rows[r].i, t, n);
    else snprintf(t, n, "Select, then press the new key.");
}

static uint32_t g_ui; /* the UI manager (hle_ForzaScreenSwitch) */

/* An options page's layout file (UIFullScreenMenu) sets its list's two row controls (not chosen, chosen): their text's box
 * {x, y, w, h} is at 0x130. 45 wider to the left, or rows over 20 letters wrap onto the next. Done as a row's text is
 * asked for: the game reads the file again after each choice, not only when the page opens. */
static void widen_rows(void) {
    uint32_t s = g_ui ? M32(g_ui + 4) : 0;
    for (int k = 0; k < 2 && s && M32(s) == 0x4AC7C4; k++) {
        uint32_t row = M32(s + 0x1C30 + 0x108 + 4 * k);
        if (row && MF32(row + 0x138) == 253) MF32(row + 0x130) -= 45, MF32(row + 0x138) = 298;
    }
}

/* Options > Soundtracks says to make soundtracks with the Xbox Dashboard: its first sentence stays (all eight languages
 * have two), then where they go here (music.c) */
static uint32_t music_help(uint32_t text) {
    static const char more[] = " Your own songs go in the music folder beside RedlineLauncher.exe.";
    static uint32_t buf;
    if (!buf) buf = guest_alloc(2 * 256, 16);
    int n = 0;
    do M16(buf + 2 * n) = M16(text + 2 * n);
    while (M16(text + 2 * n) && M16(text + 2 * n) != '.' && M16(text + 2 * n) != 0x3002 && ++n < 256 - (int)sizeof more);
    for (int i = 0; i < (int)sizeof more; i++) M16(buf + 2 * (n + 1 + i)) = (uint8_t)more[i];
    return buf;
}

void hle_ForzaStringLookup(X86Ctx *c) { /* StringTable::Lookup(id) (thiscall) -> wide string */
    enum { CHARS = 192 }; /* the longest text (a description) is about 120 */
    uint32_t id = ARG(0) & 0xFFFF;
    if (id == 0x204 && c->ecx == 0x5BB81C) { /* GameStrings */
        FORZA_ORIG_STRING_LOOKUP(c);
        c->eax = music_help(c->eax);
        return;
    }
    if (id < MY_ID || id >= MY_ID + SLOTS) {
        FORZA_ORIG_STRING_LOOKUP(c);
        return;
    }
    widen_rows();
    static uint32_t buf;
    if (!buf) buf = guest_alloc(SLOTS * CHARS * 2, 16);
    char t[CHARS];
    my_text(id - MY_ID, t, sizeof t);
    uint32_t p = buf + (id - MY_ID) * CHARS * 2;
    for (int i = 0; i == 0 || t[i - 1]; i++) M16(p + 2 * i) = (uint8_t)t[i];
    c->eax = p;
    c->esp += 8;
}

/* a LocString for id in guest scratch slot 0 or 1 (id 0: empty); the callees copy it */
static uint32_t locstr(int slot, uint32_t id) {
    static uint32_t buf;
    if (!buf) buf = guest_alloc(0x20, 16);
    uint32_t p = buf + 0x10 * slot;
    M32(p) = M32(p + 4) = 0;
    M32(p + 8) = id ? STRINGS : 0;
    M16(p + 0xC) = (uint16_t)id;
    return p;
}

static struct {
    uint32_t holder;
    int row;
} g_holders[1024]; /* the item each row was added as, newest last (a screen is built anew whenever it opens) */
static int g_nholders;

/* screen->AddItem(label id, label id + 1, icon, fn); returns the item's holder, the vector's last entry */
static uint32_t add_item(X86Ctx *c, uint32_t screen, uint32_t label, uint32_t icon, void (*fn)(X86Ctx *c)) {
    uint32_t a[5] = {locstr(0, label), locstr(1, label + 1), icon, hle_thunk(fn), 0};
    c->ecx = screen;
    guest_call(c, FORZA_ADDR_ADD_MENU_ITEM, 5, a);
    return M32(M32(screen + 0x2010) - 4);
}

static uint32_t make_screen(X86Ctx *c, int screen);

static int holder_row(uint32_t holder) {
    for (int k = g_nholders - 1; k >= 0 && k >= g_nholders - 1024; k--)
        if (g_holders[k % 1024].holder == holder) return g_holders[k % 1024].row;
    return -1;
}

static void row_chosen(X86Ctx *c) { /* a row's factory (cdecl, no arguments; ecx = its holder) */
    uint32_t s = 0;
    int r = holder_row(c->ecx);
    if (r >= 0 && g_rows[r].kind == R_SETTING) {
        const Setting *st = &g_settings[g_rows[r].i];
        int v = st->values[(setting_index(g_rows[r].i) + 1) % st->n];
        cfg_save(st->key, v);
        if (st->apply) st->apply(v);
    } else if (r >= 0 && g_rows[r].kind == R_KEY) input_capture(g_rows[r].menu, g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_PAD) input_pad_capture(g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_PADRESET) input_pad_reset();
    else if (r >= 0 && g_rows[r].kind == R_MOD) mods_toggle(g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_WHEEL) input_wheel_capture(g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_WHEELRESET) wheel_reset();
    else if (r >= 0 && g_rows[r].kind == R_REPORT) {
        if (GetTickCount64() - g_reported > 5000) g_reported = GetTickCount64(), report_problem(g_rows[r].i);
    }
    else if (r >= 0 && g_rows[r].kind == R_QUIT) wheel_off(), photo_finish(), ExitProcess(0); /* as closing the window does */
    else if (r >= 0 && g_rows[r].kind == R_PAGE) s = make_screen(c, g_rows[r].i); /* an achievement: nothing */
    c->eax = s;
    c->esp += 4;
}

/* 0x121110, a menu row's action (ecx; its holder at +0x1C): opens the holder as a page, which calls the factory. With no
 * page to show it counts as coming back, but the menu still plays its way out and in: 1.2 s without taking a press. So
 * our rows that open none do their job here, and the menu stays. Not YES, QUIT: the way out gives A the time to be
 * released, or the launcher behind the game would take it for its PLAY. */
extern GuestFn o_00121110;
void hle_ForzaRowChosen(X86Ctx *c) {
    uint32_t holder = M32(c->ecx + 0x1C);
    int r = holder && M32(holder + 0x28) == hle_thunk(row_chosen) ? holder_row(holder) : -1;
    if (r < 0 || g_rows[r].kind == R_PAGE || g_rows[r].kind == R_QUIT) {
        o_00121110(c);
        return;
    }
    guest_call(c, M32(M32(c->ecx)), 0, NULL); /* as the original starts */
    c->ecx = holder;
    row_chosen(c); /* returns to the caller */
}

/* a new screen of the Options class with the rows of `screen` */
static uint32_t make_screen(X86Ctx *c, int screen) {
    uint32_t size = 0x2160, s = guest_call(c, FORZA_ADDR_OPERATOR_NEW, 1, &size);
    if (!s) return 0;
    build_rows();
    uint32_t title = MY_ID;
    for (int r = 0; r < g_nrows; r++)
        if (g_rows[r].kind == R_PAGE && g_rows[r].i == screen) title = MY_ID + 2 + 2 * r;
    uint32_t a[6] = {0, locstr(0, title), FORZA_MENU_ICON_BUNDLE, FORZA_MENU_BACKGROUND,
                     locstr(1, 0), FORZA_MENU_CLASS_STRING};
    c->ecx = s;
    guest_call(c, 0x198960, 6, a);
    M32(s) = 0x4AC7C4, M32(s + 0x28) = 0x4AC74C, M32(s + 0xE0) = 0x4AC744, M32(s + 0xE4) = 0x4AC73C;
    M8(s + 0x2158) = 1; /* no hidden "Network Cockpit" row, which a left stick click adds to a page of six (0x15AB80) */
    for (int r = 0; r < g_nrows; r++)
        if (g_rows[r].screen == screen) {
            /* the HUD/UI icon (5); an achievement not yet earned an empty one (0: the set has no tick) */
            uint32_t icon = g_rows[r].kind == R_ACH && !achieve_has(g_rows[r].i) ? 0 : 5;
            uint32_t h = add_item(c, s, MY_ID + 2 + 2 * r, icon, row_chosen);
            g_holders[g_nholders % 1024].holder = h, g_holders[g_nholders % 1024].row = r, g_nholders++;
        }
    return s;
}

static void settings_screen(X86Ctx *c) { /* the main menu entry's factory */
    c->eax = make_screen(c, 0);
    c->esp += 4;
}

static void quit_screen(X86Ctx *c) {
    c->eax = make_screen(c, 3);
    c->esp += 4;
}

static void achievements_screen(X86Ctx *c) {
    c->eax = make_screen(c, 4);
    c->esp += 4;
}

static void mods_screen(X86Ctx *c) {
    c->eax = make_screen(c, 6);
    c->esp += 4;
}

void hle_ForzaMainMenu(X86Ctx *c) { /* MainMenu::MainMenu(arg) (thiscall), then our items after OPTIONS */
    FORZA_ORIG_MAIN_MENU(c);
    uint32_t screen = c->eax;
    build_rows();
    add_item(c, screen, MY_ID + 2 + 2 * ACH_ROW, 8 /* the OPTIONS icon of ico_Main.xpr */, achievements_screen);
    for (int r = 0; r < g_nrows; r++) /* MODS: its row's place depends on how many achievements and keys there are */
        if (g_rows[r].kind == R_PAGE && g_rows[r].i == 6) add_item(c, screen, MY_ID + 2 + 2 * r, 8, mods_screen);
    add_item(c, screen, MY_ID, 8, settings_screen);
    add_item(c, screen, MY_ID + 2 + 2 * QUIT_ROW, 8, quit_screen);
    c->eax = screen;
}

/* 0x98230, UIManager::Switch(old, new) (thiscall): the manager keeps the screen on top at +4. Remembered so the
 * keyboard can tell a menu (the pause menu too) from the race, whose screen is CGameWindow (vtable 0x4958E4), with
 * CCountDownWindow (0x4BCC04) over it at the start; the vtables' RTTI names them. */
void hle_ForzaScreenSwitch(X86Ctx *c) {
    g_ui = c->ecx;
    FORZA_ORIG_UI_SWITCH(c);
}

/* a vtable's class from MSVC RTTI: the complete object locator sits at vtable-4, its type descriptor at +12, whose
 * name (".?AVCGameWindow@@") is at +8 */
static void class_name(uint32_t vt, char *n, int size) {
    uint32_t col = vt > 0x10004 && vt < 0x800000 ? M32(vt - 4) : 0, td = col > 0x10000 && col < 0x800000 ? M32(col + 12) : 0;
    int k = 0;
    for (uint32_t s = td > 0x10000 && td < 0x800000 ? td + 12 : 0; s && k < size - 1 && M8(s) && M8(s) != '@'; s++)
        n[k++] = (char)M8(s);
    n[k] = 0;
}

static char g_screen[64]; /* the class of the screen on top */
const char *forza_screen(void) { return g_screen; }

int forza_racing(void) { /* the race, or its countdown, on top (any thread) */
    uint32_t top = g_ui ? M32(g_ui + 4) : 0, vt = top ? M32(top) : 0;
    return vt == FORZA_VTBL_GAME_WINDOW || vt == FORZA_VTBL_COUNTDOWN;
}

/* its replay (CReplayOverlay over the race). The control bar's top (+0x2A4, in 480 lines) slides up to 385 when shown
 * and rests at 481 */
int forza_replay(void) {
    uint32_t top = g_ui ? M32(g_ui + 4) : 0;
    return !top || M32(top) != 0x4BEF3C ? 0 : MF32(top + 0x2A4) >= 480 ? 1 : 2;
}

/* the race, its countdown, or its replay while the control bar is away (Photo Mode hides it wherever it is) */
int forza_race_view(void) { return forza_racing() || forza_replay() == 1 || (photo_on() && forza_replay()); }

/* the race, its countdown, or the pre-race screen over the track (CPreEventOverlay): pictures the game never keeps,
 * so a draw may go without a shader still compiling (render.c). Not replays, which may be photographed. */
int forza_throwaway_view(void) {
    uint32_t top = g_ui ? M32(g_ui + 4) : 0, vt = top ? M32(top) : 0;
    return vt == FORZA_VTBL_GAME_WINDOW || vt == FORZA_VTBL_COUNTDOWN || vt == FORZA_VTBL_PRE_EVENT;
}

int forza_menu_open(void) {
    static uint32_t last = 1;
    static int log = -1;
    if (log < 0) log = getenv("UILOG") != NULL;
    uint32_t top = g_ui ? M32(g_ui + 4) : 0, vt = top ? M32(top) : 0;
    achieve_poll();
    if (top != last) {
        class_name(vt, g_screen, sizeof g_screen);
        achieve_screen(g_screen);
        if (log) {
            uint32_t live, htop, hfree, largest;
            guest_heap_stats(&live, &htop, &hfree, &largest);
            fprintf(stderr, "[ui] top screen %08X %s (vtable %08X) at %llu ms; heap live %X top %X free %X largest %X\n",
                    top, g_screen, vt, (unsigned long long)GetTickCount64(), live, htop, hfree, largest);
        }
    }
    last = top;
    return vt != FORZA_VTBL_GAME_WINDOW && vt != FORZA_VTBL_COUNTDOWN;
}
