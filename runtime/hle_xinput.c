/* Controllers: the XDK input API (XPP) replaced by host gamepads (SDL3: Xbox, PlayStation, Switch and other pads)
 * plus the keyboard.
 *
 * Guest port n is the n-th host gamepad connected; the keyboard is merged into port 0, which therefore always reports
 * a controller. Only the gamepad type is ever connected (memory units and the rest report none), so the USB stack is
 * never needed. SDL runs on its own thread, which pumps its events and copies each pad's state for the guest's polls.
 *
 * The keyboard has two sets of bindings, rebindable in Recomp Settings (recomp.ini key_<name> = virtual-key code):
 * driving keys apply while the race is on screen, menu keys while any menu is (the pause menu too), so Escape can
 * pause a race and still mean Back in menus. A key held when the set changes counts again only once released.
 * Two keys are this port's own, whichever set applies: a screenshot (photo.c), and Photo Mode in a replay.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "photo.h"
#include "wheel.h"
#include "xbox.h"

#define ARG(i) M32(c->esp + 4 + 4 * (i))
static void ret(X86Ctx *c, uint32_t value, int n) {
    c->eax = value;
    c->esp += 4 + 4 * n;
}

#define HANDLE_BASE 0xC0DE0000u        /* XInputOpen handle = HANDLE_BASE | port */
#define ERROR_DEVICE_NOT_CONNECTED_ 1167

/* Xbox XINPUT_GAMEPAD: wButtons, bAnalogButtons[8] (A B X Y Black White LT RT), sThumbLX/LY/RX/RY */
enum { XB_UP = 1, XB_DOWN = 2, XB_LEFT = 4, XB_RIGHT = 8, XB_START = 0x10, XB_BACK = 0x20, XB_LTHUMB = 0x40,
       XB_RTHUMB = 0x80 };
enum { AN_A, AN_B, AN_X, AN_Y, AN_BLACK, AN_WHITE, AN_LT, AN_RT };
typedef struct {
    uint16_t buttons;
    uint8_t analog[8];
    int16_t thumb[4];
} Pad;

/* ---------------- host gamepads (SDL thread) ---------------- */

static SRWLOCK g_lock = SRWLOCK_INIT;
static int g_rumble = -1, g_trigger_enabled = -1, g_trigger_strength = -1;
static struct {
    SDL_Gamepad *pad;
    SDL_JoystickID id;
    Pad state;
    uint16_t rumble[2]; /* left (low frequency), right motor, as the guest last set them */
    uint16_t trig_rumble[2]; /* slip intensity: brake and acceleration channels */
} g_slot[4];
static volatile LONG g_last_device = DEV_KEYBOARD;
static volatile ULONGLONG g_pad_used; /* GetTickCount64 of the last press or stick push on a pad */
static volatile ULONGLONG g_wheel_used; /* the same when it was a wheel's button */

/* The Deck's own controller (28DE:1205: in Desktop Mode, or started outside Steam), or on a Deck (Steam sets
 * SteamDeck=1 for what it starts there, 0 on other PCs) Steam Input's virtual pad (28DE:11FF), which reports itself
 * as an Xbox one */
static int device_of(SDL_Gamepad *p) {
    const char *sd = getenv("SteamDeck");
    int deck = sd && !strcmp(sd, "1");
    Uint16 vid = SDL_GetGamepadVendor(p), pid = SDL_GetGamepadProduct(p);
    if (vid == 0x28DE && (pid == 0x1205 || (deck && pid == 0x11FF))) return DEV_DECK;
    switch (SDL_GetGamepadType(p)) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return DEV_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_XBOX360: case SDL_GAMEPAD_TYPE_XBOXONE: return deck ? DEV_DECK : DEV_XBOX;
    default: return DEV_OTHER;
    }
}

static void read_gamepad(SDL_Gamepad *g, Pad *p) {
    static const struct { SDL_GamepadButton b; uint16_t xb; } dig[] = {
        {SDL_GAMEPAD_BUTTON_DPAD_UP, XB_UP},       {SDL_GAMEPAD_BUTTON_DPAD_DOWN, XB_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, XB_LEFT},   {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, XB_RIGHT},
        {SDL_GAMEPAD_BUTTON_START, XB_START},      {SDL_GAMEPAD_BUTTON_BACK, XB_BACK},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, XB_LTHUMB}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, XB_RTHUMB}};
    /* by position, so Cross is A on a PlayStation pad; the Xbox's Black and White are the shoulder buttons */
    static const struct { SDL_GamepadButton b; int an; } ana[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, AN_A}, {SDL_GAMEPAD_BUTTON_EAST, AN_B}, {SDL_GAMEPAD_BUTTON_WEST, AN_X},
        {SDL_GAMEPAD_BUTTON_NORTH, AN_Y}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, AN_BLACK},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, AN_WHITE}};
    memset(p, 0, sizeof *p);
    for (int i = 0; i < 8; i++)
        if (SDL_GetGamepadButton(g, dig[i].b)) p->buttons |= dig[i].xb;
    for (int i = 0; i < 6; i++)
        if (SDL_GetGamepadButton(g, ana[i].b)) p->analog[ana[i].an] = 255;
    p->analog[AN_LT] = (uint8_t)(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) * 255 / 32767);
    p->analog[AN_RT] = (uint8_t)(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) * 255 / 32767);
    int16_t ly = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY), ry = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY);
    p->thumb[0] = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
    p->thumb[1] = ly == -32768 ? 32767 : -ly; /* SDL's y grows downwards, the Xbox's upwards */
    p->thumb[2] = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX);
    p->thumb[3] = ry == -32768 ? 32767 : -ry;
}

/* keys and pads are the game's only while its window is in front (a test script needs no focus) */
static int our_window_focused(void) {
    static int test = -1;
    if (test < 0) test = getenv("TESTKEYS") != NULL;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return test || pid == GetCurrentProcessId();
}

static void poll_wheel(int front);

static DWORD WINAPI sdl_thread(void *ready) {
    thread_name("input");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); /* the window belongs to another thread */
    wheel_start();
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "[input] SDL_Init failed: %s; keyboard only\n", SDL_GetError());
        SetEvent(ready);
        return 0;
    }
    SetEvent(ready);
    uint16_t sent[4][2] = {0};
    uint16_t trig_sent[4][2] = {0};
    ULONGLONG resend[4] = {0};
    ULONGLONG trig_resend[4] = {0};
    for (;;) {
        SDL_Event e;
        for (int wait = 4; SDL_WaitEventTimeout(&e, wait); wait = 0) {
            wheel_heed_off();
            AcquireSRWLockExclusive(&g_lock);
            if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                /* shortcut: a wheel and the first pad are both player 1, so split screen takes a second pad; let the pad
                 * be player 2 when someone asks for it */
                int i = wheel_takes(e.gdevice.which) ? 4 : 0;
                while (i < 4 && g_slot[i].pad) i++;
                if (i < 4 && (g_slot[i].pad = SDL_OpenGamepad(e.gdevice.which))) {
                    g_slot[i].id = e.gdevice.which;
                    fprintf(stderr, "[input] port %d: %s (%04X:%04X)\n", i, SDL_GetGamepadName(g_slot[i].pad),
                            SDL_GetGamepadVendor(g_slot[i].pad), SDL_GetGamepadProduct(g_slot[i].pad));
                    if (device_of(g_slot[i].pad) == DEV_DECK) /* built in: its prompts from the start */
                        InterlockedExchange(&g_last_device, DEV_DECK);
                }
            } else if (e.type == SDL_EVENT_JOYSTICK_ADDED && !SDL_IsGamepad(e.jdevice.which) && !wheel_takes(e.jdevice.which)) {
                /* a wheel SDL does not know, perhaps: for a report */
                fprintf(stderr, "[input] also: %s (%04X:%04X), neither a controller nor a known wheel\n", SDL_GetJoystickNameForID(e.jdevice.which),
                        SDL_GetJoystickVendorForID(e.jdevice.which), SDL_GetJoystickProductForID(e.jdevice.which));
            } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
                for (int i = 0; i < 4; i++)
                    if (g_slot[i].pad && g_slot[i].id == e.gdevice.which) {
                        SDL_CloseGamepad(g_slot[i].pad);
                        memset(&g_slot[i], 0, sizeof g_slot[i]);
                        fprintf(stderr, "[input] port %d: disconnected\n", i);
                    }
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
                       (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (e.gaxis.value > 16000 || e.gaxis.value < -16000))) {
                SDL_Gamepad *g = SDL_GetGamepadFromID(e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? e.gbutton.which : e.gaxis.which);
                if (g && our_window_focused()) {
                    InterlockedExchange(&g_last_device, device_of(g)), g_pad_used = GetTickCount64();
                    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) forza_skip_splash();
                    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.button == SDL_GAMEPAD_BUTTON_MISC1 &&
                        device_of(g) != DEV_PLAYSTATION)
                        photo_take(); /* Share, on the Xbox pads that have it (a DualSense's is its microphone) */
                }
            }
            ReleaseSRWLockExclusive(&g_lock);
        }
        wheel_heed_off();
        ULONGLONG now = GetTickCount64();
        int front = our_window_focused();
        poll_wheel(front);
        AcquireSRWLockExclusive(&g_lock);
        for (int i = 0; i < 4; i++) {
            /* Wheel callbacks stop when a race ends. Clear the last request here too,
             * so the SDL thread cannot keep resending it while a menu is open. */
            if (!forza_racing()) g_slot[i].trig_rumble[0] = g_slot[i].trig_rumble[1] = 0;
            if (!g_slot[i].pad) continue;
            read_gamepad(g_slot[i].pad, &g_slot[i].state);
            int held = g_slot[i].state.buttons != 0;
            for (int b = 0; b < 8; b++) held |= g_slot[i].state.analog[b] > 30;
            if (held) g_pad_used = now; /* as a press: keys Steam's desktop layout sends for it stay the pad's */
            static const uint16_t still[2];
            /* Xbox rumble lasts until changed, SDL's for a duration. None behind the crash box: it is a window of ours too */
            const uint16_t *r = front && !g_teller ? g_slot[i].rumble : still;
            if (r[0] != sent[i][0] || r[1] != sent[i][1] || ((r[0] || r[1]) && now >= resend[i])) {
                SDL_RumbleGamepad(g_slot[i].pad, r[0], r[1], 1000);
                sent[i][0] = r[0], sent[i][1] = r[1], resend[i] = now + 500;
            }
            /* Pedals select the kind of slip; they do not set rumble strength. */
            if (g_rumble < 0) g_rumble = cfg_get("RUMBLE", "rumble", 100);
            if (g_trigger_enabled < 0) g_trigger_enabled = cfg_get("TRIGGERRUMBLE", "triggerrumble", 1) != 0;
            if (g_trigger_strength < 0) g_trigger_strength = cfg_get("TRIGGERSTRENGTH", "triggerstrength", 75);
            uint32_t lt = g_slot[i].state.analog[AN_LT], rt = g_slot[i].state.analog[AN_RT];
            uint32_t left_value = (uint32_t)g_slot[i].trig_rumble[0] * (uint32_t)g_rumble * (uint32_t)g_trigger_strength / 10000u;
            uint32_t right_value = (uint32_t)g_slot[i].trig_rumble[1] * (uint32_t)g_rumble * (uint32_t)g_trigger_strength / 10000u;
            uint16_t left = g_trigger_enabled && lt >= 8 ? (uint16_t)(left_value > 65535u ? 65535u : left_value) : 0;
            uint16_t right = g_trigger_enabled && rt >= 8 ? (uint16_t)(right_value > 65535u ? 65535u : right_value) : 0;
            if (left != trig_sent[i][0] || right != trig_sent[i][1] || ((left || right) && now >= trig_resend[i])) {
                bool ok = SDL_RumbleGamepadTriggers(g_slot[i].pad, left, right, 1000);
                if (getenv("TRIGGERTRACE"))
                    fprintf(stderr, "[trigger] port %d pedals brake=%u accel=%u send left=%u right=%u result=%d error=%s\n",
                            i, lt, rt, left, right, ok, ok ? "" : SDL_GetError());
                trig_sent[i][0] = left, trig_sent[i][1] = right, trig_resend[i] = now + 500;
            }
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
}

static void input_start(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending;
    if (InitOnceBeginInitialize(&once, 0, &pending, NULL) && pending) {
        HANDLE ready = CreateEventA(NULL, TRUE, FALSE, NULL);
        CreateThread(NULL, 0, sdl_thread, ready, 0, NULL);
        WaitForSingleObject(ready, 3000); /* the pads present at start, before the game first asks */
        Sleep(50);
        InitOnceComplete(&once, 0, NULL);
    }
}

/* ports with a controller: 0 always (keyboard), others while that many pads are connected */
static uint32_t connected_ports(void) {
    input_start();
    uint32_t mask = getenv("TESTPAD2") ? 3 : 1; /* testing: TESTPAD2=1 adds port 1, held by test keys + 4096 */
    AcquireSRWLockShared(&g_lock);
    for (int i = 1; i < 4; i++)
        if (g_slot[i].pad) mask |= 1u << i;
    ReleaseSRWLockShared(&g_lock);
    return mask;
}

/* ---------------- keyboard ---------------- */

enum { IN_LX_NEG, IN_LX_POS, IN_RX_NEG, IN_RX_POS, IN_LT, IN_RT, IN_A, IN_B, IN_X, IN_Y, IN_BLACK, IN_WHITE,
       IN_START, IN_BACKBTN, IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT, IN_RY_NEG, IN_RY_POS,
       IN_PHOTO, IN_SHOT /* from here on ours: the game never sees them */ };
typedef struct {
    const char *key, *label;
    int menu, in, def, alt; /* alt: a second key that is not rebindable (arrows beside WASD and the like) */
} Binding;
static const Binding g_bind[] = {
    {"key_accelerate", "ACCELERATE", 0, IN_RT, 'W', VK_UP},
    {"key_brake", "BRAKE", 0, IN_LT, 'S', VK_DOWN},
    {"key_steer_left", "STEER LEFT", 0, IN_LX_NEG, 'A', VK_LEFT},
    {"key_steer_right", "STEER RIGHT", 0, IN_LX_POS, 'D', VK_RIGHT},
    {"key_ebrake", "E-BRAKE", 0, IN_A, VK_SPACE, 0},
    {"key_gear_up", "GEAR UP", 0, IN_B, 'E', 0},
    {"key_gear_down", "GEAR DOWN", 0, IN_X, 'Q', 0},
    {"key_look_back", "LOOK BACK", 0, IN_Y, 'C', 0},
    {"key_look_left", "LOOK LEFT", 0, IN_RX_NEG, 'Z', 0},
    {"key_look_right", "LOOK RIGHT", 0, IN_RX_POS, 'X', 0},
    {"key_camera", "CAMERA", 0, IN_BLACK, 'V', 0},
    {"key_hud", "HUD", 0, IN_WHITE, 'H', 0},
    {"key_pause", "PAUSE", 0, IN_START, VK_ESCAPE, 0},
    {"key_select", "SELECT", 1, IN_A, VK_RETURN, VK_SPACE},
    {"key_back", "BACK", 1, IN_B, VK_ESCAPE, 0},
    {"key_menu_up", "UP", 1, IN_UP, VK_UP, 'W'},
    {"key_menu_down", "DOWN", 1, IN_DOWN, VK_DOWN, 'S'},
    {"key_menu_left", "LEFT", 1, IN_LEFT, VK_LEFT, 'A'},
    {"key_menu_right", "RIGHT", 1, IN_RIGHT, VK_RIGHT, 'D'},
    {"key_menu_x", "X BUTTON", 1, IN_X, 'X', 0},
    {"key_menu_y", "Y BUTTON", 1, IN_Y, 'Y', 0},
    {"key_menu_black", "BLACK BUTTON", 1, IN_BLACK, 'E', 0},
    {"key_menu_white", "WHITE BUTTON", 1, IN_WHITE, 'Q', 0},
    {"key_menu_lt", "LEFT TRIGGER", 1, IN_LT, VK_PRIOR, 0},
    {"key_menu_rt", "RIGHT TRIGGER", 1, IN_RT, VK_NEXT, 0},
    {"key_menu_start", "START BUTTON", 1, IN_START, VK_TAB, 0},
    {"key_menu_backbutton", "BACK BUTTON", 1, IN_BACKBTN, VK_BACK, 0},
    {"key_photo", "PHOTO MODE", 0, IN_PHOTO, 'P', 0}, /* shown with the driving keys */
    {"key_screenshot", "SCREENSHOT", 0, IN_SHOT, VK_F9, 0},
};
#define NBIND (int)(sizeof g_bind / sizeof g_bind[0])

/* The driving keys press what the game's controller layout (Options > Controller Options) has for their action, so
 * E-BRAKE, GEAR UP and the rest do that in every layout; g_bind's are the Default Layout's. The World game keeps a
 * record per controller at FORZA_CONTROLLER_LAYOUT - 4 + 12 * n {?, layout, vibration}; the keyboard is controller 1.
 * Its 7 layouts, as their
 * diagrams show them: Default, Shift on Triggers, Accel on Thumbstick, Shift on Thumbstick, Shift on A/B Buttons,
 * MadCatz Wheel, Speedster Wheel. */
#define LAYOUT FORZA_CONTROLLER_LAYOUT /* per-controller layout field */
static const uint8_t g_layout_bind[] = {0, 1, 4, 5, 6, 8, 9}; /* accelerate, brake, e-brake, gear up, gear down,
                                                                 * look left, look right */
static const uint8_t g_layout[7][7] = {
    {IN_RT, IN_LT, IN_A, IN_B, IN_X, IN_RX_NEG, IN_RX_POS},
    {IN_A, IN_X, IN_B, IN_RT, IN_LT, IN_RX_NEG, IN_RX_POS},
    {IN_RT, IN_LT, IN_A, IN_B, IN_X, IN_RX_NEG, IN_RX_POS},
    {IN_RT, IN_LT, IN_A, IN_RY_POS, IN_RY_NEG, IN_X, IN_B},
    {IN_RT, IN_LT, IN_X, IN_A, IN_B, IN_RX_NEG, IN_RX_POS},
    {IN_RT, IN_LT, IN_B, IN_X, IN_A, IN_RX_NEG, IN_RX_POS},
    {IN_RT, IN_LT, IN_B, IN_A, IN_X, IN_RX_NEG, IN_RX_POS},
};
static int driving_in(uint32_t port, int i) { /* g_bind[i]'s action in controller port + 1's layout */
    uint32_t layout = M32(LAYOUT + 12 * port);
    for (int k = 0; k < (int)sizeof g_layout_bind && layout < 7; k++)
        if (g_layout_bind[k] == i) return g_layout[layout][k];
    return g_bind[i].in;
}

static int g_key[NBIND]; /* as saved */
static volatile LONG g_capture = -1; /* binding waiting for its new key */
static ULONGLONG g_capture_until;    /* when the wait gives up */
static volatile LONG g_rebinds;      /* times a binding changed, for the key prompts (icons.c) */
static uint8_t g_stale[256];         /* held across a change of set or a capture: ignored until released */

static void load_keys(void) {
    static int loaded;
    if (loaded) return;
    loaded = 1;
    int test = getenv("TESTKEYS") != NULL; /* test scripts press the default keys, whatever the player bound */
    for (int i = 0; i < NBIND; i++) g_key[i] = (test ? g_bind[i].def : cfg_saved(g_bind[i].key, g_bind[i].def)) & 0xFF;
    /* our own two came in 0.4.0: a key the player had given another job keeps to that, and ours has none until they choose
     * one. Photo Mode's works in replays only, where the menu keys apply: a driving key on P does not clash */
    for (int i = 0; i < NBIND && !test; i++)
        for (int k = 0; k < NBIND && g_bind[i].in >= IN_PHOTO && cfg_saved(g_bind[i].key, -1) < 0; k++)
            if (k != i && g_key[k] == g_key[i] && (g_bind[i].in == IN_SHOT || g_bind[k].menu)) g_key[i] = 0;
}

int input_nbindings(int menu) {
    int n = 0;
    for (int i = 0; i < NBIND; i++) n += g_bind[i].menu == menu;
    return n;
}

static int binding(int menu, int k) { /* the k-th binding of a set */
    for (int i = 0; i < NBIND; i++)
        if (g_bind[i].menu == menu && k-- == 0) return i;
    return -1;
}

static void key_name(int vk, char *t, size_t n) {
    UINT sc = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
    int ext = vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_INSERT || vk == VK_DELETE ||
              vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_RCONTROL || vk == VK_RMENU;
    if (!vk || !GetKeyNameTextA((LONG)(sc << 16 | (ext ? 1 << 24 : 0)), t, (int)n)) snprintf(t, n, vk ? "KEY %d" : "NONE", vk);
    for (char *p = t; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p -= 32;
}

/* "ACCELERATE: W", or the prompt while it waits for a key */
void input_binding_text(int menu, int k, char *t, size_t n) {
    int i = binding(menu, k);
    char name[32];
    load_keys();
    if (i < 0) {
        t[0] = 0;
        return;
    }
    if (g_capture == i) snprintf(name, sizeof name, "PRESS KEY");
    else key_name(g_key[i], name, sizeof name);
    snprintf(t, n, "%s: %s", g_bind[i].label, name);
}

void input_capture(int menu, int k) {
    load_keys();
    g_capture_until = GetTickCount64() + 5000;
    InterlockedExchange(&g_capture, binding(menu, k));
}

int input_last_device(void) { return g_last_device; }
static int g_prompts = -1; /* BUTTON PROMPTS: 0 follow the device last used, else that DEV_* + 1 */
void input_set_prompts(int v) {
    g_prompts = v;
    InterlockedIncrement(&g_rebinds);
}
int input_icon_state(void) {
    if (g_prompts < 0) g_prompts = cfg_saved("prompts", 0);
    return (g_prompts > 0 && g_prompts <= DEV_DECK + 1 ? g_prompts - 1 : g_last_device) | g_rebinds << 4;
}

/* a prompt's key cap: the name of the menu key standing in for a button (BTN_*), three characters at most, since
 * the glyph is a square the size of a letter */
void icons_key_name(int button, wchar_t *t, int n) {
    static const int in[BTN_COUNT] = {[BTN_A] = IN_A, [BTN_B] = IN_B, [BTN_X] = IN_X, [BTN_Y] = IN_Y, [BTN_LT] = IN_LT,
                                      [BTN_RT] = IN_RT, [BTN_BLACK] = IN_BLACK, [BTN_WHITE] = IN_WHITE,
                                      [BTN_START] = IN_START, [BTN_BACK] = IN_BACKBTN, [BTN_LEFT] = IN_LEFT,
                                      [BTN_DOWN] = IN_DOWN, [BTN_RIGHT] = IN_RIGHT, [BTN_UP] = IN_UP};
    int vk = 0;
    load_keys();
    for (int i = 0; i < NBIND && button >= 0 && button < BTN_COUNT; i++)
        if (g_bind[i].menu && g_bind[i].in == in[button]) vk = g_key[i];
    static const struct { int vk; const wchar_t *name; } short_names[] = {
        {VK_RETURN, L"\x21B5"}, {VK_ESCAPE, L"ESC"}, {VK_SPACE, L"SPC"}, {VK_BACK, L"\x232B"}, {VK_TAB, L"TAB"},
        {VK_UP, L"\x2191"}, {VK_DOWN, L"\x2193"}, {VK_LEFT, L"\x2190"}, {VK_RIGHT, L"\x2192"}, {VK_PRIOR, L"PG\x2191"},
        {VK_NEXT, L"PG\x2193"}, {VK_LSHIFT, L"\x21E7"}, {VK_RSHIFT, L"\x21E7"}, {VK_LCONTROL, L"CTL"},
        {VK_RCONTROL, L"CTL"}, {VK_LMENU, L"ALT"}, {VK_RMENU, L"ALT"}, {VK_DELETE, L"DEL"}, {VK_INSERT, L"INS"},
        {VK_HOME, L"HOM"}, {VK_END, L"END"}, {0, L"?"}};
    for (int i = 0; i < (int)(sizeof short_names / sizeof short_names[0]); i++)
        if (short_names[i].vk == vk) {
            wcsncpy(t, short_names[i].name, n - 1), t[n - 1] = 0;
            return;
        }
    char name[32];
    key_name(vk, name, sizeof name);
    MultiByteToWideChar(CP_ACP, 0, name, -1, t, n);
    if (wcslen(t) > 3) t[3] = 0;
}

/* an input at strength v (0-255: an analog button's pressure, a stick's tilt) */
static void put(Pad *p, int in, int v) {
    static const int an[] = {[IN_LT] = AN_LT, [IN_RT] = AN_RT, [IN_A] = AN_A, [IN_B] = AN_B, [IN_X] = AN_X,
                             [IN_Y] = AN_Y, [IN_BLACK] = AN_BLACK, [IN_WHITE] = AN_WHITE};
    static const uint16_t dig[] = {[IN_START] = XB_START, [IN_BACKBTN] = XB_BACK, [IN_UP] = XB_UP, [IN_DOWN] = XB_DOWN,
                                   [IN_LEFT] = XB_LEFT, [IN_RIGHT] = XB_RIGHT};
    int16_t neg = (int16_t)(-32768 * v / 255), pos = (int16_t)(32767 * v / 255);
    if (v <= 0) return;
    switch (in) {
    case IN_LX_NEG: p->thumb[0] = neg; break;
    case IN_LX_POS: p->thumb[0] = pos; break;
    case IN_RX_NEG: p->thumb[2] = neg; break;
    case IN_RX_POS: p->thumb[2] = pos; break;
    case IN_RY_NEG: p->thumb[3] = neg; break;
    case IN_RY_POS: p->thumb[3] = pos; break;
    case IN_START: case IN_BACKBTN: case IN_UP: case IN_DOWN: case IN_LEFT: case IN_RIGHT:
        if (v >= 128) p->buttons |= dig[in];
        break;
    default:
        if (v > p->analog[an[in]]) p->analog[an[in]] = (uint8_t)v;
    }
}
static void press(Pad *p, int in) { put(p, in, 255); }

/* INPUTLOG=1: the test keys and the menu/driving switches as they change */
static int ktrace_input(void) {
    static int log = -1;
    if (log < 0) log = getenv("INPUTLOG") != NULL;
    return log;
}

/* TESTKEYS=<file>: test scripts hold keys by listing their virtual-key codes in the file, one a line, and the real
 * keyboard is ignored; the game needs no focus then, so a script leaves the desktop to whoever is using it */
static int g_test2[256]; /* TESTPAD2: keys a script holds for port 1 (vk + 4096 in the file) */
static int g_testpad0;   /* a pad's buttons a script holds on port 0: 8193 RB, 8194 LB, 8195 R3, 8196 L3, 8197 A,
                          * 8198 B, 8199 X, 8200 Y, 8201 RT, 8202 LT, 8203 Start,
                          * 8204-8207 d-pad up, down, left, right; 8208-8211 left stick up, down, left, right,
                          * 8212-8215 the right one; the mouse (MOUSE LOOK): 8216 its middle button, 8217-8220 moving
                          * left, right, up, down, 16 counts at each reading */
static int test_keys(int down[256]) {
    static const char *path;
    static int init, last[256];
    if (!init) path = getenv("TESTKEYS"), init = 1;
    if (!path) return 0;
    /* shared for delete, so a script can replace the file while it is open here; one that will not open keeps the
     * keys as they were, or a held key would read as released and pressed again */
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        char text[1024];
        DWORD got = 0;
        ReadFile(h, text, sizeof text - 1, &got, NULL);
        CloseHandle(h);
        text[got] = 0;
        int now[256] = {0}, vk, used;
        memset(g_test2, 0, sizeof g_test2);
        int pad0 = 0;
        for (const char *t = text; sscanf(t, "%d%n", &vk, &used) == 1; t += used)
            if (vk > 0 && vk < 256) now[vk] = 1;
            else if (vk > 4096 && vk < 4096 + 256) g_test2[vk - 4096] = 1;
            else if (vk > 8192 && vk <= 8215) pad0 |= 1 << (vk - 8193);
            else if (vk == 8216) look_front();
            else if (vk > 8216 && vk <= 8220) look_moved(((vk == 8218) - (vk == 8217)) * 16, ((vk == 8220) - (vk == 8219)) * 16);
        g_testpad0 = pad0;
        if (memcmp(now, last, sizeof now) && ktrace_input()) {
            fprintf(stderr, "[input] test keys:");
            for (int k = 0; k < 256; k++)
                if (now[k]) fprintf(stderr, " %d", k);
            fprintf(stderr, "\n");
        }
        memcpy(last, now, sizeof now);
    }
    memcpy(down, last, sizeof last);
    return 1;
}

static volatile LONG g_pad_capture, g_pad_serial; /* CONTROLLER BUTTONS, below */

static int g_down[256]; /* the keys held now, for Photo Mode */
static int g_photo_key; /* its key was pressed */
static int g_menu;      /* the menu keys apply, not the driving ones */

/* the keyboard's part of port 0 */
static void read_keyboard(Pad *p) {
    static int last_menu = -1, last_capture = -1;
    static LONG last_pad;
    load_keys();
    int *down = g_down, test = test_keys(down);
    int menu = g_menu = forza_menu_open(); /* first: it also follows the screens (achievements) */
    if (!menu || GetTickCount64() > g_capture_until) InterlockedExchange(&g_capture, -1);
    int capture = g_capture, pad = g_pad_serial;
    if (!our_window_focused()) {
        last_menu = menu ? -1 : 0; /* on return, keys held wait for their release in a menu, not in a race */
        memset(g_down, 0, sizeof g_down);
        return;
    }
    for (int vk = 8; vk < 256; vk++) {
        if (!test) down[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (!down[vk]) g_stale[vk] = 0;
    }
    /* keys held now belonged to the other set or the capture, or chose the row that waits for a controller's button */
    if (menu != last_menu || capture != last_capture || pad != last_pad)
        for (int vk = 8; vk < 256; vk++) g_stale[vk] |= down[vk];
    /* with these it is a chord of Windows' or an overlay's (Alt+Tab, Shift+Tab, Win+X), seen here before the window
     * loses the focus: Tab is Start in the menus, and resumed a paused race (#39). Shift flies faster in Photo Mode */
    int chord = down[VK_MENU] || down[VK_LWIN] || down[VK_RWIN];
    if (menu && (chord || down[VK_CONTROL] || (down[VK_SHIFT] && !photo_on())))
        for (int vk = 8; vk < 256; vk++)
            if ((vk < VK_SHIFT || vk > VK_MENU) && vk != VK_LWIN && vk != VK_RWIN && (vk < VK_LSHIFT || vk > VK_RMENU))
                g_stale[vk] |= down[vk];
    if (menu != last_menu && ktrace_input()) fprintf(stderr, "[input] %s keys\n", menu ? "menu" : "driving");
    last_menu = menu, last_capture = capture, last_pad = pad;
    for (int i = 0; i < NBIND; i++) {
        static uint8_t held[NBIND];
        int k = g_key[i], now = k && down[k];
        if (g_bind[i].in < IN_PHOTO) continue;
        if (now && !held[i] && capture < 0 && !g_stale[k] && !(chord && (k < VK_LSHIFT || k > VK_RMENU))) /* not Alt+F9 */
            if (g_bind[i].in == IN_SHOT) photo_take();
            else g_photo_key = 1;
        held[i] = (uint8_t)now;
    }
    if (capture >= 0) {
        for (int vk = 8; vk < 256; vk++) /* the plain keys only: Shift/Ctrl/Alt report as their left/right halves */
            if (down[vk] && !g_stale[vk] && vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU && vk != VK_LWIN &&
                vk != VK_RWIN) {
                g_key[capture] = vk;
                cfg_save(g_bind[capture].key, vk);
                InterlockedIncrement(&g_rebinds);
                InterlockedExchange(&g_capture, -1);
                break;
            }
        return;
    }
    for (int i = 0; i < NBIND; i++) {
        if (g_bind[i].menu != menu || g_bind[i].in >= IN_PHOTO) continue;
        int k = g_key[i], a = g_bind[i].alt;
        if ((k && down[k] && !g_stale[k]) || (a && down[a] && !g_stale[a])) {
            InterlockedExchange(&g_pad_capture, -1); /* the keyboard gives up a wait for a controller button */
            press(p, menu ? g_bind[i].in : driving_in(0, i));
            if (GetTickCount64() - g_pad_used > 500) /* not a key Steam's desktop layout sends for a pad's button */
                InterlockedExchange(&g_last_device, DEV_KEYBOARD);
        }
    }
}

/* SHIFT ON SHOULDERS, in a race: RB and LB (the Xbox's Black and White) press what the controller's layout has for gear
 * up and down; the camera and HUD they were move to the right and left stick clicks */
static int g_shoulders = -1;
void input_set_shoulders(int on) { g_shoulders = on; }
static void shoulder_shift(uint32_t port, Pad *p) {
    int up = p->analog[AN_BLACK], down = p->analog[AN_WHITE];
    p->analog[AN_BLACK] = p->buttons & XB_RTHUMB ? 255 : 0, p->analog[AN_WHITE] = p->buttons & XB_LTHUMB ? 255 : 0;
    p->buttons &= ~(XB_RTHUMB | XB_LTHUMB);
    if (up) press(p, driving_in(port, 5));   /* g_bind: gear up */
    if (down) press(p, driving_in(port, 6)); /* gear down */
}

static int shoulders_on(void) {
    if (g_shoulders < 0 && (g_shoulders = cfg_get("SHOULDERS", "shoulders", 0)))
        fprintf(stderr, "[input] shift on shoulders\n");
    return g_shoulders;
}

/* CONTROLLER BUTTONS (Recomp Settings): a controller's buttons for the racing actions. Until one is changed, buttons
 * reach the game by position, and its Controller Options layout (and SHIFT ON SHOULDERS) decide what they do. Once
 * one is (recomp.ini pad_custom = 1 and pad_<action> = a source below, -1 none, all saved together), in a race each
 * action's button presses what that controller's layout has for the action, so the choice holds in every layout. The
 * face buttons, shoulders, triggers and stick clicks then do only what they are bound to; the d-pad, Back and the
 * right stick's axes keep their own job unless bound. Menus always get the buttons by position. */
enum { S_A, S_B, S_X, S_Y, S_RB, S_LB, S_RT, S_LT, S_R3, S_L3, S_RS_UP, S_RS_DOWN, S_RS_LEFT, S_RS_RIGHT, S_UP, S_DOWN,
       S_LEFT, S_RIGHT, S_BACK, NSRC, S_START = 31 /* cancels a capture; never bound */ };
static const char *const g_src_xbox[NSRC] = {"A", "B", "X", "Y", "RB", "LB", "RT", "LT", "RS CLICK", "LS CLICK", "RS UP",
                                             "RS DOWN", "RS LEFT", "RS RIGHT", "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT",
                                             "D-PAD RIGHT", "BACK"};
static const char *const g_src_ps[S_L3 + 1] = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "R1", "L1", "R2", "L2", "R3", "L3"};
static const char *const g_src_deck[NSRC] = {"A", "B", "X", "Y", "R1", "L1", "R2", "L2", "R3", "L3", "RS UP", "RS DOWN",
                                             "RS LEFT", "RS RIGHT", "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT",
                                             "D-PAD RIGHT", "VIEW"};
static const int g_src_an[S_R3] = {AN_A, AN_B, AN_X, AN_Y, AN_BLACK, AN_WHITE, AN_RT, AN_LT};
static const uint16_t g_src_bit[NSRC] = {[S_R3] = XB_RTHUMB, [S_L3] = XB_LTHUMB, [S_UP] = XB_UP, [S_DOWN] = XB_DOWN,
                                         [S_LEFT] = XB_LEFT, [S_RIGHT] = XB_RIGHT, [S_BACK] = XB_BACK};
static const uint8_t g_act[] = {0, 1, 4, 5, 6, 7, 8, 9, 10, 11}; /* g_bind's driving actions a button can do */
#define NACT (int)sizeof g_act
static int g_pad[NACT];                  /* each action's source, as saved */
static int g_pad_custom = -1;            /* the bindings above apply (else the game's layout) */
static volatile LONG g_pad_capture = -1; /* the action waiting for its button */
static volatile LONG g_pad_serial;       /* captures begun */
static ULONGLONG g_pad_until;            /* when the wait gives up */
static uint32_t g_pad_mute[4];           /* sources held when a capture began or ended, or the window came back to a
                                          * menu: unseen until released */

static int src_value(const Pad *p, int s) { /* 0-255 */
    int t;
    switch (s) {
    case S_RS_UP: t = p->thumb[3]; break;
    case S_RS_DOWN: t = -p->thumb[3]; break;
    case S_RS_LEFT: t = -p->thumb[2]; break;
    case S_RS_RIGHT: t = p->thumb[2]; break;
    case S_START: return p->buttons & XB_START ? 255 : 0;
    default: return s < S_R3 ? p->analog[g_src_an[s]] : p->buttons & g_src_bit[s] ? 255 : 0;
    }
    return t <= 0 ? 0 : t >= 32767 ? 255 : t * 255 / 32767;
}

static void src_clear(Pad *p, int s) {
    if (s < S_R3) p->analog[g_src_an[s]] = 0;
    else if (s == S_RS_UP || s == S_RS_DOWN) p->thumb[3] = 0;
    else if (s == S_RS_LEFT || s == S_RS_RIGHT) p->thumb[2] = 0;
    else if (s == S_START) p->buttons &= ~XB_START;
    else p->buttons &= ~g_src_bit[s];
}

static uint32_t src_held(const Pad *p) {
    uint32_t m = src_value(p, S_START) ? 1u << S_START : 0;
    for (int s = 0; s < NSRC; s++)
        if (src_value(p, s) > 160) m |= 1u << s;
    return m;
}

static const char *pad_key(int a) { /* "pad_" and the keyboard binding's name: pad_gear_up */
    static char k[NACT][40];
    snprintf(k[a], sizeof k[a], "pad_%s", g_bind[g_act[a]].key + 4);
    return k[a];
}

static int pad_custom(void) {
    if (g_pad_custom < 0) {
        for (int a = 0; a < NACT; a++) {
            g_pad[a] = cfg_saved(pad_key(a), -1);
            if (g_pad[a] >= NSRC) g_pad[a] = -1;
        }
        g_pad_custom = cfg_saved("pad_custom", 0) == 1;
    }
    return g_pad_custom;
}

/* the button controller 1's layout (with SHIFT ON SHOULDERS) has action a on: what the page shows until one changes */
static int layout_source(int a) {
    int i = g_act[a];
    if (shoulders_on() && (i == 5 || i == 6 || i == 10 || i == 11))
        return i == 5 ? S_RB : i == 6 ? S_LB : i == 10 ? S_R3 : S_L3;
    switch (driving_in(0, i)) {
    case IN_A: return S_A;
    case IN_B: return S_B;
    case IN_X: return S_X;
    case IN_Y: return S_Y;
    case IN_BLACK: return S_RB;
    case IN_WHITE: return S_LB;
    case IN_RT: return S_RT;
    case IN_LT: return S_LT;
    case IN_RX_NEG: return S_RS_LEFT;
    case IN_RX_POS: return S_RS_RIGHT;
    case IN_RY_POS: return S_RS_UP;
    case IN_RY_NEG: return S_RS_DOWN;
    }
    return -1;
}

int input_pad_actions(void) { return NACT; }
int input_pad_is_custom(void) { return pad_custom(); }

/* "GEAR UP: RB", by the names of the pad last used, or the prompt while it waits */
void input_pad_text(int a, char *t, size_t n) {
    if (a < 0 || a >= NACT) {
        t[0] = 0;
        return;
    }
    int s = pad_custom() ? g_pad[a] : layout_source(a);
    const char *name = g_pad_capture == a                         ? "?"
                       : s < 0                                     ? "NONE"
                       : g_last_device == DEV_PLAYSTATION && s <= S_L3 ? g_src_ps[s]
                       : g_last_device == DEV_DECK                 ? g_src_deck[s]
                                                                      : g_src_xbox[s];
    snprintf(t, n, "%s: %s", g_bind[g_act[a]].label, name);
}

void input_pad_capture(int a) {
    pad_custom();
    g_pad_until = GetTickCount64() + 5000;
    InterlockedIncrement(&g_pad_serial);
    InterlockedExchange(&g_pad_capture, a);
}

void input_pad_reset(void) {
    pad_custom();
    cfg_save("pad_custom", 0), g_pad_custom = 0;
}

/* a new press on a controller or a wheel ends a wait for a key: B leaves the page. Not with a key held: it can be the same
 * press, whose key from Steam's desktop layout was seen first and chose the row */
static void capture_drop(void) {
    for (int vk = 8; vk < 256; vk++)
        if (g_down[vk]) return;
    InterlockedExchange(&g_capture, -1);
}

/* while a capture waits, a press on any controller (not held when it began) becomes the action's button; the game
 * sees nothing of the controllers meanwhile. Start, or 5 s, gives up. */
static void pad_capture(uint32_t port, Pad *p) {
    static LONG seen[4];
    static uint32_t was[4];
    uint32_t held = src_held(p);
    if (held & ~was[port]) capture_drop();
    was[port] = held;
    g_pad_mute[port] &= held;
    int a = g_pad_capture;
    if (a < 0) return;
    if (seen[port] != g_pad_serial) seen[port] = g_pad_serial, g_pad_mute[port] |= held;
    uint32_t fresh = held & ~g_pad_mute[port];
    if (fresh >> S_START & 1 || GetTickCount64() > g_pad_until) InterlockedExchange(&g_pad_capture, -1);
    else if (fresh && a < NACT) { /* else a wheel's control is waited for */
        int s = 0;
        while (!(fresh >> s & 1)) s++;
        if (!pad_custom())
            for (int k = 0; k < NACT; k++) g_pad[k] = layout_source(k); /* from what was in use */
        for (int k = 0; k < NACT; k++)
            if (g_pad[k] == s) g_pad[k] = -1; /* a button does one thing: the action it had loses it */
        g_pad[a] = s;
        for (int k = 0; k < NACT; k++) cfg_save(pad_key(k), g_pad[k]);
        cfg_save("pad_custom", 1), g_pad_custom = 1;
        fprintf(stderr, "[input] %s on %s\n", g_bind[g_act[a]].label, g_src_xbox[s]);
        InterlockedExchange(&g_pad_capture, -1);
    }
    g_pad_mute[port] |= held;
    memset(p, 0, sizeof *p);
}

/* in a race with the player's buttons: each action from its button, through the controller's layout */
static void pad_actions(uint32_t port, Pad *p) {
    Pad raw = *p;
    uint32_t bound = 0;
    for (int a = 0; a < NACT; a++)
        if (g_pad[a] >= 0) bound |= 1u << g_pad[a];
    for (int s = 0; s < NSRC; s++)
        if (s <= S_L3 || bound >> s & 1) src_clear(p, s);
    for (int a = 0; a < NACT; a++)
        if (g_pad[a] >= 0) put(p, driving_in(port, g_act[a]), src_value(&raw, g_pad[a]));
}

/* ---------------- steering wheels (wheel.c) ---------------- */

/* a wheel's button does what a key does, the driving ones in the layout too: g_bind's, by WDO_ */
static const uint8_t g_wheel_bind[WHEEL_BUTTONS] = {5, 6, 4, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 25};
const char *input_wheel_key(int b) { return g_bind[g_wheel_bind[b]].key + 4; }
const char *input_wheel_label(int b) { return g_bind[g_wheel_bind[b]].label; }

/* a wheel's control waits as a controller's button does (g_pad_capture), after those: NACT + control */
int input_wheel_waiting(void) { return g_pad_capture - NACT; }
void input_wheel_capture(int control) {
    input_pad_capture(NACT + control);
    if (control < WC_BUTTON) g_pad_until += 10000; /* a pedal, down and up */
}

static void poll_wheel(int front) { /* the input thread */
    static LONG seen;
    LONG a = g_pad_capture, serial = g_pad_serial; /* chosen anew, even the same one: one tick without, to begin afresh */
    AcquireSRWLockShared(&g_lock);
    uint16_t rumble[2] = {g_slot[0].rumble[0], g_slot[0].rumble[1]};
    ReleaseSRWLockShared(&g_lock);
    /* the time limit is a controller button's too: with no controller there, pad_capture never runs */
    if ((wheel_tick(front, rumble, serial != seen ? -1 : a - NACT) || GetTickCount64() > g_pad_until) && a >= 0)
        InterlockedCompareExchange(&g_pad_capture, -1, a);
    seen = serial;
}

/* its part of port 0. What was held as the menu came or went, or while a control waited, counts once released */
static void read_wheel(Pad *p) {
    static uint32_t stale, was;
    static int last_menu, waited;
    uint32_t down = wheel_buttons();
    if (down & ~was) capture_drop();
    was = down;
    int waits = g_pad_capture >= 0;
    stale &= down;
    if (g_menu != last_menu || waits || waited) stale |= down;
    last_menu = g_menu, waited = waits;
    for (int b = 0; b < WHEEL_BUTTONS; b++) {
        int i = g_wheel_bind[b];
        if (!((down & ~stale) >> b & 1) || g_bind[i].menu != g_menu) continue;
        press(p, g_menu ? g_bind[i].in : driving_in(0, i));
        InterlockedExchange(&g_last_device, DEV_XBOX), g_wheel_used = g_pad_used = GetTickCount64();
    }
}

/* ---------------- Photo Mode (photo.c) ---------------- */

static volatile LONG g_photo_help = 1; /* its keys are listed on screen */

static float stick(int16_t v) { /* gentle near the middle: a camera is placed by hand's breadths */
    float x = v / 32767.0f, a = (x < 0 ? -x : x) - 0.15f;
    return a <= 0 ? 0 : (x < 0 ? -1 : 1) * (a / 0.85f) * (a / 0.85f);
}

/* In a replay, its key and the right stick's click open and close it. While it is on, it has every key and button and
 * the game sees none: any would bring the replay's bar up. p: what the game would get; pad: the controller's part */
static void photo_input(Pad *p, const Pad *pad) {
    enum { OPEN = 1, LEAVE = 2, TAKE = 4, HELP = 8 };
    static int was;
    int k[256], key = g_photo_key;
    g_photo_key = 0;
    if (!forza_replay()) {
        photo_stop(), was = ~0; /* a button held as a replay starts is no press */
        return;
    }
    for (int vk = 0; vk < 256; vk++) k[vk] = g_down[vk] && !g_stale[vk];
    int now = (pad->buttons & XB_RTHUMB ? OPEN : 0) | (pad->analog[AN_B] || k[VK_ESCAPE] ? LEAVE : 0) |
              (pad->analog[AN_A] || k[VK_SPACE] || k[VK_RETURN] ? TAKE : 0) | (pad->analog[AN_Y] || k['H'] ? HELP : 0);
    int fresh = now & ~was;
    was = now;
    if (key || fresh & OPEN || (fresh & LEAVE && photo_on())) {
        photo_toggle();
        g_photo_help = 1; /* hidden last time, it still says how to leave */
        g_pad_mute[0] |= src_held(pad); /* held on: not the game's until pressed again */
        for (int vk = 8; vk < 256; vk++) g_stale[vk] |= g_down[vk];
    }
    p->buttons &= ~XB_RTHUMB;
    if (!photo_on()) return;
    if (fresh & TAKE) photo_take();
    if (fresh & HELP) g_photo_help ^= 1;
#define KEYS(a, b) (float)(!!k[a] - !!k[b])
    float fast = g_down[VK_SHIFT] ? 1 : 0.25f;
    PhotoMove m = {KEYS('W', 'S') * fast + stick(pad->thumb[1]), KEYS('D', 'A') * fast + stick(pad->thumb[0]),
                   KEYS('E', 'Q') * fast + (pad->analog[AN_RT] - pad->analog[AN_LT]) / 510.0f,
                   KEYS(VK_RIGHT, VK_LEFT) * 0.6f + stick(pad->thumb[2]), KEYS(VK_UP, VK_DOWN) * 0.6f + stick(pad->thumb[3]),
                   KEYS('X', 'Z') + (float)(!!(pad->buttons & XB_RIGHT) - !!(pad->buttons & XB_LEFT)),
                   KEYS('R', 'F') + (pad->analog[AN_BLACK] - pad->analog[AN_WHITE]) / 255.0f, k['C'] || pad->analog[AN_X]};
#undef KEYS
    photo_move(&m);
    memset(p, 0, sizeof *p);
}

void input_photo_text(int k, char *t, size_t n) { /* the render thread */
    int dev = input_icon_state() & 15, ps = dev == DEV_PLAYSTATION;
    char key[32] = "";
    t[0] = 0;
    if (!photo_on() ? k || forza_replay() != 2 : !g_photo_help) return;
    if (g_wheel_used && g_wheel_used == g_pad_used) dev = DEV_KEYBOARD, ps = 0; /* a wheel cannot fly the camera */
    load_keys();
    if (g_key[NBIND - 2]) key_name(g_key[NBIND - 2], key, sizeof key);
    if (!photo_on() && dev == DEV_KEYBOARD && !*key)
        snprintf(t, n, "Photo Mode: choose its key in Recomp Settings > Driving Keys");
    else if (!photo_on()) snprintf(t, n, "Photo Mode: %s", dev == DEV_KEYBOARD ? key : ps || dev == DEV_DECK ? "press R3" : "press the right stick");
    else if (dev == DEV_KEYBOARD)
        k ? snprintf(t, n, "W A S D: fly (Shift: faster)   Q E: down, up   Arrows: look   R F: zoom   Z X: tilt   C: level")
          : snprintf(t, n, "Space: take the picture   H: hide this   %s%sEsc: leave", key, *key ? " or " : "");
    else if (k)
        snprintf(t, n, "Left stick: fly   %s: down, up   Right stick: look   %s: zoom   D-pad left, right: tilt   %s: level",
                 ps ? "L2 R2" : "LT RT", ps ? "R1 L1" : "RB LB", ps ? "Square" : "X");
    else snprintf(t, n, "%s: take the picture   %s: hide this   %s: leave", ps ? "Cross" : "A", ps ? "Triangle" : "Y", ps ? "Circle" : "B");
}

static void read_pad(uint32_t port, Pad *p) {
    AcquireSRWLockShared(&g_lock);
    int pad = g_slot[port].pad != NULL;
    if (pad) *p = g_slot[port].state;
    else memset(p, 0, sizeof *p);
    ReleaseSRWLockShared(&g_lock);
    static int testing = -1;
    if (testing < 0) testing = getenv("TESTKEYS") != NULL;
    if (port == 0 && testing) { /* testing: a pad's buttons held by a script (TESTKEYS), over a real one's or none */
        static const int an[] = {AN_BLACK, AN_WHITE, -1, -1, AN_A, AN_B, AN_X, AN_Y, AN_RT, AN_LT};
        for (int b = 0; b < 10; b++)
            if (g_testpad0 >> b & 1 && an[b] >= 0) p->analog[an[b]] = 255;
        p->buttons |= (g_testpad0 & 4 ? XB_RTHUMB : 0) | (g_testpad0 & 8 ? XB_LTHUMB : 0) |
                      (g_testpad0 & 1024 ? XB_START : 0) | (g_testpad0 >> 11 & 15); /* XB_UP..XB_RIGHT */
        for (int b = 0; b < 8; b++) /* sticks, each y before its x: thumb[] has x first */
            if (g_testpad0 >> (15 + b) & 1) p->thumb[(b / 4 * 2) + (b % 4 < 2)] = b == 0 || b == 3 || b == 4 || b == 7 ? 32767 : -32767;
        pad = 1;
    }
    if (pad && !our_window_focused()) { /* the window in front has the pads (#39) */
        memset(p, 0, sizeof *p);
        g_pad_mute[port] = ~0u;
    } else if (pad) {
        pad_capture(port, p);
        if (forza_racing()) g_pad_mute[port] = 0; /* a race takes what is held at once */
        for (int s = 0; s < 32; s++)
            if ((s < NSRC || s == S_START) && g_pad_mute[port] >> s & 1) src_clear(p, s);
        if (forza_racing()) {
            if (pad_custom()) pad_actions(port, p);
            else if (shoulders_on()) shoulder_shift(port, p);
        }
    }
    if (port == 0) {
        Pad raw = *p;
        read_keyboard(p);
        read_wheel(p);
        photo_input(p, &raw);
    } else if (photo_on()) memset(p, 0, sizeof *p);
    if (port == 1 && !g_slot[1].pad && getenv("TESTPAD2")) { /* a script's second player: Enter/Space A, Esc B, arrows,
                                                                 * Tab Start, W/S triggers, A/D steer */
        const int *k = g_test2;
        p->analog[AN_A] = k[13] || k[32] ? 255 : 0, p->analog[AN_B] = k[27] ? 255 : 0;
        p->analog[AN_RT] = k['W'] ? 255 : 0, p->analog[AN_LT] = k['S'] ? 255 : 0;
        p->buttons = (k[38] ? XB_UP : 0) | (k[40] ? XB_DOWN : 0) | (k[37] ? XB_LEFT : 0) | (k[39] ? XB_RIGHT : 0) |
                     (k[9] ? XB_START : 0);
        p->thumb[0] = k['A'] ? -32767 : k['D'] ? 32767 : 0;
    }
}

/* ---------------- XPP replacements ---------------- */

static uint32_t g_reported; /* gamepad ports last reported through XGetDevices / XGetDeviceChanges */
static uint32_t g_packet[4];
static Pad g_last[4];

/* XInitDevices(dwPreallocTypeCount, PreallocTypes) */
void hle_XInitDevices(X86Ctx *c) {
    input_start();
    ret(c, 0, 2);
}

/* XGetDevices(DeviceType): bitmask of ports with that device */
void hle_XGetDevices(X86Ctx *c) {
    if (ktrace_input()) fprintf(stderr, "[xinput] XGetDevices type=%08X expected=%08X\n", ARG(0), FORZA_DEVICE_TYPE_GAMEPAD);
    uint32_t mask = ARG(0) == FORZA_DEVICE_TYPE_GAMEPAD ? (g_reported = connected_ports()) : 0;
    ret(c, mask, 1);
}

/* XGetDeviceChanges(DeviceType, pdwInsertions, pdwRemovals): TRUE when something changed since last asked */
void hle_XGetDeviceChanges(X86Ctx *c) {
    uint32_t ins = 0, rem = 0;
    if (ARG(0) == FORZA_DEVICE_TYPE_GAMEPAD) {
        uint32_t now = connected_ports();
        ins = now & ~g_reported, rem = g_reported & ~now;
        g_reported = now;
    }
    M32(ARG(1)) = ins, M32(ARG(2)) = rem;
    ret(c, (ins | rem) != 0, 3);
}

/* XInputOpen(DeviceType, dwPort, dwSlot, pPollingParameters) */
void hle_XInputOpen(X86Ctx *c) {
    uint32_t port = ARG(1);
    int ok = ARG(0) == FORZA_DEVICE_TYPE_GAMEPAD && port < 4 && (connected_ports() >> port & 1);
    if (ktrace() || ktrace_input()) fprintf(stderr, "[xinput] XInputOpen type=%08X port %u -> %s\n", ARG(0), port, ok ? "ok" : "none");
    ret(c, ok ? HANDLE_BASE | port : 0, 4);
}

void hle_XInputClose(X86Ctx *c) { ret(c, 0, 1); }

static int port_of(uint32_t h) { return (h & ~3u) == HANDLE_BASE ? (int)(h & 3) : -1; }

/* XInputGetCapabilities(hDevice, pCapabilities): SubType, Reserved, In.Gamepad (every input), Out.Rumble */
void hle_XInputGetCapabilities(X86Ctx *c) {
    int port = port_of(ARG(0));
    uint32_t p = ARG(1);
    if (port < 0) {
        ret(c, ERROR_DEVICE_NOT_CONNECTED_, 2);
        return;
    }
    memset(g_mem + p, 0, 26);
    M8(p) = 1; /* XINPUT_DEVSUBTYPE_GC_GAMEPAD */
    memset(g_mem + p + 4, 0xFF, 18);
    M16(p + 22) = M16(p + 24) = 0xFFFF;
    ret(c, ERROR_SUCCESS, 2);
}

/* XInputGetState(hDevice, pState): dwPacketNumber, XINPUT_GAMEPAD */
void hle_XInputGetState(X86Ctx *c) {
    int port = port_of(ARG(0));
    uint32_t s = ARG(1);
    if (port < 0 || !(connected_ports() >> port & 1)) {
        ret(c, ERROR_DEVICE_NOT_CONNECTED_, 2);
        return;
    }
    Pad p;
    read_pad(port, &p);
    if (memcmp(&p, &g_last[port], sizeof p)) {
        if (ktrace_input())
            fprintf(stderr, "[input] port %d packet %u: buttons %04X A %u B %u X %u Y %u black %u white %u LT %u RT %u "
                    "RS %d,%d\n", port, g_packet[port] + 1, p.buttons, p.analog[AN_A], p.analog[AN_B], p.analog[AN_X],
                    p.analog[AN_Y], p.analog[AN_BLACK], p.analog[AN_WHITE], p.analog[AN_LT], p.analog[AN_RT], p.thumb[2],
                    p.thumb[3]);
        g_last[port] = p, g_packet[port]++;
    }
    M32(s) = g_packet[port];
    M16(s + 4) = p.buttons;
    memcpy(g_mem + s + 6, p.analog, 8);
    memcpy(g_mem + s + 14, p.thumb, 8);
    ret(c, ERROR_SUCCESS, 2);
}

void input_set_rumble(int percent) { g_rumble = percent; }

void input_set_trigger_rumble(int port, uint16_t brake_slip, uint16_t accel_slip) {
    if (port < 0 || port >= 4) return;
    AcquireSRWLockExclusive(&g_lock);
    g_slot[port].trig_rumble[0] = brake_slip;
    g_slot[port].trig_rumble[1] = accel_slip;
    ReleaseSRWLockExclusive(&g_lock);
}
static uint8_t racing_action_value(const Pad *p, int in) {
    switch (in) {
    case IN_LT: return p->analog[AN_LT];
    case IN_RT: return p->analog[AN_RT];
    case IN_A: return p->analog[AN_A];
    case IN_B: return p->analog[AN_B];
    case IN_X: return p->analog[AN_X];
    case IN_Y: return p->analog[AN_Y];
    case IN_BLACK: return p->analog[AN_BLACK];
    case IN_WHITE: return p->analog[AN_WHITE];
    default: return 0;
    }
}

void input_racing_actions(uint8_t *brake, uint8_t *accel, uint8_t *ebrake) {
    const Pad *p = &g_last[0]; /* state after controller layout, custom bindings and keyboard */
    if (brake) *brake = racing_action_value(p, driving_in(0, 1));
    if (accel) *accel = racing_action_value(p, driving_in(0, 0));
    if (ebrake) *ebrake = racing_action_value(p, driving_in(0, 4));
}

/* XInputSetState(hDevice, pFeedback): XINPUT_FEEDBACK_HEADER (dwStatus, hEvent, 58 reserved) then Rumble.
 * Handed to the SDL thread and completed at once; ERROR_IO_PENDING is what a queued request returns. */
void hle_XInputSetState(X86Ctx *c) {
    int port = port_of(ARG(0));
    uint32_t f = ARG(1);
    if (port < 0) {
        ret(c, ERROR_DEVICE_NOT_CONNECTED_, 2);
        return;
    }
    if (g_rumble < 0) g_rumble = cfg_get("RUMBLE", "rumble", 100);
    uint16_t lo = (uint16_t)(M16(f + 0x42) * g_rumble / 100), hi = (uint16_t)(M16(f + 0x44) * g_rumble / 100);
    AcquireSRWLockExclusive(&g_lock);
    if (ktrace_input() && (lo != g_slot[port].rumble[0] || hi != g_slot[port].rumble[1]))
        fprintf(stderr, "[input] port %d rumble %u %u (the game's %u %u)\n", port, lo, hi, M16(f + 0x42), M16(f + 0x44));
    g_slot[port].rumble[0] = lo, g_slot[port].rumble[1] = hi;
    ReleaseSRWLockExclusive(&g_lock);
    M32(f) = ERROR_SUCCESS;
    if (M32(f + 4)) M32(M32(f + 4) + 4) = 1; /* signal hEvent (handle = KEVENT) */
    ret(c, ERROR_IO_PENDING, 2);
}
