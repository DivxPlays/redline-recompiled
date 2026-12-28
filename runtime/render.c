/* Host renderer (Direct3D 11) for the NV2A interpreter.
 *
 * Every NV2A colour surface (by guest address) has a host render target RENDER_SCALE times its native size; that
 * scale is the resolution enhancement. A texture whose address is a render target samples the host target
 * directly (render-to-texture never round-trips through guest memory). Shaders are generated as HLSL
 * (shaders.c) only for GPU state not seen before, compiled at runtime and cached by source hash. All calls happen with the guest lock held, so the
 * immediate context is never used from two threads at once.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <stdio.h>
#include <share.h>
#include <stdlib.h>
#include <tlhelp32.h>
#include <intrin.h>

#include "pgraph.h"
#include "icons.h"
#include "photo.h"
#include "texpack.h"
#include "video.h"
#include "version.h"
#include "wheel.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static int g_scale = DEF_RENDERSCALE; /* RENDER SCALE (recomp.ini renderscale, RENDERSCALE), read at startup */
#define RENDER_SCALE g_scale          /* host pixels per NV2A pixel in each direction */
#define MAX_TARGETS 64
#define MAX_SHADERS 4096
#define TEX_SETS 1024 /* the decoded-texture cache: a texture's address picks a set of TEX_WAYS slots */
#define TEX_WAYS 8
#define MAX_TEXTURES (TEX_SETS * TEX_WAYS)
static uint32_t g_compiles_made, g_tex_uploads, g_targets_made; /* totals, for the hitch lines (present) */
static int64_t g_tex_ticks;                                     /* QPC time decoding and uploading textures */
#define MAX_STATES 256

static HWND g_hwnd;
static ID3D11Device *g_dev;
static ID3D11DeviceContext1 *g_ctx;
static IDXGISwapChain1 *g_swap;
static IDXGIAdapter3 *g_card; /* the one g_dev is on */
static int g_wide;                       /* the picture is 16:9 (widescreen or an HD mode), else 4:3 */
static float g_widen = 1;                /* ULTRAWIDE: the picture is this much wider than 16:9 (1: off) */
static int g_texwait_ms = 100;           /* resolve(): a frame's wait for replacements (TEXWAIT=<ms>, testing) */
static int g_win_w = 1280, g_win_h = 960; /* first client size, on a screen at 100%: as saved, else 960 lines at the picture's aspect */

static void fail(const char *what, HRESULT hr) {
    HRESULT gone = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK; /* then nothing works any more, whatever failed */
    if (gone != S_OK)
        fprintf(stderr, "the graphics driver stopped or restarted while the game was running: start the game again (%08lX)\n",
                (unsigned long)gone);
    else fprintf(stderr, "render: %s failed (%08lX)\n", what, (unsigned long)hr);
    fatal_exit(7);
}

void render_memory(uint64_t *used, uint64_t *budget) { /* this program's, and what Windows lets it have */
    DXGI_QUERY_VIDEO_MEMORY_INFO m = {0};
    if (g_card) IDXGIAdapter3_QueryVideoMemoryInfo(g_card, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &m);
    *used = m.CurrentUsage, *budget = m.Budget;
}

static uint64_t fnv(const void *p, size_t n, uint64_t h) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}
#define FNV0 0xCBF29CE484222325ull

/* ---------------- window and device ---------------- */

static int g_full; /* the window's thread keeps it */
#define FRAMES (WS_OVERLAPPEDWINDOW | WS_POPUP)

/* borderless fullscreen on the window's monitor, or back to the window as it was (on the window's thread) */
static void set_fullscreen(HWND h, int on) {
    static WINDOWPLACEMENT was = {sizeof was};
    LONG style = GetWindowLongA(h, GWL_STYLE) & ~FRAMES;
    if (on && !g_full) {
        MONITORINFO mi = {sizeof mi};
        GetWindowPlacement(h, &was);
        GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
        g_full = 1;
        SetWindowLongA(h, GWL_STYLE, style | WS_POPUP);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else if (!on && g_full) {
        SetWindowLongA(h, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(h, &was);
        SetWindowPos(h, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_full = 0; /* last: the placement is right as it is, whatever WM_DPICHANGED says on the way back to its screen */
    }
}

void render_fullscreen(int on) { PostMessageA(g_hwnd, WM_APP, on, 0); }
float render_widen(void) { return g_widen; }

#define CURSOR_TIMER_ID 1
#define CURSOR_HIDE_MS 3000

/* what the mouse is for: 0 its cursor, 1 nothing (a race, a replay or Photo Mode), 2 looking around (MOUSE LOOK in a
 * race). The box that says why the game stopped needs the cursor */
static int mouse_use(void) { return g_teller ? 0 : forza_racing() ? 1 + look_on() : forza_replay() != 0; }

/* MOUSE LOOK holds the mouse: its moves come as they are (WM_INPUT), and it stays in the picture, or a click would land
 * beside the window and leave the race. front: the window is the one in use */
static int g_held, g_dragged; /* the window is being moved or sized: Windows does it by the mouse's place */
static void hold_mouse(HWND h, int front) {
    int hold = front && !g_dragged && mouse_use() == 2;
    if (hold) {
        RECT r;
        GetClientRect(h, &r), MapWindowPoints(h, NULL, (POINT *)&r, 2), ClipCursor(&r);
    } else if (g_held) ClipCursor(NULL);
    if (hold == g_held) return;
    RAWINPUTDEVICE mouse = {1, 2, hold ? 0 : RIDEV_REMOVE, hold ? h : NULL};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof mouse)) fprintf(stderr, "[input] no raw mouse (error %lu)\n", GetLastError());
    g_held = hold;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    static int cursor_hidden = 0;
    static LPARAM cursor_last_pos = -1;
    if (msg == WM_CREATE) SetTimer(h, CURSOR_TIMER_ID, CURSOR_HIDE_MS, NULL);
    if (msg == WM_MOUSEMOVE && lp != cursor_last_pos) {
        cursor_last_pos = lp;
        if (cursor_hidden) {
            cursor_hidden = 0;
            SetCursor(LoadCursor(NULL, IDC_ARROW));
        }
        SetTimer(h, CURSOR_TIMER_ID, CURSOR_HIDE_MS, NULL);
    }
    if (msg == WM_TIMER && wp == CURSOR_TIMER_ID) {
        KillTimer(h, CURSOR_TIMER_ID);
        cursor_hidden = 1;
        POINT pt;
        if (GetCursorPos(&pt) && SendMessageA(h, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)) == HTCLIENT)
            SetCursor(NULL);
        return 0;
    }
    if (msg == WM_CLOSE) wheel_off(), photo_finish(), ExitProcess(0);
    if (msg == WM_APP) set_fullscreen(h, (int)wp);
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && GetForegroundWindow() == h) {
        /* over the picture: hold it; or let it go, should WM_APP + 1 have missed a race that was on for one frame */
        if (g_held != (mouse_use() == 2)) hold_mouse(h, 1);
        if (cursor_hidden) { SetCursor(NULL); return TRUE; }
        if (mouse_use()) return SetCursor(NULL), TRUE;
    }
    if (msg == WM_INPUT) {
        static LONG at; /* any program can let the mouse go (the clip is the whole desktop's), so it is held again at each
                         * tick of the clock in which it moves: a fast mouse reports 8000 times a second */
        if (at != GetMessageTime()) at = GetMessageTime(), hold_mouse(h, GetForegroundWindow() == h);
        RAWINPUT in;
        UINT n = sizeof in;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &in, &n, sizeof in.header) != (UINT)-1 && in.header.dwType == RIM_TYPEMOUSE) {
            /* shortcut: nothing from a mouse that sends places instead of moves (Remote Desktop, a pen), until one asks */
            if (!(in.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) look_moved(in.data.mouse.lLastX, in.data.mouse.lLastY);
            if (in.data.mouse.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_DOWN) look_front();
        }
    }
    /* clicked on: the frame may be what the player wants (WM_SETCURSOR holds the mouse once it is over the picture) */
    if (msg == WM_ACTIVATE && LOWORD(wp) != WA_CLICKACTIVE) hold_mouse(h, LOWORD(wp) == WA_ACTIVE);
    if (msg == WM_ENTERSIZEMOVE) g_dragged = 1, hold_mouse(h, 0);
    if (msg == WM_EXITSIZEMOVE) g_dragged = 0;
    if (msg == WM_APP + 1) hold_mouse(h, GetForegroundWindow() == h);
    if ((msg == WM_SIZE || msg == WM_MOVE) && g_held) hold_mouse(h, 1);
    if ((msg == WM_APP + 1 && GetForegroundWindow() == h) || (msg == WM_ACTIVATE && LOWORD(wp))) {
        POINT p; /* a race on or off the screen, or back from Alt+Tab. Windows sends WM_SETCURSOR only when the mouse moves,
                  * or is put where it is */
        if (GetCursorPos(&p)) SetCursorPos(p.x, p.y);
    }
    if (msg == WM_KEYDOWN && !(lp & 1 << 30)) forza_skip_splash(); /* pressed here, not held since the launcher */
    if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) { /* Alt+Enter, remembered like the menu's FULLSCREEN */
        int on = !g_full;
        set_fullscreen(h, on);
        cfg_save("fullscreen", on);
        return 0;
    }
    if (msg == WM_SYSCHAR && wp == '\r') return 0; /* no beep for Alt+Enter */
    if (msg == WM_EXITSIZEMOVE && !g_full && !IsZoomed(h)) {
        RECT r; /* the size and place the player left the window at, for the next start */
        POINT p = {0, 0};
        GetClientRect(h, &r), ClientToScreen(h, &p);
        int dpi = GetDpiForWindow(h);
        cfg_save("window_w", MulDiv(r.right, 96, dpi)), cfg_save("window_h", MulDiv(r.bottom, 96, dpi));
        cfg_save("window_x", p.x), cfg_save("window_y", p.y), cfg_save("window_dpi", dpi);
    }
    if (msg == WM_GETDPISCALEDSIZE && !g_full && !IsZoomed(h) && !IsIconic(h)) {
        RECT r; /* on its way to a screen of another scaling: the picture's size scaled (Windows scales the frame with it,
                 * and 1706x960 came back as 1705x958, too few lines for FSR 1) */
        int dpi = GetDpiForWindow(h);
        GetClientRect(h, &r);
        SetRect(&r, 0, 0, MulDiv(r.right, (int)wp, dpi), MulDiv(r.bottom, (int)wp, dpi));
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, (UINT)wp);
        *(SIZE *)lp = (SIZE){r.right - r.left, r.bottom - r.top};
        return TRUE;
    }
    if (msg == WM_DPICHANGED && !g_full) { /* on that screen now: that size, where Windows puts it */
        const RECT *r = (const RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* The screen's own vblank, for the emulated one to keep step with (thread.c dpc_proc): this thread waits for each on
 * the output the window is on and keeps when the last came and the refresh period, in QPC milliseconds. Without them
 * (no output, a remote desktop, a wait that returns at once) the emulated vblank keeps its own clock. */
static double g_vb_last, g_vb_period;
static SRWLOCK g_vb_lock = SRWLOCK_INIT;

static void vb_publish(double last, double period) {
    AcquireSRWLockExclusive(&g_vb_lock);
    g_vb_last = last, g_vb_period = period;
    ReleaseSRWLockExclusive(&g_vb_lock);
}

/* the screen the window is on (its device name, for EnumDisplaySettings), NULL before there is a window */
const char *render_screen(void) {
    static MONITORINFOEXA mi;
    mi.cbSize = sizeof mi;
    return g_hwnd && GetMonitorInfoA(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), (MONITORINFO *)&mi) ? mi.szDevice
                                                                                                             : NULL;
}

int display_vblank(double *last, double *period) {
    AcquireSRWLockShared(&g_vb_lock);
    *last = g_vb_last, *period = g_vb_period;
    ReleaseSRWLockShared(&g_vb_lock);
    return *period > 0;
}

/* ---------------- HDR: the screen ---------------- */

/* what the screen the window is on shows (with HDR wanted, vblank_watch asks once a second): HDR on in Windows, its
 * brightest light and the brightness Windows gives everything else's white, in nits (0: not known) */
typedef struct {
    int hdr;
    float peak, white;
} Screen;
static Screen g_screen; /* under g_vb_lock */
static int g_hdr_want, g_hdr_white, g_hdr_peak; /* HDR, HDR BRIGHTNESS, HDR PEAK (nits; 0 auto) */
void render_hdr(int on) { g_hdr_want = on; }
void render_hdrwhite(int nits) { g_hdr_white = nits; }
void render_hdrpeak(int nits) { g_hdr_peak = nits; }

static float windows_white(const WCHAR *device) { /* the SDR brightness slider of that screen's HDR settings */
    DISPLAYCONFIG_PATH_INFO p[32];
    DISPLAYCONFIG_MODE_INFO m[64];
    UINT32 np = 32, nm = 64;
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, p, &nm, m, NULL)) return 0;
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME n = {{DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof n, p[i].sourceInfo.adapterId,
                                               p[i].sourceInfo.id}};
        DISPLAYCONFIG_SDR_WHITE_LEVEL w = {{DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof w, p[i].targetInfo.adapterId,
                                            p[i].targetInfo.id}};
        if (!DisplayConfigGetDeviceInfo(&n.header) && !wcscmp(n.viewGdiDeviceName, device) &&
            !DisplayConfigGetDeviceInfo(&w.header))
            return w.SDRWhiteLevel * 80 / 1000.0f;
    }
    return 0;
}

static void screen_ask(IDXGIOutput *o) { /* NULL (a remote desktop): no HDR */
    Screen s = {0};
    IDXGIOutput6 *o6;
    DXGI_OUTPUT_DESC1 d;
    if (o && SUCCEEDED(IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput6, (void **)&o6))) {
        if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &d)) && d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
            s = (Screen){1, d.MaxLuminance, windows_white(d.DeviceName)};
        IDXGIOutput6_Release(o6);
    }
    AcquireSRWLockExclusive(&g_vb_lock);
    g_screen = s;
    ReleaseSRWLockExclusive(&g_vb_lock);
}

static IDXGIOutput *output_of(IDXGIFactory1 *f, HMONITOR m) { /* any adapter's: a laptop's screen may be the iGPU's */
    IDXGIAdapter1 *a;
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        IDXGIOutput *o;
        for (UINT j = 0; IDXGIAdapter1_EnumOutputs(a, j, &o) == S_OK; j++) {
            DXGI_OUTPUT_DESC d;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &d)) && d.Monitor == m) return IDXGIAdapter1_Release(a), o;
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter1_Release(a);
    }
    return NULL;
}

static DWORD WINAPI vblank_watch(void *p) {
    thread_name("display vblank");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); /* when it wakes is the measurement */
    IDXGIFactory1 *f;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return 0;
    LARGE_INTEGER qf;
    QueryPerformanceFrequency(&qf);
    HMONITOR mon = NULL;
    IDXGIOutput *out = NULL;
    double last = 0, period = 0;
    int settled = 0;
    ULONGLONG asked = 0;
    for (;;) {
        HMONITOR m = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
        int moved = m != mon || !out; /* the first time, the window moved to another screen, or the screen went */
        if (moved || !IDXGIFactory1_IsCurrent(f)) { /* or HDR was switched on or off */
            if (out) IDXGIOutput_Release(out);
            if (!IDXGIFactory1_IsCurrent(f)) { /* screens were plugged or unplugged */
                IDXGIFactory1_Release(f);
                if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return vb_publish(0, 0), 0;
            }
            out = output_of(f, mon = m), asked = 0;
            if (moved) last = period = 0, settled = 0, vb_publish(0, 0);
        }
        if (g_hdr_want && GetTickCount64() - asked >= 1000) /* last: the time this takes is no part of a refresh */
            asked = GetTickCount64(), screen_ask(out), last = 0;
        if (!out || FAILED(IDXGIOutput_WaitForVBlank(out))) {
            if (out) IDXGIOutput_Release(out), out = NULL;
            Sleep(500);
            continue;
        }
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        double t = q.QuadPart * 1000.0 / qf.QuadPart, dt = t - last;
        if (dt < 2) { /* returned at once: no real vblank behind it (a remote desktop, the screen asleep) */
            vb_publish(0, 0), settled = 0, period = 0;
            Sleep(100);
        } else if (period && dt > period * 0.75 && dt < period * 1.25) { /* a missed one (2x) only moves the time */
            period += (dt - period) / 64;
            if (++settled == 256) fprintf(stderr, "[render] the screen refreshes at %.3f Hz\n", 1000 / period);
            if (settled >= 64) vb_publish(t, period);
        } else if (!period && last && dt < 50)
            period = dt;
        last = t;
    }
}

/* the window lives on its own thread so its message loop never waits on the guest */
static DWORD WINAPI window_thread(void *ready) {
    thread_name("window");
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(wc.hInstance, MAKEINTRESOURCE(1)); /* the emblem (launcher/redline.rc) */
    wc.hbrBackground = GetStockObject(BLACK_BRUSH); /* until the first picture; it was white */
    wc.lpszClassName = "RedlineRecompiled";
    RegisterClassA(&wc);
    int test = getenv("TESTKEYS") != NULL; /* driven by a test script: shown without taking the focus */
    /* where the picture was left, if that is still on a screen; else Windows' place */
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, was = cfg_saved("window_dpi", 96); /* that screen's scaling then */
    RECT r = {cfg_saved("window_x", 0), cfg_saved("window_y", 0)};
    r.right = r.left + MulDiv(g_win_w, was, 96), r.bottom = r.top + MulDiv(g_win_h, was, 96);
    if (cfg_saved("window_x", -99999) != -99999 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) x = r.left, y = r.top;
    g_hwnd = CreateWindowA("RedlineRecompiled", RECOMP_NAME " " RECOMP_VERSION, WS_OVERLAPPEDWINDOW, x, y,
                           r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (g_hwnd) { /* there, so Windows says how that screen is scaled: the size is kept as at 100% */
        int dpi = GetDpiForWindow(g_hwnd), w = MulDiv(g_win_w, dpi, 96), h = MulDiv(g_win_h, dpi, 96);
        RECT f = {0};
        AdjustWindowRectExForDpi(&f, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi); /* the frame around the picture */
        if (x == CW_USEDEFAULT || dpi != was ||
            !MonitorFromRect(&(RECT){x + w / 8, y + f.top, x + w - w / 8, y}, MONITOR_DEFAULTTONULL)) {
            /* no place, one from a screen of another scaling, or its title bar out of reach: all of the window on the screen
             * it is on (at 125% the first one is taller than a 1080p screen) */
            MONITORINFO mi = {sizeof mi};
            GetMonitorInfoA(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            RECT s = {mi.rcWork.left - f.left, mi.rcWork.top - f.top, mi.rcWork.right - f.right, mi.rcWork.bottom - f.bottom};
            float fit = min(1.0f, min((s.right - s.left) / (float)w, (s.bottom - s.top) / (float)h));
            w = (int)(w * fit), h = (int)(h * fit);
            GetWindowRect(g_hwnd, &r);
            x = max(s.left, min(r.left, s.right - w)), y = max(s.top, min(r.top, s.bottom - h));
        }
        SetWindowPos(g_hwnd, NULL, x + f.left, y + f.top, w + f.right - f.left, h + f.bottom - f.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(g_hwnd, test ? SW_SHOWNOACTIVATE : SW_SHOW);
    }
    if (g_hwnd && !test && cfg_get("FULLSCREEN", "fullscreen", 0)) set_fullscreen(g_hwnd, 1);
    SetEvent((HANDLE)ready);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}

static int g_wbuf = 1; /* w-buffered depth (WBUFFER=0: z/w as before; creating build/wbuf.now switches it) */
static ID3D11Buffer *g_cb;
/* A draw's vertices, indices and constants are appended to rings, mapped NO_OVERWRITE; only a full ring is
 * discarded. A buffer discarded every draw had the driver find it new memory each time, much of a draw's cost. */
typedef struct {
    ID3D11Buffer *buf;
    UINT size, used;
    ID3D11ShaderResourceView *srv; /* g_vring: the vertex shader reads it as bytes */
} Ring;
static Ring g_vring, g_iring, g_kring;
static int g_vring_ok; /* the driver takes NO_OVERWRITE on a buffer shaders read (D3D 11.1); else each draw discards */
static int g_kring_ok; /* the driver takes constant buffer offsets and NO_OVERWRITE on them (D3D 11.1); else g_cb */
static int g_clearview_ok;
static void clearview_check(void);
static void hdr_selftest(void);
static void warm_start(void);
static ID3D11ShaderResourceView *g_dummy_srv, *g_dummy_cube, *g_dummy_3d;

/* the compiled shader, or NULL with its errors and source logged */
static ID3DBlob *compile_try(const char *src, const char *profile) {
    ID3DBlob *code = NULL, *errors = NULL;
    /* Proton's (vkd3d's) compiler has no SV_DepthLessEqual, conservative depth (shaders.c): there the same depth goes
     * out as plain SV_Depth, the same picture without early depth testing. Found once, then asked for at once. */
    static volatile LONG plain_depth;
    char *copy = NULL;
    for (int tries = 0; tries < 2; tries++) {
        const char *at = strstr(src, "SV_DepthLessEqual");
        if ((plain_depth || tries) && at && !copy && (copy = _strdup(src))) {
            for (char *p = copy; (p = strstr(p, "SV_DepthLessEqual")) != NULL; p += 17) memcpy(p, "SV_Depth         ", 17);
            src = copy;
        }
        if (errors) ID3D10Blob_Release(errors), errors = NULL;
        HRESULT hr = D3DCompile(src, strlen(src), NULL, NULL, NULL, "main", profile, D3DCOMPILE_OPTIMIZATION_LEVEL1, 0,
                                &code, &errors);
        /* this call's own plain try decides, not the flag: workers compile at once, and one that failed before another
         * set the flag must still try the plain form (the Deck stopped mid-race on "a ps_5_0 shader did not compile") */
        if (SUCCEEDED(hr) || copy || !at) break;
        if (!InterlockedExchange(&plain_depth, 1))
            fprintf(stderr, "[render] the shader compiler has no SV_DepthLessEqual (Proton?): plain SV_Depth instead\n");
    }
    if (!code)
        fprintf(stderr, "[render] %s compile failed:\n%s\n--- source ---\n%s\n", profile,
                errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "?", src);
    if (errors) ID3D10Blob_Release(errors);
    free(copy);
    return code;
}

static ID3DBlob *compile(const char *src, const char *profile) {
    ID3DBlob *code = compile_try(src, profile);
    if (!code) {
        fprintf(stderr, "render: a %s shader did not compile (its errors and source are above)\n", profile);
        fatal_exit(7);
    }
    return code;
}

void render_init(void) {
    vsh_selftest();
    { /* hash_bytes sees a one-byte change in its word part and in its tail */
        uint8_t b[40] = {0};
        uint64_t h = hash_bytes(b, sizeof b, 0), h1;
        b[17] = 1, h1 = hash_bytes(b, sizeof b, 0), b[17] = 0, b[38] = 1;
        if (h == h1 || h == hash_bytes(b, sizeof b, 0)) fail("hash_bytes self-test", 0);
    }
    texture_selftest();
    g_scale = cfg_get("RENDERSCALE", "renderscale", DEF_RENDERSCALE);
    g_scale = g_scale < 1 ? 1 : g_scale > 4 ? 4 : g_scale;
    render_anisotropy(cfg_get("ANISOTROPY", "anisotropy", DEF_ANISOTROPY));
    if (getenv("TEXWAIT")) g_texwait_ms = atoi(getenv("TEXWAIT"));
    render_fsr(cfg_get("FSR", "fsr", DEF_FSR));
    render_shadows(cfg_get("SHADOWS", "shadows", 0));
    render_hdr(cfg_get("HDR", "hdr", 0));
    render_hdrwhite(cfg_get("HDRWHITE", "hdrwhite", 0)), render_hdrpeak(cfg_get("HDRPEAK", "hdrpeak", 0));
    if (getenv("MVTEST")) render_motion(1); /* testing: motion vectors with no upscaler to use them */
    if (getenv("WBUFFER")) g_wbuf = atoi(getenv("WBUFFER")) != 0;
    g_wide = cfg_widescreen() || cfg_video_lines() >= 720; /* the HD modes are 16:9 */
    /* ULTRAWIDE (a 16:9 picture): 1 the primary monitor's aspect, n >= 100 an aspect of n / 100 (testing).
     * shortcut: the primary monitor's, not the one the window opens on; a window elsewhere gets black bars. */
    int uw = cfg_get("ULTRAWIDE", "ultrawide", 0);
    if (uw && g_wide) {
        float a = uw >= 100 ? uw / 100.0f : (float)GetSystemMetrics(SM_CXSCREEN) / GetSystemMetrics(SM_CYSCREEN);
        if (a > 16.0f / 9) g_widen = a * 9 / 16;
    }
    if (g_wide) g_win_w = (int)(g_win_h * 16 / 9 * g_widen);
    if (cfg_saved("window_w", 0) >= 160 && cfg_saved("window_h", 0) >= 120)
        g_win_w = cfg_saved("window_w", 0), g_win_h = cfg_saved("window_h", 0);
    HANDLE ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    CreateThread(NULL, 0, window_thread, ready, 0, NULL);
    WaitForSingleObject(ready, INFINITE);
    if (!g_hwnd) fail("CreateWindow", GetLastError());
    RECT c; /* its real size: on a scaled screen or fullscreen, not the one asked for */
    if (GetClientRect(g_hwnd, &c) && c.right > 0 && c.bottom > 0) g_win_w = c.right, g_win_h = c.bottom;

    ID3D11DeviceContext *ctx;
    /* 11_1 where the card has it, else 11_0 (GeForce 600/700 and many laptop chips report 11_0: asking for 11_1
     * alone failed with DXGI_ERROR_UNSUPPORTED, #31). Nothing here needs 11_1: constant-buffer offsets, its one
     * extra in use, have their fallback (g_kring_ok). RENDER_FL=110 asks for 11_0 only (testing). */
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0}, *want = levels;
    UINT nwant = 2;
    if (getenv("RENDER_FL") && atoi(getenv("RENDER_FL")) == 110) want = levels + 1, nwant = 1;
    D3D_FEATURE_LEVEL got = 0;
    /* the fast GPU, not whichever is adapter 0: on a PC with integrated graphics too (a laptop, or a Ryzen's iGPU
     * driving a second screen) the default can be the slow one */
    IDXGIFactory6 *f6 = NULL;
    IDXGIAdapter1 *fast = NULL;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory6, (void **)&f6))) {
        const char *gpu = getenv("RENDER_GPU"); /* RENDER_GPU=low: the power-saving one (testing other GPUs) */
        IDXGIFactory6_EnumAdapterByGpuPreference(
            f6, 0, gpu && !strcmp(gpu, "low") ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
            &IID_IDXGIAdapter1, (void **)&fast);
        IDXGIFactory6_Release(f6);
    }
    DXGI_ADAPTER_DESC1 fd; /* named first, so a log that stops here says which card could not */
    if (fast && SUCCEEDED(IDXGIAdapter1_GetDesc1(fast, &fd)))
        fprintf(stderr, "[render] asking %ls (%u MB) for a Direct3D 11 device\n", fd.Description,
                (unsigned)(fd.DedicatedVideoMemory >> 20));
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)fast, fast ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL,
                                   0, want, nwant, D3D11_SDK_VERSION, &g_dev, &got, &ctx);
    if (FAILED(hr) && fast) { /* that card cannot: whatever Windows' default one is */
        fprintf(stderr, "[render] the fast GPU gave no Direct3D 11 device (%08lX); trying the default one\n", (unsigned long)hr);
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, nwant, D3D11_SDK_VERSION, &g_dev, &got, &ctx);
    }
    if (fast) IDXGIAdapter1_Release(fast);
    if (FAILED(hr)) {
        fprintf(stderr, "[render] no graphics card here gives a Direct3D 11 device at feature level 11_0 or 11_1, which "
                        "the game needs: update the graphics driver; a card older than about 2012 cannot run it\n");
        fail("D3D11CreateDevice", hr);
    }
    fprintf(stderr, "[render] Direct3D 11 feature level %u_%u\n", (unsigned)got >> 12, ((unsigned)got >> 8) & 0xF);
    hr = ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&g_ctx);
    if (FAILED(hr)) fail("ID3D11DeviceContext1", hr);
    ID3D11DeviceContext_Release(ctx);
    if (cfg_get("FSR", "fsr", DEF_FSR) >= 2) render_fsr(cfg_get("FSR", "fsr", DEF_FSR)); /* now with a device: DLSS
                                                                                * or FSR 3 starts (render_fsr_) */

    IDXGIDevice *dxgi_dev;
    IDXGIAdapter *adapter;
    IDXGIFactory2 *factory;
    ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice, (void **)&dxgi_dev);
    IDXGIDevice_GetAdapter(dxgi_dev, &adapter);
    DXGI_ADAPTER_DESC ad;
    if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &ad))) fprintf(stderr, "[render] GPU: %ls\n", ad.Description);
    IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter3, (void **)&g_card);
    DXGI_SWAP_CHAIN_DESC1 sd = {0};
    sd.Width = g_win_w;
    sd.Height = g_win_h;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3; /* room for a frame queued while another waits for the display */
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)g_dev, g_hwnd, &sd, NULL, NULL, &g_swap);
    if (FAILED(hr)) fail("CreateSwapChainForHwnd", hr);
    IDXGIFactory2_MakeWindowAssociation(factory, g_hwnd, DXGI_MWA_NO_ALT_ENTER); /* wndproc's own Alt+Enter */
    /* Under Wine WaitForVBlank is no screen's vblank (it sleeps to the next one by the refresh rate, spinning the last
     * stretch: half a core on a Steam Deck), so there the emulated vblank keeps its own clock */
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (!(nt && GetProcAddress(nt, "wine_get_version"))) CloseHandle(CreateThread(NULL, 0, vblank_watch, NULL, 0, NULL));
    IDXGIFactory2_Release(factory);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi_dev);


    D3D11_BUFFER_DESC bd = {0};
    bd.ByteWidth = 4096; /* >= sizeof(Constants), rounded to 16 */
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb);
    if (FAILED(hr)) fail("constant buffer", hr);
    D3D11_FEATURE_DATA_D3D11_OPTIONS opt = {0};
    g_kring_ok = SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_dev, D3D11_FEATURE_D3D11_OPTIONS, &opt, sizeof opt)) &&
                 opt.ConstantBufferOffsetting && opt.MapNoOverwriteOnDynamicConstantBuffer;
    g_vring_ok = opt.MapNoOverwriteOnDynamicBufferSRV;
    clearview_check();
    if (getenv("RENDER_NO111")) { /* testing the fallbacks of a card without the D3D 11.1 extras: 1 constant buffer
                                   * offsets, 2 the vertex ring, 4 ClearView; anything else all three */
        int off = atoi(getenv("RENDER_NO111")) & 7;
        if (!off) off = 7;
        if (off & 1) g_kring_ok = 0;
        if (off & 2) g_vring_ok = 0;
        if (off & 4) g_clearview_ok = 0;
    }
    fprintf(stderr, "[render] constant buffer offsets %s, vertex ring %s, ClearView %s\n", g_kring_ok ? "on" : "off",
            g_vring_ok ? "on" : "off", g_clearview_ok ? "on" : "drawn");

    /* 1x1 black textures for unbound units and ones that cannot be decoded, one per kind the shaders declare */
    uint32_t black[6] = {0};
    D3D11_SUBRESOURCE_DATA init[6] = {{black, 4, 4}, {black, 4, 4}, {black, 4, 4}, {black, 4, 4}, {black, 4, 4}, {black, 4, 4}};
    D3D11_TEXTURE2D_DESC td = {1, 1, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE,
                               D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *t;
    ID3D11Device_CreateTexture2D(g_dev, &td, init, &t);
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t, NULL, &g_dummy_srv);
    ID3D11Texture2D_Release(t);
    td.ArraySize = 6;
    td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    ID3D11Device_CreateTexture2D(g_dev, &td, init, &t);
    D3D11_SHADER_RESOURCE_VIEW_DESC vd = {DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_SRV_DIMENSION_TEXTURECUBE};
    vd.TextureCube.MipLevels = 1;
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t, &vd, &g_dummy_cube);
    ID3D11Texture2D_Release(t);
    D3D11_TEXTURE3D_DESC td3 = {1, 1, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture3D *t3;
    ID3D11Device_CreateTexture3D(g_dev, &td3, init, &t3);
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t3, NULL, &g_dummy_3d);
    ID3D11Texture3D_Release(t3);
    texpack_init(g_dev, cfg_get("TEXPACK", "texpack", 1), cfg_get("TEXDUMP", "texdump", 0));
    video_init(g_dev, (ID3D11DeviceContext *)g_ctx, cfg_get("VIDEOS", "videos", 1));
    fprintf(stderr, "[render] D3D11 window %dx%d (scale %d)\n", g_win_w, g_win_h, RENDER_SCALE);
    warm_start(); /* before the first draw: it keeps new shaders' inputs */
    if (getenv("HDRTEST")) hdr_selftest();
}

/* ---------------- surfaces ---------------- */

/* HDR (HDR on in Recomp Settings, on a screen that shows it). The game's own light goes past white, up to about 3: the
 * sun on a car's paint, brake lights, the edges of clouds. The Xbox cut it off at 1 in each pixel's last sum and in the
 * 8-bit surfaces. With HDR the screen's surfaces are floating point, and the draws of the scene and the one that brings
 * it into the frame keep it (hdr_mode); everything else, the HUD and menus among it, draws as ever and stays at white
 * or below. present() then turns the frame into light: up to white as an SDR screen shows it, and past it rising to the
 * screen's peak (g_hdr_ps). Pictures, video and what the game reads back keep 8 bits, cut off at white. */
static int g_hdr; /* now: the screen's surfaces and the window's are floating point */
#define SCREEN_FORMAT(hdr) ((hdr) ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM)

typedef struct {
    uint32_t addr, w, h; /* guest address and size in guest pixels (AA included) */
    uint32_t sw, sh;     /* the size of the surface last drawn into it, its top-left corner (0: not drawn) */
    UINT hw, hh;         /* host size: RENDER_SCALE times (an AA'd screen half as wide), a screen's g_widen times as wide */
    int depth, wide, screen; /* screen: a back buffer's size (480 lines or the HD mode's); wide: and ULTRAWIDE's */
    int hdr;                 /* floating point, with light past white */
    ID3D11Texture2D *tex;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    ID3D11ShaderResourceView *srv;
    uint32_t used; /* g_frame it was last drawn to or read */
    /* read back and not drawn since: the guest memory is its picture (mem_size bytes, hash mem_hash, compared once a
     * frame, at mem_checked); rewritten: the game has written something else there since, which textures then read. A
     * depth buffer starts so, until a draw writes depth: at start the game keeps its first pictures in that memory */
    int mem_valid, rewritten;
    uint32_t mem_size, mem_checked;
    uint64_t mem_hash;
    ID3D11Texture2D *mv; /* the scene's motion (screen UV, a frame ago minus now; R16G16F), made when first wanted */
    ID3D11RenderTargetView *mv_rtv;
    ID3D11ShaderResourceView *mv_srv;
} Target;
static Target g_targets[MAX_TARGETS];
static uint32_t g_frame; /* frames presented (defined with the textures) */
static uint32_t g_wide3d_frame; /* the last present whose frame drew 3D on a wide target (ui_squeeze) */

#define WAITING 2 /* a Target's `depth`: a colour surface of another size than the one now in use at its address */
static Target *find_target(uint32_t addr, int depth) {
    for (int i = 0; i < MAX_TARGETS; i++)
        if (g_targets[i].tex && g_targets[i].addr == addr && g_targets[i].depth == depth) {
            g_targets[i].used = g_frame;
            return &g_targets[i];
        }
    return NULL;
}

int render_is_screen(uint32_t addr) { /* 1: the colour surface at addr is a screen's (pgraph_surface) */
    Target *t = find_target(addr, 0);
    return t && t->screen;
}

/* The game locked a surface it rendered to read it: copy the host target back into guest memory (only the host
 * target was ever drawn). Forza saves a car's paint by rendering the livery into 512x512 and 1024x1024 A8R8G8B8
 * targets and compressing them to DXT5 itself, and the car's icon by copying 128x64 of the screen: they were saved
 * as zeros, a near-black car in races and My Cars and a black icon. fmt and size are the D3D resource's Format and
 * Size; 32-bit colour only. Each guest pixel is the average of the host pixels over it. */
static void screenshot(ID3D11Texture2D *tex, const char *path);
static void pass(ID3D11RenderTargetView *rtv, const D3D11_VIEWPORT *vp, ID3D11PixelShader *ps,
                 ID3D11ShaderResourceView *src, const float *cb, int over);
static void blit(ID3D11Texture2D *dst, const D3D11_VIEWPORT *vp, ID3D11ShaderResourceView *src, int over);

/* `tex` as 8-bit colour for the CPU to read: itself, or an HDR one's copy cut off at white; NULL if there is no memory.
 * The caller releases it */
static ID3D11Texture2D *in_8bit(ID3D11Texture2D *tex) {
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(tex, &td);
    if (td.Format != SCREEN_FORMAT(1)) {
        ID3D11Texture2D_AddRef(tex);
        return tex;
    }
    td.Format = SCREEN_FORMAT(0), td.Usage = D3D11_USAGE_DEFAULT, td.BindFlags = D3D11_BIND_RENDER_TARGET;
    td.CPUAccessFlags = td.MiscFlags = 0;
    ID3D11Texture2D *copy = NULL;
    ID3D11ShaderResourceView *srv;
    if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &srv))) return NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &copy)))
        blit(copy, &(D3D11_VIEWPORT){0, 0, (float)td.Width, (float)td.Height, 0, 1}, srv, 0);
    ID3D11ShaderResourceView_Release(srv);
    return copy;
}

static void render_readback_(uint32_t addr, uint32_t fmt, uint32_t size) {
    Target *t = find_target(addr, 0);
    uint32_t color = (fmt >> 8) & 0xFF, lin = color == 0x12 || color == 0x1E; /* LIN_A8R8G8B8, LIN_X8R8G8B8 */
    if (!t || !(lin || color == 0x06 || color == 0x07)) return;
    uint32_t w = lin ? (size & 0xFFF) + 1 : 1u << ((fmt >> 20) & 15), h = lin ? ((size >> 12) & 0xFFF) + 1 : 1u << ((fmt >> 24) & 15);
    uint32_t pitch = ((size >> 24) + 1) * 64;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(t->tex, &td);
    /* the picture is the surface last drawn into the target (sw x sh guest pixels), read into w x h: the game's
     * anti-aliasing draws the screen twice as wide and reads it at its own width; a target kept the size of a bigger
     * surface at its address has the picture in its top-left corner only (#26: a car's icon, read as all of a
     * 160-wide target, came out squeezed beside black). px: host pixels per guest pixel (render scale, AA); a wide
     * screen target (ULTRAWIDE) gives its middle 16:9, the picture the game drew its 640 columns for */
    uint32_t dw = t->sw ? t->sw : t->w, dh = t->sh ? t->sh : t->h;
    float px = (float)td.Width / (t->wide ? g_widen : 1) / t->w, fx = px * dw / w, x_off = (td.Width - px * t->w) / 2;
    uint32_t sy = td.Height / t->h * dh / h;
    if (fx < 1 || !sy) return;
    td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ, td.MiscFlags = 0;
    td.Format = SCREEN_FORMAT(0);
    ID3D11Texture2D *st, *from = in_8bit(t->tex);
    if (!from) return;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &st))) {
        ID3D11Texture2D_Release(from);
        return;
    }
    ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)from);
    ID3D11Texture2D_Release(from);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                uint32_t sum[4] = {0}, i0 = (uint32_t)(x_off + x * fx), sx = (uint32_t)(x_off + (x + 1) * fx) - i0;
                for (uint32_t j = 0; j < sy; j++) {
                    const uint8_t *p = (const uint8_t *)m.pData + (size_t)(y * sy + j) * m.RowPitch + i0 * 4;
                    for (uint32_t i = 0; i < sx * 4; i++) sum[i & 3] += p[i];
                }
                uint8_t *d = g_mem + addr + (lin ? y * pitch + x * 4 : swizzle(x, y, 0, w, h, 1) * 4);
                for (int k = 0; k < 4; k++) d[k] = (uint8_t)(sum[k] / (sx * sy)); /* B8G8R8A8: A8R8G8B8's bytes */
            }
        ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)st, 0);
        t->mem_size = lin ? h * pitch : w * h * 4, t->mem_hash = hash_bytes(g_mem + addr, t->mem_size, 0);
        t->mem_valid = 1, t->rewritten = 0, t->mem_checked = g_frame;
        fprintf(stderr, "[render] target %08X read back (%ux%u%s)\n", addr, w, h, lin ? "" : ", swizzled");
        if (getenv("READBACKDUMP")) { /* the host target as read, alpha included: build/rb_<address>.bmp */
            char path[64];
            snprintf(path, sizeof path, "build/rb_%08X.bmp", addr);
            screenshot(t->tex, path);
        }
        achieve_readback(w, h); /* a paint job saved draws its livery at 1024 */
    }
    ID3D11Texture2D_Release(st);
}
void render_readback(uint32_t addr, uint32_t fmt, uint32_t size) { /* other threads' way in: with the GPU lock */
    gpu_enter();
    render_readback_(addr, fmt, size);
    gpu_leave();
}

static void release_target(Target *t) {
    if (t->mv_rtv) ID3D11RenderTargetView_Release(t->mv_rtv);
    if (t->mv_srv) ID3D11ShaderResourceView_Release(t->mv_srv);
    if (t->mv) ID3D11Texture2D_Release(t->mv);
    if (t->rtv) ID3D11RenderTargetView_Release(t->rtv);
    if (t->dsv) ID3D11DepthStencilView_Release(t->dsv);
    if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
    if (t->tex) ID3D11Texture2D_Release(t->tex);
    memset(t, 0, sizeof *t);
}

/* a copy of the top-left w x h (guest pixels) of colour target t, for texture unit `unit`: for a draw that reads the
 * target it draws into (D3D cannot bind it both ways), and for a texture smaller than the target, which must end where it
 * does: what lies past it is older pictures. The paint shop draws each sponsor's logo at the same address, in its own
 * height, and reads past its edge for the border colour (#28). One a unit, remade when the size changes */
static ID3D11ShaderResourceView *target_copy(Target *t, uint32_t w, uint32_t h, int unit) {
    static ID3D11Texture2D *texs[4];
    static ID3D11ShaderResourceView *srvs[4];
    ID3D11Texture2D **tex = &texs[unit];
    ID3D11ShaderResourceView **srv = &srvs[unit];
    D3D11_TEXTURE2D_DESC td, cd;
    ID3D11Texture2D_GetDesc(t->tex, &td);
    td.Width = td.Width * w / t->w, td.Height = td.Height * h / t->h;
    if (*tex) ID3D11Texture2D_GetDesc(*tex, &cd);
    if (!*tex || cd.Width != td.Width || cd.Height != td.Height || cd.Format != td.Format) {
        if (*srv) ID3D11ShaderResourceView_Release(*srv), *srv = NULL;
        if (*tex) ID3D11Texture2D_Release(*tex), *tex = NULL;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)*tex, NULL, srv))) {
            if (*tex) ID3D11Texture2D_Release(*tex), *tex = NULL;
            return g_dummy_srv;
        }
    }
    D3D11_BOX b = {0, 0, 0, td.Width, td.Height, 1};
    ID3D11DeviceContext1_CopySubresourceRegion(g_ctx, (ID3D11Resource *)*tex, 0, 0, 0, 0, (ID3D11Resource *)t->tex, 0, &b);
    return *srv;
}

/* host target for a colour (depth = 0) or depth surface, created or resized on demand */
static Target *target(uint32_t addr, uint32_t w, uint32_t h, int depth) {
    Target *t = find_target(addr, depth);
    if (t && t->w >= w && t->h >= h) return t;
    int undrawn = depth && (!t || t->rewritten);
    if (t) {
        Target *big = depth ? NULL : find_target(addr, WAITING);
        if (big && big->w == t->w && w <= t->w && big->h >= h) { /* back to the bigger surface (render_draw), split screen's: as wide */
            t->depth = WAITING, big->depth = 0;
            return big;
        }
        if (t->w > w) w = t->w;
        if (t->h > h) h = t->h;
        release_target(t);
    } else {
        /* a free slot, else the one unused longest: each race puts its surfaces somewhere new, and nothing tells us
         * when the game lets one go */
        for (int i = 0; i < MAX_TARGETS && !(t && !t->tex); i++)
            if (!g_targets[i].tex || !t || g_targets[i].used < t->used) t = &g_targets[i];
        if (t->tex && g_frame - t->used < 2) fail("too many render targets", 0);
        if (t->tex) fprintf(stderr, "[render] target %08X unused for %u frames goes\n", t->addr, g_frame - t->used);
        release_target(t);
    }
    /* ULTRAWIDE: the screen's targets (480 lines, 640 wide or 1280 with AA; in VIDEOMODE 720 / 1080 the HD back
     * buffers) hold the game's wider view, which it squeezes into their columns; everything else (shadow and cube
     * maps, bloom, liveries) keeps its shape */
    uint32_t hd_w = pgraph_hd_width();
    int screen = (h == 480 && w >= 640) || (hd_w && h == hd_w * 9 / 16 && w >= hd_w), wide = g_widen > 1 && screen;
    /* The game's anti-aliasing draws the screen twice as wide (1280 or 3840 columns) and averages pairs; from render
     * scale 2 up, which samples every pixel several times already, that half of the width is left out: 1080i at
     * scale 4 drew 15360x4320, and an RTX 4090 at 99% gave a race ~80 frames a second */
    int aa = screen && RENDER_SCALE >= 2 && w >= 2 * (h == 480 ? 640 : hd_w) ? 2 : 1;
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = (UINT)(w * RENDER_SCALE / aa * (wide ? g_widen : 1) + 0.5f);
    if (td.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) /* 16384: 720p's 2560 (AA) at 4x, 32:9 would be 20480 */
        td.Width = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    td.Height = h * RENDER_SCALE;
    td.MipLevels = 1;
    td.ArraySize = 1;
    int hdr = g_hdr && screen && !depth;
    td.Format = depth ? DXGI_FORMAT_R24G8_TYPELESS : SCREEN_FORMAT(hdr); /* depth: readable as a shadow map */
    td.SampleDesc.Count = 1;
    td.BindFlags = (depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET) | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &t->tex);
    if (FAILED(hr)) fail("CreateTexture2D (target)", hr);
    if (depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D};
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2D};
        sv.Texture2D.MipLevels = 1;
        hr = ID3D11Device_CreateDepthStencilView(g_dev, (ID3D11Resource *)t->tex, &dv, &t->dsv);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t->tex, &sv, &t->srv);
    } else {
        hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)t->tex, NULL, &t->rtv);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t->tex, NULL, &t->srv);
    }
    if (FAILED(hr)) fail("target views", hr);
    t->addr = addr;
    t->w = w;
    t->h = h;
    t->hw = td.Width, t->hh = td.Height, t->wide = wide, t->screen = screen;
    t->depth = depth, t->hdr = hdr, t->rewritten = undrawn;
    g_targets_made++;
    t->used = g_frame;
    if (ktrace()) fprintf(stderr, "[render] %s target %08X %ux%u\n", depth ? "depth" : "colour", addr, w, h);
    return t;
}

/* HDR came on or went off: the screen's surfaces in its format, their pictures kept. Without the memory for one, it stays
 * as it is: each draw goes by its own surface's */
static void targets_hdr(void) {
    for (int i = 0; i < MAX_TARGETS; i++) {
        Target *t = &g_targets[i], old = *t;
        if (!t->tex || !t->screen || t->depth == 1 || t->hdr == g_hdr) continue;
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D_GetDesc(t->tex, &td);
        td.Format = SCREEN_FORMAT(g_hdr);
        t->tex = NULL, t->rtv = NULL, t->srv = NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &t->tex)) &&
            SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)t->tex, NULL, &t->rtv)) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t->tex, NULL, &t->srv))) {
            blit(t->tex, &(D3D11_VIEWPORT){0, 0, (float)t->hw, (float)t->hh, 0, 1}, old.srv, 0);
            t->hdr = g_hdr;
        } else { /* the new one goes instead */
            Target new = *t;
            *t = old, old = new;
        }
        if (old.rtv) ID3D11RenderTargetView_Release(old.rtv);
        if (old.srv) ID3D11ShaderResourceView_Release(old.srv);
        if (old.tex) ID3D11Texture2D_Release(old.tex);
    }
}

static void upload(ID3D11Buffer **buf, UINT *size, UINT bind, const void *data, UINT bytes);

/* the scissored clears below: a triangle that covers the target (at z 0), drawn with a scissor rect */
static ID3D11VertexShader *g_fill_vs;
static ID3D11RasterizerState *g_scissor_rs;
static void fill_init(void) {
    if (g_fill_vs) return;
    ID3DBlob *v = compile("float4 main(uint id : SV_VertexID) : SV_Position {\n"
                          "  return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0, 1); }\n",
                          "vs_5_0");
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &g_fill_vs);
    ID3D10Blob_Release(v);
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE};
    rd.ScissorEnable = TRUE;
    ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_scissor_rs);
}

/* A clear of only some colour channels, drawn as a target-filling triangle through a write mask (ClearView cannot
 * mask). Forza's car select clears just alpha (and depth) between the car's reflection and the car; clearing all
 * of RGBA there blacked out the reflection and the floor. mask: D3D11 write-enable bits, the order of NV2A's. */
static void masked_clear(Target *t, const D3D11_RECT *r, const float c[4], UINT8 mask) {
    static ID3D11PixelShader *ps;
    static ID3D11Buffer *cb;
    static UINT cb_size;
    static ID3D11BlendState *blend[16];
    static ID3D11DepthStencilState *ds;
    fill_init();
    ID3D11VertexShader *vs = g_fill_vs;
    ID3D11RasterizerState *rs = g_scissor_rs;
    if (!ps) {
        ID3DBlob *p = compile("cbuffer C : register(b0) { float4 color; };\n"
                              "float4 main() : SV_Target { return color; }\n",
                              "ps_5_0");
        ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), NULL, &ps);
        ID3D10Blob_Release(p);
        D3D11_DEPTH_STENCIL_DESC dd = {0};
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &ds);
    }
    if (!blend[mask]) {
        D3D11_BLEND_DESC bd = {0};
        bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = mask;
        ID3D11Device_CreateBlendState(g_dev, &bd, &blend[mask]);
    }
    upload(&cb, &cb_size, D3D11_BIND_CONSTANT_BUFFER, c, 16);
    D3D11_VIEWPORT vp = {0, 0, (float)t->hw, (float)t->hh, 0, 1};
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 1, &t->rtv, NULL);
    ID3D11DeviceContext1_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext1_RSSetScissorRects(g_ctx, 1, r);
    ID3D11DeviceContext1_RSSetState(g_ctx, rs);
    ID3D11DeviceContext1_OMSetBlendState(g_ctx, blend[mask], NULL, 0xFFFFFFFF);
    ID3D11DeviceContext1_OMSetDepthStencilState(g_ctx, ds, 0);
    ID3D11DeviceContext1_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext1_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext1_VSSetShader(g_ctx, vs, NULL, 0);
    ID3D11DeviceContext1_PSSetShader(g_ctx, ps, NULL, 0);
    ID3D11DeviceContext1_PSSetConstantBuffers(g_ctx, 0, 1, &cb);
    ID3D11DeviceContext1_Draw(g_ctx, 3, 0);
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 0, NULL, NULL); /* draws rebind everything they use */
}

/* A depth/stencil clear of part of the target (ClearDepthStencilView clears all of it): the triangle through the
 * scissor rect, its depth set by the viewport's range, the stencil replaced. Forza's bumper and hood views clear
 * depth to 0 under the rear-view mirror only, so the scene leaves the mirror alone; clearing the whole target to 0
 * left those views black but for the mirror. which: D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL. */
static void depth_rect_clear(Target *z, const D3D11_RECT *r, UINT which, float depth, UINT8 stencil) {
    static ID3D11DepthStencilState *ds[4];
    fill_init();
    if (!ds[which]) {
        D3D11_DEPTH_STENCIL_DESC dd = {TRUE, which & D3D11_CLEAR_DEPTH ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO,
                                       D3D11_COMPARISON_ALWAYS, (which & D3D11_CLEAR_STENCIL) != 0, 0xFF, 0xFF};
        D3D11_DEPTH_STENCILOP_DESC op = {D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE,
                                         D3D11_COMPARISON_ALWAYS};
        dd.FrontFace = dd.BackFace = op;
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &ds[which]);
    }
    D3D11_VIEWPORT vp = {0, 0, (float)z->hw, (float)z->hh, depth, depth};
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 0, NULL, z->dsv);
    ID3D11DeviceContext1_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext1_RSSetScissorRects(g_ctx, 1, r);
    ID3D11DeviceContext1_RSSetState(g_ctx, g_scissor_rs);
    ID3D11DeviceContext1_OMSetDepthStencilState(g_ctx, ds[which], stencil);
    ID3D11DeviceContext1_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext1_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext1_VSSetShader(g_ctx, g_fill_vs, NULL, 0);
    ID3D11DeviceContext1_PSSetShader(g_ctx, NULL, NULL, 0);
    ID3D11DeviceContext1_Draw(g_ctx, 3, 0);
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
}

/* Does ClearView clear just its rect on this card? A D3D11.1 call that 11_0 cards get through the runtime (#31), and
 * not testable here on one: an 8x8 target cleared black, a 4x4 rect red, read back. If not, render_clear draws. */
static void clearview_check(void) {
    g_clearview_ok = 1; /* unless the readback says otherwise */
    D3D11_TEXTURE2D_DESC td = {8, 8, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *tex = NULL, *st = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &tex);
    td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &st);
    if (tex) ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)tex, NULL, &rtv);
    D3D11_MAPPED_SUBRESOURCE m;
    if (rtv && st) {
        const float black[4] = {0, 0, 0, 0}, red[4] = {1, 0, 0, 1};
        const D3D11_RECT r = {2, 2, 6, 6};
        ID3D11DeviceContext1_ClearRenderTargetView(g_ctx, rtv, black);
        ID3D11DeviceContext1_ClearView(g_ctx, (ID3D11View *)rtv, red, &r, 1);
        ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)tex);
        if (SUCCEEDED(ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            uint32_t in = ((uint32_t *)((uint8_t *)m.pData + 3 * m.RowPitch))[3], out = ((uint32_t *)m.pData)[0];
            ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)st, 0);
            g_clearview_ok = in == 0xFFFF0000 && out == 0;
            if (!g_clearview_ok)
                fprintf(stderr, "[render] ClearView missed its rect here (%08X inside, %08X outside): clears are drawn\n",
                        in, out);
        }
    }
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (st) ID3D11Texture2D_Release(st);
    if (tex) ID3D11Texture2D_Release(tex);
}

/* a clear rect (guest pixels, inclusive) in the target's host pixels */
static D3D11_RECT clear_rect(const Target *t, const Surface *s, int x0, int y0, int x1, int y1) {
    float xs = (float)t->hw / t->w; /* host pixels per guest pixel across */
    D3D11_RECT r = {(LONG)(x0 * (int)s->aa_x * xs), y0 * (int)s->aa_y * RENDER_SCALE,
                    (LONG)((x1 + 1) * (int)s->aa_x * xs), (y1 + 1) * (int)s->aa_y * RENDER_SCALE};
    if (t->wide && forza_race_view() && s->aa_x > 1 && (x0 > 0 || x1 + 1 < (int)(s->width / s->aa_x))) {
        float cx = t->hw * 0.5f; /* the rear-view mirror's rect: squeezed as its draws are (ui_squeeze) */
        r.left = (LONG)(cx + (r.left - cx) / g_widen), r.right = (LONG)(cx + (r.right - cx) / g_widen);
    }
    return r;
}

static void hud_cleared(uint32_t addr);
void render_clear(const Surface *s, uint32_t flags, uint32_t argb, uint32_t zstencil, int x0, int y0, int x1, int y1) {
    if (s->ui_w) { /* a front-end rect: stretch it as pgraph_surface stretches the draws */
        int w = (int)(s->width / s->aa_x), h = (int)(s->height / s->aa_y);
        x0 = x0 * w / (int)s->ui_w, x1 = (x1 + 1) * w / (int)s->ui_w - 1;
        y0 = y0 * h / (int)s->ui_h, y1 = (y1 + 1) * h / (int)s->ui_h - 1;
    }
    if ((flags & 0xF0) && s->color_addr) { /* NV097_CLEAR_SURFACE: [4] R, [5] G, [6] B, [7] A */
        Target *t = target(s->color_addr, s->width, s->height, 0);
        t->mem_valid = t->rewritten = 0;
        if (flags & 0x70) hud_cleared(s->color_addr);
        D3D11_RECT r = clear_rect(t, s, x0, y0, x1, y1);
        float c[4] = {((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f, (argb & 0xFF) / 255.0f,
                      (argb >> 24) / 255.0f};
        if ((flags & 0xF0) == 0xF0 && g_clearview_ok) ID3D11DeviceContext1_ClearView(g_ctx, (ID3D11View *)t->rtv, c, &r, 1);
        else masked_clear(t, &r, c, (UINT8)((flags >> 4) & 15));
    }
    if ((flags & 3) && s->zeta_addr) {
        Target *t = target(s->zeta_addr, s->width, s->height, 1);
        /* Z24S8: depth in the top 24 bits; Z16 uses the low 16 */
        float z = s->zeta_format == 1 ? (zstencil & 0xFFFF) / 65535.0f : (zstencil >> 8) / 16777215.0f;
        UINT which = (flags & 1 ? D3D11_CLEAR_DEPTH : 0) | (flags & 2 ? D3D11_CLEAR_STENCIL : 0);
        /* part of the surface, not of the target: a depth buffer the AA scene shares is twice a 640-wide pass's
         * width, and its whole-surface clears must still clear all of it (the first-person views' light pass) */
        if (x0 > 0 || y0 > 0 || x1 + 1 < (int)(s->width / s->aa_x) || y1 + 1 < (int)(s->height / s->aa_y)) {
            D3D11_RECT r = clear_rect(t, s, x0, y0, x1, y1);
            depth_rect_clear(t, &r, which, z, (UINT8)zstencil);
            return; /* part of the scene only: its motion vectors stay */
        }
        ID3D11DeviceContext1_ClearDepthStencilView(g_ctx, t->dsv, which, z, (UINT8)zstencil);
        Target *c = s->color_addr && (flags & 1) ? find_target(s->color_addr, 0) : NULL;
        if (c && c->mv_rtv) { /* the scene starts over: nothing has moved yet */
            static const float zero[4] = {0};
            ID3D11DeviceContext1_ClearRenderTargetView(g_ctx, c->mv_rtv, zero);
        }
    }
}

/* ---------------- shaders ---------------- */

/* A shader this PC has not compiled before (~30 ms each; a race's first frames wanted ~100 at once, a 3 s freeze) is
 * compiled by worker threads, several at a time, when the picture is one the game never keeps (forza_throwaway_view:
 * the race, its countdown, the pre-race screen): its draws are left out for the few frames that takes. Elsewhere the
 * draw waits for it as before: a paint job is rendered into a texture and saved, a car's icon copied off the screen. */
typedef struct Job {
    struct Job *next;
    char *src;
    int pixel;
    char path[MAX_PATH];
    void *shader;
    volatile LONG done;
} Job;
static SRWLOCK g_job_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_job_cv = CONDITION_VARIABLE_INIT;
static Job *g_job_head, *g_job_tail;
#define PENDING(j) ((void *)((uintptr_t)(j) | 1)) /* a draw's shader slot while the compile runs */
#define IS_PENDING(p) ((uintptr_t)(p) & 1)

static struct {
    uint64_t hash;
    void *shader; /* ID3D11VertexShader / ID3D11PixelShader */
    Job *job;     /* compiling on a worker */
} g_shaders[MAX_SHADERS];
static volatile LONG64 g_compile_ticks; /* FPSLOG */
static volatile LONG g_compiles;

/* SHADERSLOW=ms (a test): each compile takes that much longer and the disk cache is not read, as on a slow PC */
static int shader_slow(void) {
    static int ms = -1;
    if (ms < 0) ms = getenv("SHADERSLOW") ? atoi(getenv("SHADERSLOW")) : 0;
    return ms;
}

/* compiled, made and written to the cache, on the draw's thread or a worker's (the device is free-threaded) */
/* the device's shader for compiled code, also written to the cache (path); the code is released */
static void *created(ID3DBlob *code, int pixel, const char *path, HRESULT *hr) {
    void *bytes = ID3D10Blob_GetBufferPointer(code), *sh = NULL;
    size_t size = ID3D10Blob_GetBufferSize(code);
    *hr = pixel ? ID3D11Device_CreatePixelShader(g_dev, bytes, size, NULL, (ID3D11PixelShader **)&sh)
                : ID3D11Device_CreateVertexShader(g_dev, bytes, size, NULL, (ID3D11VertexShader **)&sh);
    FILE *f;
    if (SUCCEEDED(*hr) && (f = fopen(path, "wb"))) fwrite(bytes, 1, size, f), fclose(f);
    ID3D10Blob_Release(code);
    return SUCCEEDED(*hr) ? sh : NULL;
}

static void *compile_shader(const char *src, int pixel, const char *path) {
    LARGE_INTEGER c0, c1; /* FPSLOG */
    QueryPerformanceCounter(&c0);
    ID3DBlob *code = compile(src, pixel ? "ps_5_0" : "vs_5_0");
    if (shader_slow()) Sleep(shader_slow());
    QueryPerformanceCounter(&c1);
    InterlockedExchangeAdd64(&g_compile_ticks, c1.QuadPart - c0.QuadPart);
    InterlockedIncrement(&g_compiles), InterlockedIncrement((volatile LONG *)&g_compiles_made);
    HRESULT hr;
    void *sh = created(code, pixel, path, &hr);
    if (!sh) fail("create shader", hr);
    return sh;
}

static DWORD WINAPI shader_worker(void *p) {
    (void)p;
    thread_name("shader compiler");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); /* as texpack.c's loaders: the game first */
    for (;;) {
        AcquireSRWLockExclusive(&g_job_lock);
        while (!g_job_head) SleepConditionVariableSRW(&g_job_cv, &g_job_lock, INFINITE, 0);
        Job *j = g_job_head;
        if (!(g_job_head = j->next)) g_job_tail = NULL;
        ReleaseSRWLockExclusive(&g_job_lock);
        j->shader = compile_shader(j->src, j->pixel, j->path);
        free(j->src), j->src = NULL;
        InterlockedExchange(&j->done, 1); /* a full barrier: whoever sees done sees the shader */
    }
}

/* a pending slot's shader once its worker is done (waiting for it if `wait`), else still pending */
static void *finished(void *p, int wait) {
    Job *j = (Job *)((uintptr_t)p & ~(uintptr_t)1);
    while (!InterlockedCompareExchange(&j->done, 0, 0)) {
        if (!wait) return p;
        Sleep(1);
    }
    return j->shader;
}

/* shadercache/<hash>.vs/.ps next to the exe: compiled once, ever (a compile took ~35 ms, a stutter each time a new car,
 * track or effect came on screen); the name is the source's hash, so changed generators miss */
static const char *cache_dir(void) {
    static char dir[MAX_PATH];
    if (!dir[0]) {
        char d[MAX_PATH];
        GetModuleFileNameA(NULL, d, MAX_PATH);
        char *slash = strrchr(d, '\\');
        strcpy(slash ? slash + 1 : d, "shadercache");
        CreateDirectoryA(d, NULL);
        strcpy(dir, d);
    }
    return dir;
}
static uint64_t cache_hash(const char *src, int pixel) { return fnv(src, strlen(src), FNV0 + pixel); }
static void cache_path(const char *src, int pixel, char *path) {
    snprintf(path, MAX_PATH, "%s/%016llX.%s", cache_dir(), (unsigned long long)cache_hash(src, pixel), pixel ? "ps" : "vs");
}

static void *shader(const char *src, int pixel, int wait) {
    uint64_t h = fnv(src, strlen(src), FNV0 + pixel);
    int i, free_slot = -1;
    for (i = 0; i < MAX_SHADERS; i++) {
        if (g_shaders[i].hash == h && g_shaders[i].shader) return g_shaders[i].shader;
        if (g_shaders[i].hash == h && g_shaders[i].job) { /* asked for again under another key */
            void *sh = finished(PENDING(g_shaders[i].job), wait);
            if (!IS_PENDING(sh)) g_shaders[i].shader = sh;
            return sh;
        }
        if (!g_shaders[i].shader && !g_shaders[i].job && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) fail("shader cache full", 0);
    char path[MAX_PATH];
    cache_path(src, pixel, path);
    void *sh = NULL;
    HRESULT hr = E_FAIL;
    FILE *f = shader_slow() ? NULL : fopen(path, "rb");
    if (f) { /* a cached file that will not load (cut short by a crash) is compiled again */
        fseek(f, 0, SEEK_END);
        size_t size = (size_t)ftell(f);
        fseek(f, 0, SEEK_SET);
        void *bytes = size ? malloc(size) : NULL;
        if (bytes && fread(bytes, 1, size, f) == size)
            hr = pixel ? ID3D11Device_CreatePixelShader(g_dev, bytes, size, NULL, (ID3D11PixelShader **)&sh)
                       : ID3D11Device_CreateVertexShader(g_dev, bytes, size, NULL, (ID3D11VertexShader **)&sh);
        free(bytes);
        fclose(f);
    }
    if (getenv("SHADER_DUMP")) fprintf(stderr, "---- %s ----\n%s\n", pixel ? "pixel" : "vertex", src);
    if (FAILED(hr) && !wait) { /* to a worker: the draw goes without it until it is done */
        static int workers;
        if (!workers) {
            SYSTEM_INFO si;
            GetSystemInfo(&si);
            workers = si.dwNumberOfProcessors > 4 ? (int)si.dwNumberOfProcessors - 2 : 2; /* the game's own threads */
            workers = workers > 8 ? 8 : workers;
            for (int w = 0; w < workers; w++) CloseHandle(CreateThread(NULL, 0, shader_worker, NULL, 0, NULL));
        }
        Job *j = calloc(1, sizeof *j); /* kept: draws' slots point at it */
        if (!j || !(j->src = _strdup(src))) fail("out of memory for a shader", 0);
        j->pixel = pixel;
        strcpy(j->path, path);
        AcquireSRWLockExclusive(&g_job_lock);
        if (g_job_tail) g_job_tail->next = j;
        else g_job_head = j;
        g_job_tail = j;
        ReleaseSRWLockExclusive(&g_job_lock);
        WakeConditionVariable(&g_job_cv);
        g_shaders[free_slot].hash = h;
        g_shaders[free_slot].job = j;
        return PENDING(j);
    }
    if (FAILED(hr)) sh = compile_shader(src, pixel, path);
    g_shaders[free_slot].hash = h;
    g_shaders[free_slot].shader = sh;
    if (ktrace()) fprintf(stderr, "[render] compiled %s shader %016llX\n", pixel ? "pixel" : "vertex", (unsigned long long)h);
    return sh;
}

/* generator inputs (vsh_key/psh_key) -> shader, so a draw with known state skips generating source */
#define MAX_KEYED 4096
static struct {
    uint64_t key;
    void *shader;
} g_keyed[2][MAX_KEYED];
static int g_nkeyed[2];

static void **keyed(int pixel, uint64_t key) {
    for (uint32_t i = (uint32_t)(key % MAX_KEYED);; i = (i + 1) % MAX_KEYED) {
        if (g_keyed[pixel][i].shader && g_keyed[pixel][i].key == key) return &g_keyed[pixel][i].shader;
        if (!g_keyed[pixel][i].shader) {
            if (++g_nkeyed[pixel] == MAX_KEYED) fail("shader key cache full", 0);
            g_keyed[pixel][i].key = key;
            return &g_keyed[pixel][i].shader;
        }
    }
}

/* ---------------- shader warm-up ---------------- */

/* A shader is generated from the GPU's state at the first draw that needs it, and compiled then: a stutter, or in a
 * race the draw left out for a frame or two (a flicker). An update that changes the generators changes every source,
 * so all of them compile again. So each new shader's inputs (its vertex program and attribute formats, or the pixel
 * stage's registers) go to shadercache/inputs.bin, once they rebuild the same source; at start a thread rebuilds
 * them all with this build's generators and compiles those the cache lacks, before a race needs them.
 * A record: u16 size, u8 kind (W_*), u8 mv (W_PSH: psh_generate's mode), then W_VSH: u32 start, u32 n, u32 vf[16],
 * the n instructions; W_VFIXED: u32 vf[16]; W_PSH: (method, value) pairs, PSH_METHODS of them in this version. All
 * sizes are multiples of 4.
 * SHADERWARM=0 (a test): none kept or warmed. */
enum { W_VSH, W_VFIXED, W_PSH };
#define WARM_MAGIC 0x31495752u /* "RWI1" */
#define WARM_SEEN 16384        /* records known (a power of two); at 3/4 full no more are kept */
static uint64_t g_warm_seen[WARM_SEEN];
static int g_warm_known;
static FILE *g_warm_file;
static volatile LONG g_warm_total, g_warm_done, g_warm_busy; /* records, those done, compiling (version_text shows it) */

/* 1 if the record was known already, else it is now */
static int warm_known(uint64_t h) {
    h |= 1;
    for (uint32_t i = (uint32_t)h & (WARM_SEEN - 1);; i = (i + 1) & (WARM_SEEN - 1)) {
        if (g_warm_seen[i] == h) return 1;
        if (!g_warm_seen[i]) {
            if (g_warm_known >= WARM_SEEN * 3 / 4) return 1;
            g_warm_seen[i] = h, g_warm_known++;
            return 0;
        }
    }
}

/* the source a record's inputs make, as render_draw does; 0 for a record this build cannot read. With the GPU lock:
 * the generators, and these arrays, are shared */
static int warm_rebuild(const uint8_t *r, size_t size, char *dst, size_t cap, int *pixel) {
    static uint32_t prog[136][4], k[KELVIN_SIZE];
    const uint32_t *w = (const uint32_t *)(r + 4);
    int kind = r[2], mv = r[3];
    if (kind == W_VSH && size >= 76) {
        uint32_t start = w[0], n = w[1];
        if (start >= 136 || !n || n > 136 - start || size != 76 + n * 16) return 0;
        memset(prog, 0, sizeof prog);
        memcpy(prog[start], w + 18, n * 16);
        vsh_generate((const uint32_t(*)[4])prog, (int)start, w + 2, dst, cap, mv);
    } else if (kind == W_VFIXED && size == 68) {
        vsh_fixed(w, dst, cap, mv);
    } else if (kind == W_PSH && size > 4 && size % 8 == 4) { /* any number of pairs: an older version kept fewer */
        memset(k, 0, sizeof k);
        for (size_t i = 0; i < size / 8; i++)
            if (w[2 * i] < KELVIN_SIZE * 4) k[KM(w[2 * i])] = w[2 * i + 1];
        psh_generate(k, dst, cap, mv);
    } else return 0;
    *pixel = kind == W_PSH;
    return 1;
}

/* keeps a new shader's inputs, once they rebuild its source (else a generator reads something they leave out) */
static void warm_keep(uint8_t *r, size_t size, const char *src) {
    static char check[65536];
    static int differed;
    int pixel;
    if (!g_warm_file) return;
    r[0] = (uint8_t)size, r[1] = (uint8_t)(size >> 8);
    if (warm_known(hash_bytes(r, size, 0))) return;
    if (!warm_rebuild(r, size, check, sizeof check, &pixel) || strcmp(check, src)) {
        if (!differed++) fprintf(stderr, "[render] shader warm-up: a %s shader's inputs make another source; not kept\n",
                                 r[2] == W_PSH ? "pixel" : "vertex");
        return;
    }
    fwrite(r, 1, size, g_warm_file);
    fflush(g_warm_file);
}
static void warm_keep_vs(const Draw *d, const uint32_t *vf, int mv, const char *src) {
    static uint32_t r[(76 + 136 * 16) / 4];
    uint8_t *b = (uint8_t *)r;
    b[2] = d->program ? W_VSH : W_VFIXED, b[3] = (uint8_t)mv;
    if (!d->program) {
        memcpy(r + 1, vf, 64);
        warm_keep(b, 68, src);
        return;
    }
    uint32_t n = (uint32_t)vsh_length(d->program, d->program_start);
    if (!n) return;
    r[1] = (uint32_t)d->program_start, r[2] = n;
    memcpy(r + 3, vf, 64);
    memcpy(r + 19, d->program[d->program_start], n * 16);
    warm_keep(b, 76 + n * 16, src);
}
static void warm_keep_ps(const uint32_t *k, int mode, const char *src) {
    static uint32_t r[1 + 2 * PSH_METHODS], m[PSH_METHODS];
    uint8_t *b = (uint8_t *)r;
    b[2] = W_PSH, b[3] = (uint8_t)mode;
    psh_methods(m);
    for (int i = 0; i < PSH_METHODS; i++) { /* only the bits psh_key reads: else every texture bound at a key's first
                                             * draw (its size, mips, filtering) made a record of its own */
        uint32_t v = k[KM(m[i])];
        if (m[i] >= 0x1B04 && m[i] < 0x1C04) v &= (m[i] & 0xF) == 4 ? 0xFFFC : 0x40000000; /* format, control 0 */
        else if (m[i] == 0x0290) v &= 0x10000;                                            /* w-buffered */
        r[1 + 2 * i] = m[i], r[2 + 2 * i] = v;
    }
    warm_keep(b, 4 + PSH_METHODS * 8, src);
}

typedef struct {
    uint8_t *data;
    size_t size;
} WarmFile;

/* the cache files the records name (their sources' hashes), as the warm-up rebuilds them; a set of WARM_SEEN */
static uint64_t g_named[WARM_SEEN];
static void set_add(uint64_t *set, uint64_t h) {
    for (uint32_t i = (uint32_t)(h |= 1) & (WARM_SEEN - 1), n = 0; n < WARM_SEEN; i = (i + 1) & (WARM_SEEN - 1), n++)
        if (set[i] == h || !set[i]) {
            set[i] = h;
            return;
        }
}
static int set_has(const uint64_t *set, uint64_t h) {
    for (uint32_t i = (uint32_t)(h |= 1) & (WARM_SEEN - 1), n = 0; n < WARM_SEEN && set[i]; i = (i + 1) & (WARM_SEEN - 1), n++)
        if (set[i] == h) return 1;
    return 0;
}

/* When the shader generators (shaders.c) were first seen (a FILETIME), from shadercache/generator.txt: a file written
 * before it and named by no record is another version's (an update leaves every shader it changed behind: ~4,100
 * files had gathered on one PC). 0: unknown, nothing is removed. */
static uint64_t g_gen_since;

static void cache_clean(void) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s/*.?s", cache_dir());
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    int removed = 0;
    uint64_t bytes = 0;
    for (BOOL ok = h != INVALID_HANDLE_VALUE; ok && g_gen_since; ok = FindNextFileA(h, &fd)) {
        char *end, path[MAX_PATH];
        const char *name = fd.cFileName;
        if (strlen(name) != 19 || (strcmp(name + 16, ".vs") && strcmp(name + 16, ".ps"))) continue;
        uint64_t x = _strtoui64(name, &end, 16), written = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 |
                                                            fd.ftLastWriteTime.dwLowDateTime;
        if (end != name + 16 || written >= g_gen_since || set_has(g_named, x)) continue;
        snprintf(path, sizeof path, "%s/%s", cache_dir(), name);
        if (DeleteFileA(path)) removed++, bytes += (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
    }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    if (removed) fprintf(stderr, "[render] shader cache: %d files of other versions removed (%.1f MB)\n", removed, bytes / 1e6);
}

/* g_gen_since: the stamp kept with when it was first seen, or this build's stamp now */
static void generator_seen(void) {
    char path[MAX_PATH], line[128] = "";
    unsigned long long since = 0;
    snprintf(path, sizeof path, "%s/generator.txt", cache_dir());
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(line, sizeof line, f) || fscanf(f, "%llu", &since) != 1) since = 0;
        fclose(f);
    }
    line[strcspn(line, "\r\n")] = 0;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t now = (uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
    if (strcmp(line, shaders_stamp()) || !since || since > now) { /* later than now: the clock was ahead then */
        since = now;
        if ((f = fopen(path, "w")) != NULL) fprintf(f, "%s\n%llu\n", shaders_stamp(), since), fclose(f);
        else since = 0;
    }
    /* a day's margin: a file's time can come from another clock (a network drive's) or convention (FAT's local time,
     * read an hour off after a change to summer time); an older version's leftovers wait for the next update then */
    g_gen_since = since > 864000000000ull ? since - 864000000000ull : 0;
}

static DWORD WINAPI warm_proc(void *p) {
    thread_name("shader warm-up");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); /* the game first */
    WarmFile *in = p;
    static char src[65536];
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t0);
    int records = 0, compiled = 0, failed = 0;
    for (size_t at = 4; at + 4 <= in->size; at += in->data[at] | (size_t)in->data[at + 1] << 8) records++;
    g_warm_total = records, records = 0; /* for version_text's "Preparing graphics" */
    for (size_t at = 4, size; at + 4 <= in->size; at += size, records++, g_warm_done = records) {
        const uint8_t *r = in->data + at;
        size = r[0] | (size_t)r[1] << 8;
        int pixel, ok;
        gpu_enter();
        ok = warm_rebuild(r, size, src, sizeof src, &pixel);
        gpu_leave();
        char path[MAX_PATH];
        if (!ok) continue;
        cache_path(src, pixel, path);
        set_add(g_named, cache_hash(src, pixel));
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) continue; /* cached */
        g_warm_busy = 1; /* compiling: shown from now on */
        ID3DBlob *code = compile_try(src, pixel ? "ps_5_0" : "vs_5_0");
        if (shader_slow()) Sleep(shader_slow());
        HRESULT hr;
        void *sh = code ? created(code, pixel, path, &hr) : NULL;
        if (sh) compiled++, IUnknown_Release((IUnknown *)sh);
        else failed++;
    }
    g_warm_busy = 0;
    QueryPerformanceCounter(&t1);
    fprintf(stderr, "[render] shader warm-up: %d of %d compiled (%d failed) in %.1f s\n", compiled, records, failed,
            (t1.QuadPart - t0.QuadPart) / (double)f.QuadPart);
    free(in->data), free(in);
    cache_clean();
    return 0;
}

/* the kept inputs read (the records known, a cut-short last one dropped), the file opened to keep more, and a
 * thread warming the cache from them */
static void warm_start(void) {
    if (getenv("SHADERWARM") && !atoi(getenv("SHADERWARM"))) return;
    generator_seen();
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s/inputs.bin", cache_dir());
    uint8_t *data = NULL;
    size_t size = 0, good = 4;
    uint32_t magic = WARM_MAGIC;
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0 && (data = malloc((size_t)n)) && fread(data, 1, (size_t)n, f) == (size_t)n) size = (size_t)n;
        fclose(f);
    }
    if (size < 4 || memcmp(data, &magic, 4)) size = 0; /* none yet, or another format: started again */
    for (size_t at = 4, s; at + 4 <= size && (s = data[at] | (size_t)data[at + 1] << 8) >= 4 && s % 4 == 0 &&
                           at + s <= size;
         at += s)
        warm_known(hash_bytes(data + at, s, 0)), good = at + s;
    /* no other writer: a second game at once (Play pressed twice) appended from its own place over this one's records */
    if ((g_warm_file = _fsopen(path, size ? "r+b" : "wb", _SH_DENYWR)) != NULL) {
        if (size) fseek(g_warm_file, (long)good, SEEK_SET); /* new records go on from the last whole one */
        else fwrite(&magic, 4, 1, g_warm_file), fflush(g_warm_file);
    }
    WarmFile *w = good > 4 ? malloc(sizeof *w) : NULL;
    if (w) w->data = data, w->size = good, CloseHandle(CreateThread(NULL, 0, warm_proc, w, 0, NULL));
    else free(data);
}

/* ---------------- textures ---------------- */

static struct {
    uint32_t addr, format, rect, ctrl1;
    uint64_t hash, key; /* key: the texture pack's name for the contents (texpack.c) */
    uint32_t checked;   /* g_frame when the guest data last matched hash */
    uint32_t decoded;   /* g_frame it was decoded */
    uint32_t w, h;
    int is_rect;
    int pending, icon, device; /* replacement loading; replaced per input device (prompts), input_icon_state() then */
    uint32_t shown;            /* g_frame its original first showed while the replacement loaded (TEXTIME), 0 none */
    int dynamic, shape;        /* made updatable (its contents change often), and the shape it was made in */
    ID3D11ShaderResourceView *srv, *rep; /* the guest's texture, its replacement */
} g_textures[MAX_TEXTURES];
static int64_t g_hash_ticks, g_hash_bytes; /* FPSLOG */
static uint32_t g_frame = 1; /* frames presented */

/* slot i's replacement: a button prompt drawn for the input device last used (icons.c), else the texture pack's. In
 * the first second after the screen on top changes (a race's first frame, its grid, the countdown), a frame waits up
 * to g_texwait_ms in all for replacements still loading, so that a new scene's (a race's ~200 at once) show from
 * their first frame rather than the originals for a moment (the "pop"); otherwise, and past that, the original
 * until the replacement is ready: waiting mid-race made the first lap stutter (frames of 50-115 ms as new scenery
 * came in), where the few new textures a frame pop for a frame or two, far away. */
static ULONGLONG g_texwait_until; /* the frame's waiting ends (set at its first wait) */
static uint32_t g_texwait_frame, g_scene_frame; /* g_frame the screen on top last changed */
static void resolve(int i) {
    int state = input_icon_state(), r = 2;
    ID3D11ShaderResourceView *rep = g_textures[i].icon ? icons_get(g_dev, g_textures[i].key, state) : NULL;
    if (g_texwait_frame != g_frame)
        g_texwait_frame = g_frame, g_texwait_until = GetTickCount64() + (g_frame - g_scene_frame < 60 ? g_texwait_ms : 0);
    ULONGLONG now = GetTickCount64();
    if (rep) ID3D11ShaderResourceView_AddRef(rep);
    else r = texpack_get(g_textures[i].key, state & 15, &rep, now < g_texwait_until ? (DWORD)(g_texwait_until - now) : 0);
    g_textures[i].pending = r == 1;
    g_textures[i].device = state;
    if (r == 1 && !g_textures[i].shown) g_textures[i].shown = g_frame;
    if (r == 1) return; /* the old one, if any, until this one is ready */
    static int log = -1; /* TEXTIME=1: each replacement that came after its original showed (a pop) */
    if (log < 0) log = getenv("TEXTIME") != NULL;
    if (log && g_textures[i].shown && r == 2) fprintf(stderr, "[texpack] %llu ms: replaced %u frames late\n", GetTickCount64(), g_frame - g_textures[i].shown);
    g_textures[i].shown = 0;
    if (g_textures[i].rep) ID3D11ShaderResourceView_Release(g_textures[i].rep);
    g_textures[i].rep = rep;
}

/* A texture not used for 1200 frames (20 s at 60) gives up its slot, with the texture pack replacement it holds (a
 * reference the pack's own budget cannot drop): left alone, a session kept every texture every track ever showed,
 * ~1.1 GB more a track. A few slots a frame, all of them every ~2 s. */
static void texture_age(void) {
    static int at;
    for (int n = 0; n < MAX_TEXTURES / 128; n++, at = (at + 1) % MAX_TEXTURES)
        if (g_textures[at].srv && g_frame - g_textures[at].checked > 1200) {
            ID3D11ShaderResourceView_Release(g_textures[at].srv), g_textures[at].srv = NULL;
            if (g_textures[at].rep) ID3D11ShaderResourceView_Release(g_textures[at].rep), g_textures[at].rep = NULL;
        }
}

/* TEXTURE PACK, TEXTURE DUMP in the settings menu: every texture looks for its replacement again */
static void render_texpack_(int on) {
    texpack_enable(on);
    for (int i = 0; i < MAX_TEXTURES; i++) g_textures[i].pending = g_textures[i].srv != NULL;
}
void render_texpack(int on) { /* other threads' way in: with the GPU lock */
    gpu_enter();
    render_texpack_(on);
    gpu_leave();
}
void render_texdump(int on) { texpack_set_dump(on); }

static ID3D11ShaderResourceView *dummy(int kind) { return kind == TK_CUBE ? g_dummy_cube : kind == TK_3D ? g_dummy_3d : g_dummy_srv; }

/* A cube map the game renders into (one face per surface, faces `face` bytes apart): a host cube whose faces are
 * copied from the face targets once per frame. Faces not rendered yet stay black. */
static struct {
    uint32_t addr, checked;
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} g_cubes[8];

static ID3D11ShaderResourceView *target_cube(uint32_t addr, uint32_t face, Target *any) {
    int i, lru = 0;
    for (i = 0; i < 8 && g_cubes[i].tex && g_cubes[i].addr != addr; i++)
        if (g_cubes[i].checked < g_cubes[lru].checked) lru = i;
    uint32_t size = any->w * RENDER_SCALE;
    if (i == 8) { /* a full table gives up the cube used longest ago: each track renders its own (the 9th one stopped
                   * the game) */
        i = lru;
        ID3D11ShaderResourceView_Release(g_cubes[i].srv), ID3D11Texture2D_Release(g_cubes[i].tex);
        g_cubes[i].srv = NULL, g_cubes[i].tex = NULL;
    }
    if (g_cubes[i].tex && g_cubes[i].addr == addr) { /* the same cube at another size (render scale): made again */
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(g_cubes[i].tex, &d);
        if (d.Width != size) {
            ID3D11ShaderResourceView_Release(g_cubes[i].srv), ID3D11Texture2D_Release(g_cubes[i].tex);
            g_cubes[i].srv = NULL, g_cubes[i].tex = NULL;
        }
    }
    if (!g_cubes[i].tex) {
        D3D11_TEXTURE2D_DESC td = {size, size, 1, 6, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE};
        D3D11_SHADER_RESOURCE_VIEW_DESC vd = {DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_SRV_DIMENSION_TEXTURECUBE};
        vd.TextureCube.MipLevels = 1;
        HRESULT hr = ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_cubes[i].tex);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_cubes[i].tex, &vd, &g_cubes[i].srv);
        if (FAILED(hr)) fail("cube map target", hr);
        g_cubes[i].addr = addr;
    }
    if (g_cubes[i].checked != g_frame) {
        g_cubes[i].checked = g_frame;
        for (uint32_t f = 0; f < 6; f++) {
            Target *ft = find_target(addr + f * face, 0);
            D3D11_BOX box = {0, 0, 0, size, size, 1};
            if (ft && ft->w * RENDER_SCALE >= size && ft->h * RENDER_SCALE >= size)
                ID3D11DeviceContext1_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_cubes[i].tex, f, 0, 0, 0,
                                                           (ID3D11Resource *)ft->tex, 0, &box);
        }
    }
    return g_cubes[i].srv;
}

/* the render target a 2D texture reads, if any. Never a compressed or palettised one: the game's own picture at a
 * target's old address, as the loading screen's backdrop (the last menu frame read back, shrunk to 640x480 and
 * compressed to DXT5 where that menu's target was) had shown the stale target instead, magnified and without the car */
static Target *texture_target(const TexDesc *t) {
    uint32_t color = (t->format >> 8) & 0xFF;
    if (color == 0x0B || color == 0x0C || color == 0x0E || color == 0x0F) return NULL; /* I8, DXT1, DXT3, DXT5 */
    Target *rt = tex_kind(t->format) == TK_2D ? find_target(t->addr, 0) : NULL;
    /* a target read back hands its memory to the game: once the game writes something else there, that is the
     * texture (#28: a race's car status box showed a car's icon, read back earlier where its picture now is) */
    if (rt && rt->mem_valid && rt->mem_checked != g_frame) {
        rt->mem_checked = g_frame;
        if (hash_bytes(g_mem + rt->addr, rt->mem_size, 0) != rt->mem_hash) {
            rt->mem_valid = 0, rt->rewritten = 1;
            fprintf(stderr, "[render] target %08X: the game wrote over it since it was read back; textures read that"
                    " (format %08X, rect %08X)\n", rt->addr, t->format, t->rect);
        }
    }
    return rt && !rt->rewritten ? rt : NULL;
}

/* host view for texture unit `t`; *scale gets the coordinate scale for unnormalised (rect) textures. ui_u: a front-end
 * quad's largest u (0: not a quad), -1 for any other draw */
static ID3D11ShaderResourceView *texture(const TexDesc *t, int unit, float scale[2], float ui_u) {
    scale[0] = scale[1] = 1;
    int kind = tex_kind(t->format);
    ID3D11ShaderResourceView *video = kind == TK_2D ? video_for(t->addr) : NULL;
    if (video) { /* an upscaled cutscene frame in place of the one Bink copied here (video.c) */
        uint32_t color = (t->format >> 8) & 0xFF;
        if (color >= 0x10 && color != 0x19 && color != 0x1A) /* linear: unnormalised coordinates over the guest's size */
            scale[0] = 1.0f / (t->rect >> 16), scale[1] = 1.0f / (t->rect & 0xFFFF);
        return video;
    }
    if (kind == TK_SHADOW) { /* a depth surface rendered earlier */
        Target *rt = find_target(t->addr, 1);
        if (!rt) return g_dummy_srv;
        if (((t->format >> 8) & 0xFF) >= 0x2E) { /* LIN_DEPTH_*: unnormalised coordinates */
            scale[0] = 1.0f / rt->w;
            scale[1] = 1.0f / rt->h;
        }
        return rt->srv;
    }
    if (kind == TK_CUBE) {
        uint32_t face = texture_guest_size(t) / 6;
        for (uint32_t f = 0; face && f < 6; f++) {
            Target *ft = find_target(t->addr + f * face, 0);
            if (ft) return target_cube(t->addr, face, ft);
        }
    }
    Target *rt = texture_target(t);
    if (rt) { /* render-to-texture */
        uint32_t color = (t->format >> 8) & 0xFF, lin = color >= 0x10 && color != 0x19 && color != 0x1A, w = rt->w, h = rt->h;
        uint32_t tw = lin ? t->rect >> 16 : 1u << ((t->format >> 20) & 15), th = lin ? t->rect & 0xFFFF : 1u << ((t->format >> 24) & 15);
        ID3D11ShaderResourceView *srv = rt->srv;
        if (!rt->screen && tw == rt->sw && th == rt->sh && (tw < w || th < h)) w = tw, h = th, srv = target_copy(rt, w, h, unit);
        if (lin) { /* unnormalised coordinates */
            /* a front-end draw (ui) is 480-line code: it addresses a target the HD-aware post-processing sized for
             * the HD mode in 480-line texels, as the Assists dialog samples its blurred backdrop (1280x360) as 640x240.
             * Not one that reads past those: the TV cameras' depth of field (0004D9D0) addresses its blurred picture in
             * that picture's own texels, and came out in the screen's top-left corner (#43) */
            uint32_t hd_w = pgraph_hd_width(), hd_h = hd_w * 9 / 16;
            if (ui_u >= 0 && hd_part(w, hd_w) && hd_part(h, hd_h) && ui_u <= w * 640 / hd_w + 1)
                w = w * 640 / hd_w, h = h * 480 / hd_h;
            scale[0] = 1.0f / w;
            scale[1] = 1.0f / h;
        }
        return srv;
    }
    uint32_t size = texture_guest_size(t);
    if (!size) {
        static uint32_t warned[64];
        uint32_t color = (t->format >> 8) & 0xFF;
        if (color < 64 && !warned[color]++) fprintf(stderr, "[render] texture format %02X not supported\n", color);
        return dummy(kind);
    }
    /* the texture's set (by address): it is in one of its slots, or the slot used longest ago gives way. 512 slots
     * searched in turn were too few for a track and eight cars: textures in use were dropped and decoded again,
     * 150-230 a second, and an Arcade race at Silverstone ran at 35 frames a second */
    int set = (int)(((t->addr >> 6) * 2654435761u) >> 22) * TEX_WAYS, i = -1, lru = set;
    for (int w = set; w < set + TEX_WAYS && i < 0; w++) {
        if (g_textures[w].srv && g_textures[w].addr == t->addr && g_textures[w].format == t->format &&
            g_textures[w].rect == t->rect && g_textures[w].ctrl1 == t->ctrl1)
            i = w;
        else if (g_textures[lru].srv && (!g_textures[w].srv || g_textures[w].checked < g_textures[lru].checked)) lru = w;
    }
    /* shortcut: the guest data is re-hashed once per frame (hashing at every use took 60% of the race's time), so
     * a texture the CPU rewrites between two draws of one frame shows its old contents until the next frame;
     * switch to write tracking if that shows */
    if (i >= 0 && g_textures[i].checked == g_frame) goto done;
    LARGE_INTEGER h0, h1; /* FPSLOG: time and bytes spent re-hashing */
    QueryPerformanceCounter(&h0);
    uint64_t h = hash_bytes(g_mem + t->addr, size, 0);
    QueryPerformanceCounter(&h1);
    g_hash_ticks += h1.QuadPart - h0.QuadPart, g_hash_bytes += size;
    if (((t->format >> 8) & 0xFF) == 0x0B) h = hash_bytes(g_mem + t->palette, t->palette_len * 4, h); /* palette edits too */
    if (i >= 0 && g_textures[i].hash == h) {
        g_textures[i].checked = g_frame;
        goto done;
    }
    /* a texture whose contents change within a second is animated: only its first picture goes to the dump */
    int animated = i >= 0 && g_frame - g_textures[i].decoded < 60;
    if (i < 0) i = lru;
    ID3D11ShaderResourceView *old = g_textures[i].srv; /* the same texture's, updated in place if it can be */
    g_textures[i].srv = NULL;
    if (g_textures[i].rep) ID3D11ShaderResourceView_Release(g_textures[i].rep), g_textures[i].rep = NULL;

    LARGE_INTEGER d0; /* the hitch lines: time spent decoding and uploading */
    QueryPerformanceCounter(&d0);
    TexImage img;
    if (!texture_decode(t, &img)) {
        if (old) ID3D11ShaderResourceView_Release(old);
        return dummy(kind);
    }
    if (ktrace()) {
        fprintf(stderr, "[render] texture %08X fmt %08X %ux%u levels %d, first bytes %08X %08X %08X %08X\n", t->addr,
                t->format, img.width, img.height, img.levels, M32(t->addr), M32(t->addr + 4), M32(t->addr + 8),
                M32(t->addr + 12));
        if (t_ctx) { /* who submitted it: guest return addresses on the submitting thread's stack */
            fprintf(stderr, "[render]   submitted by thread with stack:");
            for (uint32_t k = 0, n = 0; k < 512 && n < 24; k++) {
                uint32_t v = M32(t_ctx->esp + 4 * k);
                if (v > 0x11000 && v < 0x3B0000) fprintf(stderr, " %08X", v), n++; /* game/XAPI code only */
            }
            fprintf(stderr, "\n");
        }
        char path[64]; /* raw guest bytes, to trace where a texture came from */
        snprintf(path, sizeof path, "build/tex_%08X.bin", t->addr);
        FILE *f = fopen(path, "wb");
        if (f) fwrite(g_mem + t->addr, 1, size, f), fclose(f);
    }
    uint64_t key = hash_bytes((uint32_t[]){(t->format >> 8) & 0xFF, img.width, img.height}, 12, h);
    if (kind == TK_2D && !animated) texpack_dump(key, &img);
    if (icons_is_prompt(key)) icons_original(key, &img);
    static const DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC2_UNORM,
                                       DXGI_FORMAT_BC3_UNORM};
    D3D11_SUBRESOURCE_DATA init[6 * 13];
    for (int s = 0; s < img.faces * img.levels; s++) init[s] = (D3D11_SUBRESOURCE_DATA){img.level[s], img.pitch[s], img.slice[s]};
    ID3D11Resource *res = NULL;
    HRESULT hr;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd = {fmts[img.format], kind == TK_CUBE ? D3D11_SRV_DIMENSION_TEXTURECUBE
                                                            : kind == TK_3D ? D3D11_SRV_DIMENSION_TEXTURE3D
                                                                            : D3D11_SRV_DIMENSION_TEXTURE2D};
    vd.Texture2D.MipLevels = img.levels; /* same place in the Texture3D and TextureCube views */
    /* A texture whose contents change again within a second (animated: the game rewrites ~32 1x1 colour textures
     * each frame in a race) is made updatable once, then updated in place: a new texture each time was ~250 a second */
    int shape = (int)(hash_bytes((uint32_t[]){img.width, img.height, img.depth, img.levels, img.faces, img.format, kind},
                                 28, 0) & 0x7FFFFFFF);
    if (animated && old && g_textures[i].dynamic && g_textures[i].shape == shape) {
        ID3D11ShaderResourceView_GetResource(old, &res);
        int subs = kind == TK_3D ? img.levels : img.faces * img.levels;
        for (int s = 0; s < subs; s++)
            ID3D11DeviceContext1_UpdateSubresource(g_ctx, res, s, NULL, init[s].pSysMem, init[s].SysMemPitch,
                                                   init[s].SysMemSlicePitch);
        g_textures[i].srv = old, old = NULL, hr = S_OK;
    } else {
        D3D11_USAGE usage = animated ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
        if (kind == TK_3D) {
            D3D11_TEXTURE3D_DESC td = {img.width, img.height, img.depth, img.levels, fmts[img.format], usage,
                                       D3D11_BIND_SHADER_RESOURCE, 0, 0};
            hr = ID3D11Device_CreateTexture3D(g_dev, &td, init, (ID3D11Texture3D **)&res);
        } else {
            D3D11_TEXTURE2D_DESC td = {img.width, img.height, img.levels, img.faces, fmts[img.format], {1, 0}, usage,
                                       D3D11_BIND_SHADER_RESOURCE, 0, kind == TK_CUBE ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0};
            hr = ID3D11Device_CreateTexture2D(g_dev, &td, init, (ID3D11Texture2D **)&res);
        }
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_dev, res, &vd, &g_textures[i].srv);
        g_textures[i].dynamic = animated, g_textures[i].shape = shape;
    }
    if (old) ID3D11ShaderResourceView_Release(old);
    if (res) ID3D11Resource_Release(res);
    if (FAILED(hr)) {
        fprintf(stderr, "[render] texture %08X (%ux%ux%u fmt %08X) upload failed (%08lX)\n", t->addr, img.width,
                img.height, img.depth, t->format, (unsigned long)hr);
        texture_free(&img);
        return dummy(kind);
    }
    g_tex_uploads++;
    LARGE_INTEGER d1;
    QueryPerformanceCounter(&d1);
    g_tex_ticks += d1.QuadPart - d0.QuadPart;
    static int declog = -1; /* DECODELOG=1: every texture decoded, with whether it is the slot's same texture again */
    if (declog < 0) declog = getenv("DECODELOG") != NULL;
    if (declog)
        fprintf(stderr, "[decode] %08X fmt %08X %ux%ux%u kind %d%s\n", t->addr, t->format, img.width, img.height, img.depth,
                kind, g_textures[i].addr == t->addr && g_textures[i].format == t->format ? " (contents changed)" : "");
    g_textures[i].addr = t->addr;
    g_textures[i].format = t->format;
    g_textures[i].rect = t->rect;
    g_textures[i].ctrl1 = t->ctrl1;
    g_textures[i].hash = h;
    g_textures[i].checked = g_frame;
    g_textures[i].w = img.width;
    g_textures[i].h = img.height;
    g_textures[i].is_rect = img.rect;
    g_textures[i].decoded = g_frame;
    g_textures[i].key = key;
    g_textures[i].pending = kind == TK_2D; /* cube maps and volumes are never replaced */
    g_textures[i].shown = 0;
    g_textures[i].icon = kind == TK_2D && (icons_is_prompt(key) || texpack_has_device_icons(key));
    texture_free(&img);
done:
    if (g_textures[i].pending || (g_textures[i].icon && g_textures[i].device != input_icon_state())) resolve(i);
    if (g_textures[i].is_rect) { /* the guest's size: unnormalised coordinates address a replacement of any size */
        scale[0] = 1.0f / g_textures[i].w;
        scale[1] = 1.0f / g_textures[i].h;
    }
    return g_textures[i].rep ? g_textures[i].rep : g_textures[i].srv;
}

/* ---------------- fixed-function state ---------------- */

static struct {
    uint64_t key;
    void *state;
} g_states[3][MAX_STATES]; /* 0 blend, 1 depth, 2 raster */

static void *cached_state(int kind, uint64_t key) {
    for (int i = 0; i < MAX_STATES; i++)
        if (g_states[kind][i].state && g_states[kind][i].key == key) return g_states[kind][i].state;
    return NULL;
}

static void *store_state(int kind, uint64_t key, void *state) {
    for (int i = 0; i < MAX_STATES; i++)
        if (!g_states[kind][i].state) {
            g_states[kind][i].key = key;
            g_states[kind][i].state = state;
            return state;
        }
    fail("state cache full", 0);
    return NULL;
}

/* NV2A blend factors are GL enums */
static D3D11_BLEND blend_factor(uint32_t f, int alpha) {
    switch (f) {
    case 0: return D3D11_BLEND_ZERO;
    case 1: return D3D11_BLEND_ONE;
    case 0x300: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x301: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x302: return D3D11_BLEND_SRC_ALPHA;
    case 0x303: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x304: return D3D11_BLEND_DEST_ALPHA;
    case 0x305: return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x306: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x307: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x308: return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default: return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND_OP blend_op(uint32_t e) {
    switch (e) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    default: return D3D11_BLEND_OP_ADD;
    }
}

/* NV097_SET_STENCIL_OP_* (GL's values) -> D3D11 */
static D3D11_STENCIL_OP stencil_op(uint32_t v) {
    switch (v) {
    case 0x0000: return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default: return D3D11_STENCIL_OP_KEEP; /* 0x1E00 */
    }
}

static void apply_states(int mv, int layer) { /* layer: the HUD's (Hud), its alpha what is left of the picture below */
    uint32_t en = g_k[KM(0x0304)], sf = g_k[KM(0x0344)], df = g_k[KM(0x0348)], eq = g_k[KM(0x0350)];
    uint32_t mask = g_k[KM(0x0358)];
    uint64_t key = (uint64_t)en << 63 ^ (uint64_t)sf << 40 ^ (uint64_t)df << 20 ^ eq ^ (uint64_t)mask << 32 ^ (uint64_t)mv << 62 ^ (uint64_t)layer << 60;
    ID3D11BlendState *bs = cached_state(0, key);
    if (!bs) {
        D3D11_BLEND_DESC d = {0};
        d.IndependentBlendEnable = mv != 0; /* target 1, the motion: written as is */
        d.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        D3D11_RENDER_TARGET_BLEND_DESC *t = &d.RenderTarget[0];
        t->BlendEnable = en != 0;
        t->SrcBlend = blend_factor(sf, 0);
        t->DestBlend = blend_factor(df, 0);
        t->SrcBlendAlpha = blend_factor(sf, 1);
        t->DestBlendAlpha = blend_factor(df, 1);
        t->BlendOp = t->BlendOpAlpha = blend_op(eq);
        /* NV097_SET_COLOR_MASK: alpha [24], red [16], green [8], blue [0] */
        t->RenderTargetWriteMask = (mask & 0x01000000 ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0) |
                                   (mask & 0x00010000 ? D3D11_COLOR_WRITE_ENABLE_RED : 0) |
                                   (mask & 0x00000100 ? D3D11_COLOR_WRITE_ENABLE_GREEN : 0) |
                                   (mask & 0x00000001 ? D3D11_COLOR_WRITE_ENABLE_BLUE : 0);
        if (layer) {
            if (!en) t->SrcBlend = D3D11_BLEND_ONE, t->DestBlend = t->DestBlendAlpha = D3D11_BLEND_ZERO, t->BlendOp = t->BlendOpAlpha = D3D11_BLEND_OP_ADD;
            t->BlendEnable = TRUE, t->SrcBlendAlpha = D3D11_BLEND_ZERO, t->RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        }
        ID3D11Device_CreateBlendState(g_dev, &d, &bs);
        store_state(0, key, bs);
    }
    uint32_t bc = g_k[KM(0x034C)];
    float factor[4] = {((bc >> 16) & 0xFF) / 255.0f, ((bc >> 8) & 0xFF) / 255.0f, (bc & 0xFF) / 255.0f, (bc >> 24) / 255.0f};
    ID3D11DeviceContext1_OMSetBlendState(g_ctx, bs, factor, 0xFFFFFFFF);

    /* depth, and the stencil test (NV097_SET_STENCIL_TEST_ENABLE 0x032C, write mask 0x0360, func 0x0364, ref 0x0368,
     * read mask 0x036C, ops on fail / depth fail / pass 0x0370-0x0378, GL's values): the race uses it for the cars'
     * shadows, which without it came out as hard black slabs reaching far from the car under a low sun */
    uint32_t zs[10] = {g_k[KM(0x030C)], g_k[KM(0x0354)], g_k[KM(0x035C)], g_k[KM(0x032C)], g_k[KM(0x0360)],
                       g_k[KM(0x0364)], g_k[KM(0x036C)], g_k[KM(0x0370)], g_k[KM(0x0374)], g_k[KM(0x0378)]};
    if (!zs[3]) memset(zs + 4, 0, 6 * 4); /* stencil off: its other state does not matter */
    key = hash_bytes(zs, sizeof zs, 0) & ~(1ull << 62);
    ID3D11DepthStencilState *ds = cached_state(1, key);
    if (!ds) {
        D3D11_DEPTH_STENCIL_DESC d = {0};
        d.DepthEnable = zs[0] != 0;
        d.DepthWriteMask = zs[2] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = (D3D11_COMPARISON_FUNC)(((zs[1] - 0x200) & 7) + 1); /* GL NEVER.. ALWAYS -> D3D11 1..8 */
        d.StencilEnable = zs[3] != 0;
        d.StencilWriteMask = (UINT8)zs[4], d.StencilReadMask = (UINT8)zs[6];
        d.FrontFace.StencilFunc = (D3D11_COMPARISON_FUNC)(((zs[5] - 0x200) & 7) + 1);
        d.FrontFace.StencilFailOp = stencil_op(zs[7]);
        d.FrontFace.StencilDepthFailOp = stencil_op(zs[8]);
        d.FrontFace.StencilPassOp = stencil_op(zs[9]);
        d.BackFace = d.FrontFace; /* the NV2A has one set for both faces */
        ID3D11Device_CreateDepthStencilState(g_dev, &d, &ds);
        store_state(1, key, ds);
    }
    ID3D11DeviceContext1_OMSetDepthStencilState(g_ctx, ds, g_k[KM(0x0368)] & 0xFF);

    uint32_t cull = g_k[KM(0x0308)], face = g_k[KM(0x039C)], front = g_k[KM(0x03A0)];
    /* NV097_SET_POLY_OFFSET_FILL_ENABLE, POLYGON_OFFSET_SCALE_FACTOR / BIAS (floats, as glPolygonOffset) */
    uint32_t offset = g_k[KM(0x0338)], factor_bits = offset ? g_k[KM(0x0384)] : 0, bias_bits = offset ? g_k[KM(0x0388)] : 0;
    uint32_t wbuf = (g_k[KM(0x0290)] >> 16) & g_wbuf;
    key = hash_bytes((uint32_t[]){cull, face, front, factor_bits, bias_bits, wbuf}, 24, 0) & ~(1ull << 62); /* 62: samplers */
    ID3D11RasterizerState *rs = cached_state(2, key);
    if (!rs) {
        D3D11_RASTERIZER_DESC d = {0};
        d.FillMode = D3D11_FILL_SOLID;
        d.CullMode = !cull ? D3D11_CULL_NONE : face == 0x404 ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
        d.FrontCounterClockwise = front == 0x901; /* GL CCW */
        float factor, bias;
        memcpy(&factor, &factor_bits, 4);
        memcpy(&bias, &bias_bits, 4);
        /* the bias is in depth-buffer units, which a 24-bit host buffer shares; the slope is per guest pixel. The bias
         * counts away from the viewer: Forza's shadow pass sets -2000 with a GREATER shadow test, and only a stored
         * depth pushed 2000 units back lets the surfaces the light sees pass it (the other sign shadowed everything).
         * The w-buffered scene's draws take GL's sign: the car's badges and the shadow under it are pulled 2000 units
         * toward the viewer (the road is pushed 4000 back); with the other sign they vanished into the body and the
         * road. (So the shadow test's sense is likely inverted, and that pass's sign makes up for it.) */
        d.DepthBias = wbuf ? (INT)bias : -(INT)bias;
        d.SlopeScaledDepthBias = factor * RENDER_SCALE;
        d.DepthClipEnable = FALSE;
        d.ScissorEnable = TRUE;
        ID3D11Device_CreateRasterizerState(g_dev, &d, &rs);
        store_state(2, key, rs);
    }
    ID3D11DeviceContext1_RSSetState(g_ctx, rs);
}

static int g_aniso = 1; /* TEXTURE FILTER: anisotropy for linear-filtered textures (1 = trilinear, as the NV2A) */

/* samplers are cached under bit 62 of the raster table's keys: drop them so they are made again at the new level */
static void render_anisotropy_(int n) {
    g_aniso = n < 1 ? 1 : n > 16 ? 16 : n;
    for (int i = 0; i < MAX_STATES; i++)
        if (g_states[2][i].state && g_states[2][i].key >> 62 & 1) {
            ID3D11SamplerState_Release((ID3D11SamplerState *)g_states[2][i].state);
            g_states[2][i].state = NULL;
        }
}
void render_anisotropy(int n) { /* other threads' way in: with the GPU lock */
    gpu_enter();
    render_anisotropy_(n);
    gpu_leave();
}

static int g_shadows; /* SHADOW QUALITY: 1 high (shaders.c) */
void render_shadows(int high) { g_shadows = high; }

static ID3D11SamplerState *sampler(const TexDesc *t) {
    /* ADDRESS: u [3:0], v [11:8], p [19:16] (1 wrap, 2 mirror, 3 clamp-to-edge, 4 border, 5 clamp); FILTER: min [23:16],
     * mag [27:24] */
    /* the border colour is part of it: without it, the night tracks' headlights (a volume clamped to a black border)
     * took the sampler of an earlier texture with the same address and filter but a light border, and lit the road
     * white wherever their beam was not (#24) */
    uint64_t key = hash_bytes((uint32_t[]){t->address, t->filter & 0x0FFF0000, t->border}, 12, 0) & ~(1ull << 62);
    ID3D11SamplerState *s = cached_state(2, key | 1ull << 62); /* shares the raster table, distinct key space */
    if (s) return s;
    static const D3D11_TEXTURE_ADDRESS_MODE modes[8] = {D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP,
                                                        D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_CLAMP,
                                                        D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_CLAMP,
                                                        D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP};
    D3D11_SAMPLER_DESC d = {0};
    uint32_t min = (t->filter >> 16) & 0xFF, mag = (t->filter >> 24) & 15;
    int linear = mag == 2 || min >= 2;
    d.Filter = !linear ? D3D11_FILTER_MIN_MAG_MIP_POINT : g_aniso > 1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    d.MaxAnisotropy = g_aniso;
    d.AddressU = modes[t->address & 7];
    d.AddressV = modes[(t->address >> 8) & 7];
    d.AddressW = modes[(t->address >> 16) & 7];
    d.MaxLOD = D3D11_FLOAT32_MAX;
    uint32_t bc = t->border;
    d.BorderColor[0] = ((bc >> 16) & 0xFF) / 255.0f;
    d.BorderColor[1] = ((bc >> 8) & 0xFF) / 255.0f;
    d.BorderColor[2] = (bc & 0xFF) / 255.0f;
    d.BorderColor[3] = (bc >> 24) / 255.0f;
    ID3D11Device_CreateSamplerState(g_dev, &d, &s);
    return store_state(2, key | 1ull << 62, s);
}

/* ---------------- draws ---------------- */

typedef struct {
    float c[192][4];
    float surf[4];
    float texscale[4][4];
    float factor0[8][4], factor1[8][4];
    float fogcolor[4], alpharef[4], final0[4], final1[4];
    float ui[4]; /* ULTRAWIDE's 2D: screen-space positions (w 1; z > 0: all) are squeezed across by x about y */
    uint32_t va[16][4]; /* vertex attributes in g_vring: NV2A type | size << 4 (0: vk), stride, vertex 0's byte */
    float vk[16][4];
} Constants;

static void argb4(uint32_t v, float out[4]) {
    out[0] = ((v >> 16) & 0xFF) / 255.0f;
    out[1] = ((v >> 8) & 0xFF) / 255.0f;
    out[2] = (v & 0xFF) / 255.0f;
    out[3] = (v >> 24) / 255.0f;
}

static void upload(ID3D11Buffer **buf, UINT *size, UINT bind, const void *data, UINT bytes) {
    if (*size < bytes) {
        if (*buf) ID3D11Buffer_Release(*buf);
        *size = bytes * 2 > 65536 ? bytes * 2 : 65536;
        D3D11_BUFFER_DESC bd = {*size, D3D11_USAGE_DYNAMIC, bind, D3D11_CPU_ACCESS_WRITE, 0, 0};
        HRESULT hr = ID3D11Device_CreateBuffer(g_dev, &bd, NULL, buf);
        if (FAILED(hr)) fail("CreateBuffer", hr);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)*buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    memcpy(m.pData, data, bytes);
    ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)*buf, 0);
}

/* room for bytes in the ring at a multiple of align, mapped: *at gets its byte offset; ring_unmap after writing.
 * bind SHADER_RESOURCE makes the ring readable as bytes (r->srv). */
static uint8_t *ring_map(Ring *r, UINT bind, UINT bytes, UINT align, UINT *at) {
    *at = (r->used + align - 1) / align * align;
    D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
    /* no NO_OVERWRITE on it (a card without the D3D 11.1 extras): each draw discards it, so it holds one draw's
     * bytes, not 4 MB: discarding 4 MB a draw cost 7 ms a frame in push buffer time (RENDER_NO111=2) */
    int each = r == &g_vring && !g_vring_ok;
    if (*at + bytes > r->size || each) {
        if (each ? bytes > r->size : bytes > r->size / 4) { /* made (again) room for four of these at least */
            if (r->srv) ID3D11ShaderResourceView_Release(r->srv), r->srv = NULL;
            if (r->buf) ID3D11Buffer_Release(r->buf);
            r->size = each ? (bytes + 0xFFFF) & ~0xFFFFu : bytes > (1u << 20) ? bytes * 4 : 4u << 20;
            int raw = (bind & D3D11_BIND_SHADER_RESOURCE) != 0;
            D3D11_BUFFER_DESC bd = {r->size, D3D11_USAGE_DYNAMIC, bind, D3D11_CPU_ACCESS_WRITE,
                                    raw ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS : 0, 0};
            HRESULT hr = ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &r->buf);
            if (SUCCEEDED(hr) && raw) {
                D3D11_SHADER_RESOURCE_VIEW_DESC vd = {DXGI_FORMAT_R32_TYPELESS, D3D11_SRV_DIMENSION_BUFFEREX};
                vd.BufferEx.NumElements = r->size / 4, vd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
                hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)r->buf, &vd, &r->srv);
            }
            if (FAILED(hr)) fail("CreateBuffer", hr);
        }
        *at = 0, how = D3D11_MAP_WRITE_DISCARD;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)r->buf, 0, how, 0, &m);
    r->used = *at + bytes;
    return (uint8_t *)m.pData + *at;
}
static void ring_unmap(Ring *r) { ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)r->buf, 0); }

/* appends data to the ring at a multiple of align; returns its byte offset */
static UINT ring_put(Ring *r, UINT bind, const void *data, UINT bytes, UINT align) {
    UINT at;
    memcpy(ring_map(r, bind, bytes, align, &at), data, bytes);
    ring_unmap(r);
    return at;
}

typedef struct {
    ID3D11Texture2D *tex;
    ID3D11RenderTargetView *rtv;
    ID3D11ShaderResourceView *srv;
    ID3D11UnorderedAccessView *uav;
    UINT w, h;
    DXGI_FORMAT f;
} Surf;

static void surf(Surf *s, UINT w, UINT h, DXGI_FORMAT f, UINT bind) { /* w 0: freed */
    if (s->tex && s->w == w && s->h == h && s->f == f) return;
    if (s->rtv) ID3D11RenderTargetView_Release(s->rtv);
    if (s->srv) ID3D11ShaderResourceView_Release(s->srv);
    if (s->uav) ID3D11UnorderedAccessView_Release(s->uav);
    if (s->tex) ID3D11Texture2D_Release(s->tex);
    memset(s, 0, sizeof *s);
    if (!w) return;
    D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &s->tex))) return;
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->srv);
    if (bind & D3D11_BIND_RENDER_TARGET) ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->rtv);
    if (bind & D3D11_BIND_UNORDERED_ACCESS)
        ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->uav);
    s->w = w, s->h = h, s->f = f;
}

/* ---------------- motion vectors, for the temporal upscalers ---------------- */

/* While DLSS or FSR 3 runs, the scene's draws (depth-tested, into a target the size of the frame or larger: not the
 * shadow maps, reflections, post-processing or menus) also write where each pixel was a frame ago, from the same
 * vertex program run on the constants that draw had then, and draw with a sub-pixel camera jitter. A draw finds its
 * own of last frame by a key: its program, vertex and index counts, the first vertices' attributes, and how many
 * draws with that key came before it this frame. Skinned or CPU-animated vertices move without their constants
 * changing, so they report the camera's motion only. */
static int g_mv_on, g_jitter_on; /* motion vectors and jitter, for DLSS and FSR 3 (MVTEST: the vectors alone) */
static int g_supersampled;       /* the frame is twice the window each way: no upscaler, so no motion (render_present) */
#define MV_SLOTS 4096
typedef struct {
    uint64_t key; /* 0: free */
    float c[192][4];
} PrevConstants;
static PrevConstants *g_mvc[2]; /* this frame's and last frame's */
static int g_mvc_cur;
static float g_jitter[2];           /* this frame's camera offset, in pixels of the presented frame */
static Target *g_scene, *g_scene_z; /* the frame's scene target and its depth, for the upscaler */
static ID3D11Buffer *g_cbp;
static int g_mv_draws, g_mv_matched; /* MVLOG=1: per frame, the scene's draws and those that found last frame's */

void render_motion(int on) { g_mv_on = on; }

/* the constants the draw with this key had last frame (else its own now), and its slot this frame */
static const float *prev_constants(uint64_t base, const float (*now)[4]) {
    if (!g_mvc[0]) g_mvc[0] = calloc(MV_SLOTS, sizeof(PrevConstants)), g_mvc[1] = calloc(MV_SLOTS, sizeof(PrevConstants));
    PrevConstants *cur = g_mvc[g_mvc_cur], *old = g_mvc[g_mvc_cur ^ 1];
    uint64_t key = 0;
    uint32_t i = 0;
    if (g_mv_draws >= MV_SLOTS * 3 / 4) { /* frames without a read of the scene (its resolve left out while its shader
                                           * compiles, ~0.3 s each under Proton): start over, or the probe below finds
                                           * no free slot and never ends (a race frame has ~430 draws) */
        fprintf(stderr, "[mv] frame %u: %d scene draws and no resolve; started over\n", g_frame, g_mv_draws);
        for (i = 0; i < MV_SLOTS; i++) cur[i].key = 0;
        g_mv_draws = g_mv_matched = 0;
    }
    for (uint32_t occ = 0; occ < 64; occ++) { /* the next free occurrence of the key this frame */
        key = hash_bytes(&occ, 4, base) | 1;
        for (i = (uint32_t)(key % MV_SLOTS); cur[i].key && cur[i].key != key; i = (i + 1) % MV_SLOTS) {}
        if (!cur[i].key) break;
    }
    cur[i].key = key;
    memcpy(cur[i].c, now, sizeof cur[i].c);
    g_mv_draws++;
    for (uint32_t j = (uint32_t)(key % MV_SLOTS), n = 0; old[j].key && n < MV_SLOTS; j = (j + 1) % MV_SLOTS, n++)
        if (old[j].key == key) return g_mv_matched++, &old[j].c[0][0];
    return &now[0][0];
}

/* a new frame: this frame's constants become last frame's; the next jitter (Halton 2, 3: 16 points in a pixel) */
static void motion_frame(void) {
    static uint32_t n;
    if (g_mvc[0]) { /* the keys only (12 MB a frame whole): a lookup reads a slot's constants after its key matches, and
                     * a slot taken is written whole */
        g_mvc_cur ^= 1;
        for (int s = 0; s < MV_SLOTS; s++) g_mvc[g_mvc_cur][s].key = 0;
    }
    uint32_t k = n++ % 16 + 1;
    float h2 = 0, h3 = 0, f;
    uint32_t i;
    for (i = k, f = 0.5f; i; i /= 2, f /= 2) h2 += f * (i % 2);
    for (i = k, f = 1.0f / 3; i; i /= 3, f /= 3) h3 += f * (i % 3);
    g_jitter[0] = g_jitter_on ? h2 - 0.5f : 0, g_jitter[1] = g_jitter_on ? h3 - 0.5f : 0;
}

static void motion_target(Target *t) {
    if (t->mv) return;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(t->tex, &td);
    td.Format = DXGI_FORMAT_R16G16_FLOAT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &t->mv))) {
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)t->mv, NULL, &t->mv_rtv);
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t->mv, NULL, &t->mv_srv);
        static const float zero[4] = {0};
        ID3D11DeviceContext1_ClearRenderTargetView(g_ctx, t->mv_rtv, zero);
    }
}

static uint32_t g_present_w = 640, g_present_h = 480; /* the presented frame's guest size, last we saw */
static UINT g_present_hw = 640 * DEF_RENDERSCALE;    /* and its host width */

/* The HUD, menus and fades have no jitter and no motion of their own: rebuilt with the picture by DLSS or FSR 3, their
 * edges shimmered and the race clock smeared. So whatever is drawn without jitter after the last jittered draw goes into
 * a layer as well, at the size the upscaler makes the picture; it gets the picture without them, and the layer goes over
 * its result (temporal). The game's own surfaces get it all, as ever. A race draws its HUD on the frame, after the one
 * draw that brings the scene there; a menu with a car draws itself on the scene, before it. */
typedef struct {
    Surf clean; /* the surface without it */
    Surf layer; /* it alone: colours premultiplied, alpha what is left of the picture below (1 untouched, 0 covered) */
    int on;     /* there is some */
} Hud;
static Hud *g_hud, g_hud_menu; /* where the plain draws to the surface at g_hud_addr go as well; NULL: nowhere */
static uint32_t g_hud_addr;
static UINT g_out_w, g_out_h; /* the upscaler's output: the picture's size in the window, or the frame's if larger */

/* The game runs a frame or two ahead of the screen, so the scene's motion and depth are kept with the frame they
 * belong to: when a draw reads the scene target into another (the anti-aliasing resolve into the frame that will be
 * shown), both are copied off, under that target's address, for render_present to find */
typedef struct {
    uint32_t addr; /* the frame (colour target) they belong to; 0 free */
    uint32_t w, h; /* the scene's size, host pixels */
    ID3D11Texture2D *mv, *depth;
    ID3D11ShaderResourceView *mv_srv, *depth_srv;
    float jitter[2];
    uint32_t frame, nth; /* the vblank it was made in, and its number among the game's frames */
    Hud hud;
} Snapshot;
static Snapshot g_snaps[4];
static int g_snap_next;
static void snapshot_scene(uint32_t frame_addr) {
    if (!g_scene || !g_scene->mv || !g_scene_z || !g_mv_draws) return; /* later reads of the same scene (bloom): no */
    Snapshot *n = NULL;
    for (int i = 0; i < 4 && !n; i++)
        if (g_snaps[i].addr == frame_addr) n = &g_snaps[i];
    if (!n) n = &g_snaps[g_snap_next++ % 4];
    n->hud.on = 0;
    D3D11_TEXTURE2D_DESC md, dd;
    ID3D11Texture2D_GetDesc(g_scene->mv, &md);
    ID3D11Texture2D_GetDesc(g_scene_z->tex, &dd);
    if (n->mv && (n->w != md.Width || n->h != md.Height)) { /* resized: made again */
        ID3D11ShaderResourceView_Release(n->mv_srv), ID3D11Texture2D_Release(n->mv);
        ID3D11ShaderResourceView_Release(n->depth_srv), ID3D11Texture2D_Release(n->depth);
        n->mv = n->depth = NULL;
    }
    if (!n->mv) {
        md.BindFlags = dd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC zv = {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2D};
        zv.Texture2D.MipLevels = 1;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &md, NULL, &n->mv)) ||
            FAILED(ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &n->depth)))
            return;
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)n->mv, NULL, &n->mv_srv);
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)n->depth, &zv, &n->depth_srv);
        n->w = md.Width, n->h = md.Height;
    }
    if (dd.Width != md.Width || dd.Height != md.Height) return; /* a depth of another size: not this scene's */
    ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)n->mv, (ID3D11Resource *)g_scene->mv);
    ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)n->depth, (ID3D11Resource *)g_scene_z->tex);
    static uint32_t made;
    n->addr = frame_addr, n->jitter[0] = g_jitter[0], n->jitter[1] = g_jitter[1], n->frame = g_frame, n->nth = ++made;
    static int log = -1;
    if (log < 0) log = getenv("MVLOG") != NULL;
    if (log) fprintf(stderr, "[mv] frame %u: %d scene draws, %d matched last frame's; scene %ux%u\n", g_frame, g_mv_draws,
                     g_mv_matched, md.Width, md.Height);
    g_mv_draws = g_mv_matched = 0;
    motion_frame(); /* the scene is done: the next draws are the next frame's */
}

/* the motion and depth of the frame in target addr, or NULL */
static Snapshot *scene_of(uint32_t addr) {
    for (int i = 0; i < 4; i++)
        if (g_snaps[i].addr == addr && g_snaps[i].mv) return &g_snaps[i];
    return NULL;
}

/* colours went to addr, and to the layer `into` (NULL: none). A frame's layer that missed them is of an older picture: the
 * menus without a car use the buffers of the last scene, which showed again if it had never been (a minimised window) */
static void hud_only(uint32_t addr, const Hud *into) {
    Snapshot *n = scene_of(addr);
    if (n && into != &n->hud) n->hud.on = 0;
}

static void hud_cleared(uint32_t addr) { /* what it was drawn on is gone */
    if (g_hud && addr == g_hud_addr) g_hud->on = 0, g_hud = NULL;
    hud_only(addr, NULL);
}

/* before a draw of s into color: the HUD it goes to as well (NULL: none). The first copies the surface as it is so far.
 * One that reads a render target (rt_read) is made of the jittered scene, so part of the picture: the replay cameras'
 * depth of field, a dialog's blurred backdrop. After it, or one a layer cannot hold, the next starts over */
static Hud *hud_draw(const Surface *s, const Target *color, int mv, int rt_read) {
    if (mv) {
        g_hud = &g_hud_menu, g_hud->on = 0, g_hud_addr = color->addr;
        return NULL;
    }
    uint32_t rgb = g_k[KM(0x0358)] & 0x00010101, sf = g_k[KM(0x0344)], df = g_k[KM(0x0348)];
    if (!g_hud || !g_mv_on || g_supersampled || color->addr != g_hud_addr || !rgb) return NULL;
    int blends = blend_op(g_k[KM(0x0350)]) == D3D11_BLEND_OP_ADD && (sf <= 1 || (sf >= 0x300 && sf <= 0x303)) &&
                 (df <= 1 || df == 0x302 || df == 0x303); /* by nothing of the picture below */
    if (rt_read || rgb != 0x00010101 || (g_k[KM(0x0304)] && !blends) || g_k[KM(0x030C)] || (g_k[KM(0x032C)] && g_k[KM(0x0364)] != 0x207) ||
        color->w != g_present_w * s->aa_x || color->h != g_present_h * s->aa_y) {
        g_hud->on = 0;
        return NULL;
    }
    if (!g_hud->on) {
        surf(&g_hud->clean, color->hw, color->hh, SCREEN_FORMAT(color->hdr), D3D11_BIND_RENDER_TARGET);
        surf(&g_hud->layer, g_out_w, g_out_h, SCREEN_FORMAT(0), D3D11_BIND_RENDER_TARGET);
        if (!g_hud->clean.rtv || !g_hud->layer.rtv) return g_hud = NULL; /* no memory: the frame as it is, this time */
        static const float none[4] = {0, 0, 0, 1};
        ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)g_hud->clean.tex, (ID3D11Resource *)color->tex);
        ID3D11DeviceContext1_ClearRenderTargetView(g_ctx, g_hud->layer.rtv, none);
        g_hud->on = 1;
    }
    return g_hud;
}

/* the draw just made brought the scene into the frame in color, `unit` reading it: what comes next is the HUD (split
 * screen's scene has no jittered draws, so no layer) */
static void hud_frame(const Target *color, int unit, UINT indices) {
    Snapshot *n = g_hud == &g_hud_menu ? scene_of(color->addr) : NULL;
    if (n && g_hud->on) { /* a menu on the scene came along: again, from the scene without it */
        surf(&n->hud.clean, color->hw, color->hh, SCREEN_FORMAT(color->hdr), D3D11_BIND_RENDER_TARGET);
        if (n->hud.clean.rtv) {
            ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 1, &n->hud.clean.rtv, NULL);
            ID3D11DeviceContext1_PSSetShaderResources(g_ctx, unit, 1, &g_hud_menu.clean.srv);
            ID3D11DeviceContext1_DrawIndexed(g_ctx, indices, 0, 0);
            Surf layer = n->hud.layer;
            n->hud.layer = g_hud_menu.layer, g_hud_menu.layer = layer, n->hud.on = 1;
        }
    }
    g_hud = n ? &n->hud : NULL, g_hud_addr = color->addr;
}

/* ULTRAWIDE: the game draws its 2D (HUD, menus, dialogs, loading screens) in 640 columns meant for 16:9; on a wide
 * screen target it goes into the middle 16:9, as wide as it was meant. Except post-processing (a draw reading a render
 * target over all of its clip: the frame's composite, bloom, a dialog's blurred backdrop) and full-width fills (a draw
 * over the whole width whose vertices differ only in position: fades, darkening, the menus' bars), which span the
 * screen. The shader tells which positions are 2D: w 1, or 0 as the text's program leaves it (perspective draws with
 * the depth test off, the sky, are not); a draw clipped to part of the screen (the HUD's track map, a 3D view of its
 * own) is squeezed whole (*all).
 * Returns the factor positions are squeezed by across. */
static float ui_squeeze(const Draw *d, const Target *color, int rt_read, int *all) {
    const Surface *s = &d->surf;
    *all = 0;
    if (!color->wide) return 1;
    if (g_k[KM(0x030C)]) g_wide3d_frame = g_frame; /* MENU SIDES: this frame has 3D across the screen */
    if (g_k[KM(0x030C)]) { /* the depth test on: 3D, as wide as the screen, but for a race's view of its own in part
                            * of the width, the rear-view mirror: its camera is not widened (hle_forza.c), so it is
                            * squeezed whole to its 16:9 shape, else its cars came out twice as wide at 32:9. Only
                            * the anti-aliased scene's: the mirror's light pass, drawn first into a corner of a plain
                            * target, stays where the mirror's draws look it up (their texture coordinates come from
                            * their unsqueezed positions); squeezed too, the mirror's road was split down the middle */
        if (!forza_race_view() || s->aa_x < 2 || s->clip_w * s->aa_x >= color->w) return 1;
        *all = 1;
        return 1 / g_widen;
    }
    float p[4], q[4], x0 = 1e30f, x1 = -1e30f;
    int same = d->nindices <= 64; /* a fill is a quad or few; a bigger flat-coloured draw was compared vertex by vertex */
    for (uint32_t i = 1; i < d->nindices && same; i++)
        for (int a = 1; a < 16 && same; a++)
            pgraph_attr(d, d->indices[0], a, p), pgraph_attr(d, d->indices[i], a, q), same = !memcmp(p, q, sizeof p);
    if (rt_read || same) {
        for (uint32_t i = 0; i < d->nindices; i++) pgraph_attr(d, d->indices[i], 0, p), x0 = p[0] < x0 ? p[0] : x0, x1 = p[0] > x1 ? p[0] : x1;
        /* the clip in the draw's own coordinates: a front-end draw's (ui_w, VIDEOMODE 720 / 1080) are 480-line */
        float c0 = s->ui_w ? s->clip_x * 640.0f / pgraph_hd_width() : (float)s->clip_x, c1 = s->ui_w ? (float)s->ui_w : c0 + s->clip_w;
        if (x0 <= c0 + 1 && x1 >= c1 - 1) return 1; /* within a pixel: a popup's backdrop is -0.5..639.5 */
    }
    *all = s->clip_w * s->aa_x < color->w || s->clip_h * s->aa_y < color->h;
    return 1 / g_widen;
}

/* ULTRAWIDE in a race and its replay: the HUD goes to the screen's sides. A squeezed draw whose middle is in the left third of the
 * 640 columns keeps its distance from the left edge, in the right third from the right edge, else stays in the
 * middle 16:9 (so do menus, and the pause menu over a race). Where a draw lands is its program's position, run here
 * for its vertices; the track map (squeezed whole, *all) goes by its viewport. Returns 0 left, 0.5 middle, 1 right.
 * w: the screen's width in the draw's units. */
static float hud_side(const Draw *d, int all, float w) {
    const Surface *s = &d->surf;
    if (!forza_race_view()) return 0.5f;
    float x0 = 1e30f, x1 = -1e30f, p[4], v[16][4];
    if (all) {
        float k = s->ui_w ? 640.0f / pgraph_hd_width() : 1;
        x0 = s->clip_x * k, x1 = x0 + s->clip_w * k;
    } else { /* 8 vertices spread over the draw (a string's first and last glyphs among them): thirds are coarse,
              * and every vertex of every depth-test-off draw (the sky, glare, smoke) took ~20% of the GPU thread */
        uint32_t n = d->nindices < 8 ? d->nindices : 8;
        for (uint32_t k = 0; k < n; k++) {
            uint32_t i = n > 1 ? (uint32_t)((uint64_t)k * (d->nindices - 1) / (n - 1)) : 0;
            for (int a = 0; a < 16; a++) pgraph_attr(d, d->indices[i], a, v[a]);
            if (d->program) vsh_position(d->program, d->program_start, d->constants, (const float(*)[4])v, p);
            else memcpy(p, v[0], sizeof p);
            if (!k && d->program && p[3] != 1 && p[3] != 0 && !isinf(p[3]))
                return 0.5f; /* not 2D: the shader leaves it be (w 1, or 0 as the text's program leaves it) */
            x0 = p[0] < x0 ? p[0] : x0, x1 = p[0] > x1 ? p[0] : x1;
        }
    }
    float m = (x0 + x1) / 2;
    return m < w / 3 ? 0 : m > w * 2 / 3 ? 1 : 0.5f;
}

/* A draw's vertices into g_vring, read by the vertex shader (shaders.c vfetch), and in k where each attribute is: the
 * arrays' own bytes over the vertices the indices span, ranges that overlap (an interleaved buffer) copied once, each
 * at its guest address's offset in a dword; or the decoded vertices, sixteen float4 attributes each. A race frame
 * decoded ~240,000 vertices into 61 MB this way replaces. */
static void vertex_upload(const Draw *d, Constants *k) {
    UINT at;
    if (d->verts) {
        UINT bytes = d->nverts * (UINT)sizeof(Vertex);
        memcpy(ring_map(&g_vring, D3D11_BIND_SHADER_RESOURCE, bytes, 16, &at), d->verts, bytes);
        ring_unmap(&g_vring);
        for (uint32_t a = 0; a < 16; a++)
            k->va[a][0] = 2 | 4 << 4, k->va[a][1] = sizeof(Vertex), k->va[a][2] = at + 16 * a; /* float, 4 */
        return;
    }
    uint32_t lo[16], hi[16], grp[16], at_of[16], ng = 0, total = 0, order[16], n = 0;
    for (uint32_t a = 0; a < 16; a++) {
        uint32_t fmt = d->arr[a].fmt, type = fmt & 15, size = (fmt >> 4) & 15, stride = fmt >> 8;
        k->va[a][0] = fmt & 0xFF, k->va[a][1] = stride;
        if (!size) {
            memcpy(k->vk[a], d->konst[a], sizeof k->vk[a]);
            continue;
        }
        uint32_t bytes = type == 2 ? 4 * size : type == 1 || type == 5 ? 2 * size : type == 6 ? 4 : size;
        lo[a] = d->arr[a].addr + d->vmin * stride, hi[a] = d->arr[a].addr + d->vmax * stride + bytes;
        uint32_t j = n++;
        for (; j && lo[order[j - 1]] > lo[a]; j--) order[j] = order[j - 1]; /* by where their bytes start */
        order[j] = a;
    }
    uint32_t glo[16], ghi[16];
    for (uint32_t i = 0; i < n; i++) { /* overlapping ranges merge */
        uint32_t a = order[i];
        if (ng && lo[a] <= ghi[ng - 1]) ghi[ng - 1] = hi[a] > ghi[ng - 1] ? hi[a] : ghi[ng - 1];
        else glo[ng] = lo[a], ghi[ng++] = hi[a];
        grp[a] = ng - 1;
    }
    for (uint32_t g = 0; g < ng; g++) total = ((total + 15) & ~15u) + (glo[g] & 3), at_of[g] = total, total += ghi[g] - glo[g];
    uint8_t *dst = ring_map(&g_vring, D3D11_BIND_SHADER_RESOURCE, total ? total : 4, 16, &at);
    for (uint32_t g = 0; g < ng; g++) memcpy(dst + at_of[g], g_mem + glo[g], ghi[g] - glo[g]);
    ring_unmap(&g_vring);
    for (uint32_t i = 0; i < n; i++) { /* vertex 0's byte; vmin's and up are in the ring */
        uint32_t a = order[i];
        k->va[a][2] = at + at_of[grp[a]] + d->arr[a].addr - glo[grp[a]];
    }
}

static ID3D11ShaderResourceView *depth_bytes(const Target *z, const Surface *s);

/* HDR: which of a draw's light past white is kept (psh_generate's mode). All of a race's or menu's scene is drawn on the
 * anti-aliased surface, twice as wide, and one draw without the depth test brings it from there to the frame, with the
 * glow. The rest is cut off at white, as on the Xbox, in what it draws and in what it reads of those surfaces: the light
 * and shadows the scene is lit from, the glow (made from the scene, it is as strong as ever), the HUD */
static int hdr_mode(const Draw *d, const Target *color) {
    const Surface *s = &d->surf;
    int mode = color->hdr && s->aa_x >= 2 ? PS_SCENE : 0;
    for (int t = 0; t < 4 && g_hdr; t++) {
        Target *from = d->tex[t].enabled ? texture_target(&d->tex[t]) : NULL;
        if (!from || !from->hdr) continue;
        if (color->hdr && s->aa_x < 2 && !g_k[KM(0x030C)] && from->w == s->width * 2) return PS_FRAME;
        mode |= PS_READ;
    }
    return mode;
}

void render_draw(const Draw *d) {
    static char src[65536];
    const Surface *s = &d->surf;
    Target *color = target(s->color_addr, s->width, s->height, 0);
    Target *depth = s->zeta_addr ? target(s->zeta_addr, s->width, s->height, 1) : NULL;
    if (depth && depth->w == s->width && depth->h == s->height && (color->w > s->width || color->h > s->height)) {
        /* D3D draws nothing with a depth smaller than the colour target, which kept the size of a bigger surface that used
         * its address before (targets only grow): one of this surface's size takes its place, and it waits (#26: a car's
         * new icon came out grey, with no car). Split screen draws half the screen's height into the screen's own surface,
         * then all of it, every frame. A screen drawn with the anti-aliased depth (twice as wide) is the game's own and stays */
        Target *big = color, *own = find_target(s->color_addr, WAITING);
        big->depth = WAITING;
        if (own && own->w == s->width && own->h == s->height) own->depth = 0, color = own;
        else {
            if (own) release_target(own);
            color = target(s->color_addr, s->width, s->height, 0);
            fprintf(stderr, "[render] target %08X: a %ux%u one besides the %ux%u one\n", s->color_addr, s->width, s->height,
                    big->w, big->h);
        }
        /* what was drawn so far (the icon's background), its corner */
        float xs = (float)color->hw / color->w;
        D3D11_VIEWPORT whole = {0, 0, big->w * xs, (float)big->hh, 0, 1};
        D3D11_BOX corner = {0, 0, 0, color->hw, color->hh, 1};
        if (big->hdr != color->hdr || whole.Width != (float)big->hw) blit(color->tex, &whole, big->srv, 0);
        else ID3D11DeviceContext1_CopySubresourceRegion(g_ctx, (ID3D11Resource *)color->tex, 0, 0, 0, 0, (ID3D11Resource *)big->tex, 0, &corner);
    }

    /* not a view half the screen's height, split screen's: the upper one's surface ends short of the frame's size, and with
     * the lower one's motion alone the upscalers broke the upper picture up. Without either the frame gets FSR 1 */
    int mv = g_mv_on && !g_supersampled && depth && g_k[KM(0x030C)] && s->width / s->aa_x >= g_present_w &&
             s->height / s->aa_y >= g_present_h && s->clip_h * 2 > g_present_h;

    /* shaders: the vertex shader is written for its attributes' formats and where they lie, so the vertices go first */
    static Constants k;
    vertex_upload(d, &k);
    uint32_t vf[16] = {0}, in = d->program ? vsh_inputs(d->program, d->program_start) : VSH_FIXED_INPUTS;
    for (int a = 0; a < 16; a++) /* only those it reads: the others' formats would make keys (not shaders) of their own */
        if (in >> a & 1 && k.va[a][0] & 0xF0) vf[a] = k.va[a][0] | ((k.va[a][1] | k.va[a][2]) & 3 ? 0 : VF_ALIGNED);
    int wait = !forza_throwaway_view(); /* else a new shader compiles on a worker and the draw waits a frame or few */
    uint64_t vkey = d->program ? vsh_key(d->program, d->program_start) : ~0ull;
    void **vs = keyed(0, hash_bytes(vf, sizeof vf, vkey) ^ (mv ? 0x4D56000000000000ull : 0)); /* "MV": with motion */
    if (!*vs) {
        if (d->program) vsh_generate(d->program, d->program_start, vf, src, sizeof src, mv);
        else vsh_fixed(vf, src, sizeof src, mv);
        *vs = shader(src, 0, wait);
        warm_keep_vs(d, vf, mv, src);
    } else if (IS_PENDING(*vs)) *vs = finished(*vs, wait);
    int hdr = hdr_mode(d, color), mode = (mv ? PS_MOTION : 0) | hdr;
    void **ps = keyed(1, psh_key(g_k) ^ (mv ? 0x4D56000000000000ull : 0) ^ hdr * 0x48440000ull);
    if (!*ps) {
        psh_generate(g_k, src, sizeof src, mode);
        *ps = shader(src, 1, wait);
        warm_keep_ps(g_k, mode, src);
    } else if (IS_PENDING(*ps)) *ps = finished(*ps, wait);
    if (IS_PENDING(*vs) || IS_PENDING(*ps)) return;
    color->sw = s->width, color->sh = s->height, color->mem_valid = color->rewritten = 0; /* its picture is on the host again */
    if (depth && g_k[KM(0x030C)] && g_k[KM(0x035C)]) depth->rewritten = 0; /* the depth test and its writing are on */

    /* constants */
    memcpy(k.c, d->constants, sizeof k.c);
    uint32_t clip_max = g_k[KM(0x0398)];
    float zmax;
    memcpy(&zmax, &clip_max, 4);
    /* programs emit screen coordinates in non-anti-aliased pixels; the hardware applies the AA scale */
    k.surf[0] = s->ui_w ? (float)s->ui_w : (float)s->width / s->aa_x;
    k.surf[1] = s->ui_h ? (float)s->ui_h : (float)s->height / s->aa_y;
    k.surf[2] = zmax > 0 ? 1.0f / zmax : 1.0f / 16777215.0f;
    k.surf[3] = (float)((g_k[KM(0x0290)] >> 16) & g_wbuf); /* w-buffered: depth is w (shaders.c) */
    for (int i = 0; i < 8; i++) {
        argb4(g_k[KM(0x0A60) + i], k.factor0[i]);
        argb4(g_k[KM(0x0A80) + i], k.factor1[i]);
    }
    argb4(g_k[KM(0x02A8)], k.fogcolor);
    k.alpharef[0] = (float)(g_k[KM(0x0340)] & 0xFF);
    if (k.surf[3] > 0 && g_k[KM(0x0338)]) { /* w-buffered with polygon offset: the pixel shader adds it (it writes depth) */
        float factor, bias;
        memcpy(&factor, &g_k[KM(0x0384)], 4), memcpy(&bias, &g_k[KM(0x0388)], 4);
        k.alpharef[1] = factor * RENDER_SCALE, k.alpharef[2] = bias * k.surf[2]; /* GL's sign, as the rasterizer's */
    } else k.alpharef[1] = k.alpharef[2] = 0;
    argb4(g_k[KM(0x1E20)], k.final0);
    argb4(g_k[KM(0x1E24)], k.final1);

    ID3D11ShaderResourceView *srv[4];
    ID3D11SamplerState *smp[4];
    int rt_read = 0; /* a unit samples a render target */
    for (int t = 0; t < 4; t++) {
        float sc[2] = {1, 1}, u = s->ui_w ? 0 : -1, p[4];
        TexDesc tx = d->tex[t];
        for (uint32_t i = 0; s->ui_w && tx.enabled && d->nindices <= 6 && i < d->nindices; i++)
            pgraph_attr(d, d->indices[i], 9 + t, p), u = p[0] > u ? p[0] : u;
        if (tx.enabled && depth && !depth->rewritten && tx.addr == s->zeta_addr && ((tx.format >> 8) & 0xFF) == 0x12) {
            /* its own depth buffer, read as a colour (LIN_A8R8G8B8): the depth of field's focus. Before texture(), which
             * may know a colour target here: a dialog's backdrop uses the depth buffer's memory */
            srv[t] = depth_bytes(depth, s), sc[0] = 1.0f / s->width, sc[1] = 1.0f / s->height;
            tx.filter = (tx.filter & ~0x0FFF0000u) | 0x01010000; /* nearest: the bytes of one number do not blend */
        } else srv[t] = tx.enabled ? texture(&tx, t, sc, u) : g_dummy_srv;
        if (tx.enabled && texture_target(&tx)) rt_read = 1;
        smp[t] = sampler(&tx);
        k.texscale[t][0] = sc[0];
        k.texscale[t][1] = sc[1];
        k.texscale[t][2] = (float)RENDER_SCALE; /* host texels a guest texel of a rendered texture spans (shadow maps) */
        k.texscale[t][3] = (float)g_shadows; /* above 0: shadow maps get SHADOW QUALITY's smooth edge */
    }
    int all;
    float sw = s->ui_w ? 640 : color->w / (float)s->aa_x; /* the screen's width in the draw's (non-AA) pixels */
    k.ui[0] = ui_squeeze(d, color, rt_read, &all);
    float side = k.ui[0] != 1 ? hud_side(d, all, sw) : 0.5f;
    k.ui[1] = side * sw; /* squeezed about the screen's middle, or the HUD's side */
    k.ui[2] = (float)all;
    k.ui[3] = s->aa_x < 2;
    if (all) k.surf[0] = sw; /* positions over the screen's viewport (below) */
    int scene = -1; /* the unit that reads the scene, of a draw into a frame */
    for (int t = 0; t < 4 && g_mv_on && g_scene && color != g_scene && color->screen; t++)
        if (srv[t] == g_scene->srv) { /* the scene, resolved into a frame: its motion goes with that frame (a dialog's
                                       * blurred backdrop reads it before, into a surface never shown) */
            snapshot_scene(color->addr), scene = t;
            break;
        }
    for (int t = 0; t < 4; t++) /* a target cannot be bound for reading and writing at once: a colour target is read
                                 * from a copy (the paint jobs draw over what they read, #28), a depth one not at all */
        if (srv[t] == color->srv) srv[t] = target_copy(color, color->w, color->h, t);
        else if (depth && srv[t] == depth->srv) {
            static int warned;
            if (!warned++) fprintf(stderr, "[render] draw samples its own render target; unit unbound\n");
            srv[t] = dummy(tex_kind(d->tex[t].format));
        }
    ID3D11Buffer *cbs[2] = {g_cb, g_cbp};
    UINT cb_first[2] = {0, 0}, cb_num[2] = {(sizeof k + 255) / 256 * 16, 0}; /* in constants, multiples of 16 */
    if (g_kring_ok) cb_first[0] = ring_put(&g_kring, D3D11_BIND_CONSTANT_BUFFER, &k, sizeof k, 256) / 16, cbs[0] = g_kring.buf;
    else upload(&g_cb, &(UINT){4096}, D3D11_BIND_CONSTANT_BUFFER, &k, sizeof k);
    static struct {
        float cp[192][4], jitter[4];
    } p;
    cb_num[1] = (sizeof p + 255) / 256 * 16;
    if (mv) { /* last frame's constants for this draw, and the jitter in clip units */
        uint32_t first[8] = {d->nverts, d->nindices, d->topology};
        pgraph_attr(d, d->indices[0], 0, (float *)(first + 3)); /* the first vertex's position */
        uint64_t base = hash_bytes(first, sizeof first, vkey);
        memcpy(p.cp, prev_constants(base, (const float(*)[4])k.c), sizeof p.cp);
        p.jitter[0] = 2 * g_jitter[0] / g_present_hw;
        p.jitter[1] = -2 * g_jitter[1] / (g_present_h * RENDER_SCALE);
        static UINT cbp_size;
        upload(&g_cbp, &cbp_size, D3D11_BIND_CONSTANT_BUFFER, &p, sizeof p);
        cbs[1] = g_cbp;
        motion_target(color);
        g_scene = color, g_scene_z = depth;
    }

    Hud *hud = hud_draw(s, color, mv, rt_read);
    if (g_k[KM(0x0358)] & 0x00010101) hud_only(color->addr, hud);

    /* geometry */
    UINT ioff = ring_put(&g_iring, D3D11_BIND_INDEX_BUFFER, d->indices, d->nindices * 4, 4);

    /* pipeline */
    ID3D11RenderTargetView *rtvs[2] = {color->rtv, mv ? color->mv_rtv : NULL};
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, mv && color->mv_rtv ? 2 : 1, rtvs, depth ? depth->dsv : NULL);
    float xs = (float)color->hw / color->w; /* host pixels per guest pixel across */
    /* a draw squeezed whole goes past its clip's viewport, which D3D would cut it to: it gets the screen's */
    D3D11_VIEWPORT vp = {0, 0, all ? (float)color->hw : s->width * xs, (float)(s->height * RENDER_SCALE), 0, 1};
    ID3D11DeviceContext1_RSSetViewports(g_ctx, 1, &vp);
    float cx = color->hw * side, sx0 = s->clip_x * s->aa_x * xs, sx1 = s->width * xs; /* a squeezed draw's clip is too */
    if (k.ui[0] != 1) sx0 = cx + (sx0 - cx) * k.ui[0], sx1 = cx + (sx1 - cx) * k.ui[0];
    D3D11_RECT sc = {(LONG)sx0, (LONG)(s->clip_y * s->aa_y * RENDER_SCALE), (LONG)sx1, (LONG)(s->height * RENDER_SCALE)};
    ID3D11DeviceContext1_RSSetScissorRects(g_ctx, 1, &sc);
    apply_states(mv, 0);
    ID3D11DeviceContext1_IASetInputLayout(g_ctx, NULL); /* the vertex shader reads g_vring */
    ID3D11DeviceContext1_VSSetShaderResources(g_ctx, 0, 1, &g_vring.srv);
    ID3D11DeviceContext1_IASetIndexBuffer(g_ctx, g_iring.buf, DXGI_FORMAT_R32_UINT, ioff);
    static const D3D11_PRIMITIVE_TOPOLOGY topo[3] = {D3D11_PRIMITIVE_TOPOLOGY_POINTLIST, D3D11_PRIMITIVE_TOPOLOGY_LINELIST,
                                                     D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST};
    ID3D11DeviceContext1_IASetPrimitiveTopology(g_ctx, topo[d->topology]);
    ID3D11DeviceContext1_VSSetShader(g_ctx, *vs, NULL, 0);
    ID3D11DeviceContext1_VSSetConstantBuffers1(g_ctx, 0, mv ? 2 : 1, cbs, g_kring_ok ? cb_first : NULL, g_kring_ok ? cb_num : NULL);
    ID3D11DeviceContext1_PSSetShader(g_ctx, *ps, NULL, 0);
    ID3D11DeviceContext1_PSSetConstantBuffers1(g_ctx, 0, 1, cbs, g_kring_ok ? cb_first : NULL, g_kring_ok ? cb_num : NULL);
    ID3D11DeviceContext1_PSSetShaderResources(g_ctx, 0, 4, srv);
    ID3D11DeviceContext1_PSSetSamplers(g_ctx, 0, 4, smp);
    ID3D11DeviceContext1_DrawIndexed(g_ctx, d->nindices, 0, 0);
    if (scene >= 0 && d->nindices == 3 && !g_k[KM(0x0304)] && !g_k[KM(0x030C)] && s->width == color->w && s->height == color->h)
        hud_frame(color, scene, d->nindices); /* one triangle over all of the frame */
    else if (hud) { /* the same into the layer, by its size */
        float kx = (float)hud->layer.w / color->hw, ky = (float)hud->layer.h / color->hh;
        vp.Width *= kx, vp.Height *= ky;
        sc = (D3D11_RECT){(LONG)roundf(sc.left * kx), (LONG)roundf(sc.top * ky), (LONG)roundf(sc.right * kx), (LONG)roundf(sc.bottom * ky)};
        ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 1, &hud->layer.rtv, NULL);
        ID3D11DeviceContext1_RSSetViewports(g_ctx, 1, &vp);
        ID3D11DeviceContext1_RSSetScissorRects(g_ctx, 1, &sc);
        apply_states(0, 1);
        ID3D11DeviceContext1_DrawIndexed(g_ctx, d->nindices, 0, 0);
    }
    /* unbind so the next draw may render into a target this one sampled */
    ID3D11ShaderResourceView *none[4] = {0};
    ID3D11DeviceContext1_PSSetShaderResources(g_ctx, 0, 4, none);
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
}

/* ---------------- video overlay ---------------- */

static struct {
    int on;
    uint32_t addr, w, h, pitch, format;
    int dst[4];
    int key_on;
    uint32_t key;
} g_ov;

static void render_overlay_(int enable, uint32_t addr, uint32_t w, uint32_t h, uint32_t pitch, uint32_t format, const int *dst,
                    int key_on, uint32_t key) {
    if (getenv("OVLOG") && (enable != g_ov.on || (addr && (addr != g_ov.addr || key_on != g_ov.key_on))))
        fprintf(stderr, "[overlay] %s addr %08X %ux%u key %d %08X dst %d,%d-%d,%d\n", enable ? "on" : "off", addr, w, h,
                key_on, key, dst ? dst[0] : -1, dst ? dst[1] : -1, dst ? dst[2] : -1, dst ? dst[3] : -1);
    g_ov.on = enable;
    if (!addr) return; /* EnableOverlay: keep the last surface */
    g_ov.addr = addr, g_ov.w = w, g_ov.h = h, g_ov.pitch = pitch, g_ov.format = format;
    if (dst) memcpy(g_ov.dst, dst, sizeof g_ov.dst);
    else memset(g_ov.dst, 0, sizeof g_ov.dst); /* none: the whole frame, 640x480 or the game's HD mode */
    g_ov.key_on = key_on, g_ov.key = key;
}
void render_overlay(int enable, uint32_t addr, uint32_t w, uint32_t h, uint32_t pitch, uint32_t format, const int *dst,
                    int key_on, uint32_t key) { /* other threads' way in: with the GPU lock */
    gpu_enter();
    render_overlay_(enable, addr, w, h, pitch, format, dst, key_on, key);
    gpu_leave();
}

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* draw the overlay surface (YUY2, or UYVY for format 0x25) into its destination rectangle on the back buffer. With a
 * colour key, like the scanout hardware it shows only where the framebuffer `fb` holds the key colour. */
static void composite_overlay(ID3D11Texture2D *back, ID3D11ShaderResourceView *fb) {
    static ID3D11Texture2D *tex;
    static ID3D11ShaderResourceView *srv;
    static uint32_t tw, th;
    static ID3D11VertexShader *vs;
    static ID3D11PixelShader *ps;
    static ID3D11SamplerState *smp;
    if (!g_ov.on || !g_ov.addr || g_ov.w > 2048 || g_ov.h > 2048) return;
    ID3D11ShaderResourceView *video = video_for(g_ov.addr); /* an upscaled cutscene frame (video.c) */
    if (!vs) {
        ID3DBlob *b = compile("void main(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) {"
                              " uv = float2((id << 1) & 2, id & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }",
                              "vs_5_0");
        ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs);
        ID3D10Blob_Release(b);
        b = compile("Texture2D t : register(t0); Texture2D fb : register(t1); SamplerState s : register(s0);"
                    " cbuffer K : register(b0) { float4 key; };" /* rgb; w > 0: keyed */
                    " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
                    "  if (key.w > 0 && any(abs(fb.Load(int3(pos.xy, 0)).rgb - key.rgb) > 0.5 / 255)) discard;"
                    "  return t.Sample(s, uv); }",
                    "ps_5_0");
        ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps);
        ID3D10Blob_Release(b);
        D3D11_SAMPLER_DESC sd = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                                 D3D11_TEXTURE_ADDRESS_CLAMP};
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11Device_CreateSamplerState(g_dev, &sd, &smp);
    }
    if (!tex || tw != g_ov.w || th != g_ov.h) {
        if (tex) ID3D11ShaderResourceView_Release(srv), ID3D11Texture2D_Release(tex);
        D3D11_TEXTURE2D_DESC td = {g_ov.w, g_ov.h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DYNAMIC,
                                   D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0};
        ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &tex);
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &srv);
        tw = g_ov.w, th = g_ov.h;
    }
    if (video) goto draw;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    int uyvy = g_ov.format == 0x25;
    for (uint32_t y = 0; y < g_ov.h; y++) {
        const uint8_t *src = g_mem + g_ov.addr + y * g_ov.pitch;
        uint8_t *dst = (uint8_t *)m.pData + y * m.RowPitch;
        for (uint32_t x = 0; x + 1 < g_ov.w; x += 2, src += 4) {
            int y0 = uyvy ? src[1] : src[0], u = uyvy ? src[0] : src[1], y1 = uyvy ? src[3] : src[2], v = uyvy ? src[2] : src[3];
            int d = u - 128, e = v - 128;
            for (int k = 0; k < 2; k++) { /* BT.601 */
                int cc = (k ? y1 : y0) - 16;
                uint8_t *p = dst + 4 * (x + k);
                p[2] = clamp8((298 * cc + 409 * e + 128) >> 8);
                p[1] = clamp8((298 * cc - 100 * d - 208 * e + 128) >> 8);
                p[0] = clamp8((298 * cc + 516 * d + 128) >> 8);
                p[3] = 255;
            }
        }
    }
    ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)tex, 0);

draw:;
    ID3D11RenderTargetView *rtv;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)back, NULL, &rtv))) return;
    /* the movie player places the overlay in 640x480 screen space even in Forza's HD modes (VIDEOMODE): scale it to
     * the frame; no destination rectangle means the whole frame */
    D3D11_TEXTURE2D_DESC bd;
    ID3D11Texture2D_GetDesc(back, &bd);
    float sx = bd.Width / 640.0f / g_widen, sy = bd.Height / 480.0f, x0 = (bd.Width - 640 * sx) / 2; /* ULTRAWIDE: the middle 16:9 */
    D3D11_VIEWPORT vp = {x0 + g_ov.dst[0] * sx, g_ov.dst[1] * sy, (g_ov.dst[2] - g_ov.dst[0]) * sx,
                         (g_ov.dst[3] - g_ov.dst[1]) * sy, 0, 1};
    if (g_ov.dst[2] <= g_ov.dst[0]) vp.TopLeftX = x0, vp.TopLeftY = 0, vp.Width = 640 * sx, vp.Height = (float)bd.Height;
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    ID3D11DeviceContext1_OMSetBlendState(g_ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext1_OMSetDepthStencilState(g_ctx, NULL, 0);
    ID3D11DeviceContext1_RSSetState(g_ctx, NULL);
    ID3D11DeviceContext1_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext1_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext1_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext1_VSSetShader(g_ctx, vs, NULL, 0);
    ID3D11DeviceContext1_PSSetShader(g_ctx, ps, NULL, 0);
    static ID3D11Buffer *kb;
    float key[4] = {((g_ov.key >> 16) & 0xFF) / 255.0f, ((g_ov.key >> 8) & 0xFF) / 255.0f, (g_ov.key & 0xFF) / 255.0f,
                    g_ov.key_on && fb ? 1.0f : 0.0f};
    static UINT kb_size;
    upload(&kb, &kb_size, D3D11_BIND_CONSTANT_BUFFER, key, sizeof key);
    ID3D11DeviceContext1_PSSetConstantBuffers(g_ctx, 0, 1, &kb);
    ID3D11ShaderResourceView *srvs[2] = {video ? video : srv, fb};
    ID3D11DeviceContext1_PSSetShaderResources(g_ctx, 0, 2, srvs);
    ID3D11DeviceContext1_PSSetSamplers(g_ctx, 0, 1, &smp);
    ID3D11DeviceContext1_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView *none[2] = {0};
    ID3D11DeviceContext1_PSSetShaderResources(g_ctx, 0, 2, none);
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    ID3D11RenderTargetView_Release(rtv);
}

/* SCREENSHOT=<n>: write the n-th presented frame to build/frame.bmp, and every colour target to build/rt_*.bmp (as
 * does creating build/targets.now, any time) */
static void screenshot(ID3D11Texture2D *tex, const char *path) {
    D3D11_TEXTURE2D_DESC td;
    if (!(tex = in_8bit(tex))) return;
    ID3D11Texture2D_GetDesc(tex, &td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0; /* the upscaler's output is shared with D3D12, which a staging copy cannot be */
    ID3D11Texture2D *staging;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &staging))) {
        ID3D11Texture2D_Release(tex);
        return;
    }
    ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)staging, (ID3D11Resource *)tex);
    ID3D11Texture2D_Release(tex);
    D3D11_MAPPED_SUBRESOURCE m;
    FILE *f = fopen(path, "wb");
    if (f && SUCCEEDED(ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m))) {
        uint32_t w = td.Width, h = td.Height, size = w * h * 4;
        BITMAPFILEHEADER fh = {0x4D42, sizeof fh + sizeof(BITMAPINFOHEADER) + size, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER)};
        BITMAPINFOHEADER ih = {sizeof ih, (LONG)w, -(LONG)h, 1, 32, BI_RGB};
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        for (uint32_t y = 0; y < h; y++) fwrite((uint8_t *)m.pData + y * m.RowPitch, 4, w, f);
        ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)staging, 0);
        fprintf(stderr, "[render] saved %s (%ux%u)\n", path, w, h);
    }
    if (f) fclose(f);
    ID3D11Texture2D_Release(staging);
}

/* ---------------- presentation passes ---------------- */

static ID3D11PixelShader *pixel_shader(const char *src) {
    ID3DBlob *b = compile(src, "ps_5_0");
    ID3D11PixelShader *ps = NULL;
    ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps);
    ID3D10Blob_Release(b);
    return ps;
}

/* draw a triangle covering `vp` of `rtv` (uv 0..1 across it) with pixel shader `ps` reading `src`; `cb` (16 floats)
 * goes to b0; `over`: 1 blend premultiplied alpha over what is there, 2 keep the brighter of the two (each channel),
 * 3 a HUD's layer (Hud) */
static void pass(ID3D11RenderTargetView *rtv, const D3D11_VIEWPORT *vp, ID3D11PixelShader *ps,
                 ID3D11ShaderResourceView *src, const float *cb, int over) {
    static ID3D11VertexShader *vs;
    static ID3D11SamplerState *smp;
    static ID3D11BlendState *premul, *lighten, *layer;
    static ID3D11Buffer *cbuf;
    static UINT cbuf_size;
    if (!vs) {
        ID3DBlob *b = compile("void main(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) {"
                              " uv = float2((id << 1) & 2, id & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }",
                              "vs_5_0");
        ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs);
        ID3D10Blob_Release(b);
        D3D11_SAMPLER_DESC sd = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                                 D3D11_TEXTURE_ADDRESS_CLAMP};
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11Device_CreateSamplerState(g_dev, &sd, &smp);
        D3D11_BLEND_DESC d = {0};
        d.RenderTarget[0] = (D3D11_RENDER_TARGET_BLEND_DESC){TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                                                            D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                                                            D3D11_COLOR_WRITE_ENABLE_ALL};
        ID3D11Device_CreateBlendState(g_dev, &d, &premul);
        d.RenderTarget[0] = (D3D11_RENDER_TARGET_BLEND_DESC){TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX,
                                                            D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX,
                                                            D3D11_COLOR_WRITE_ENABLE_ALL};
        ID3D11Device_CreateBlendState(g_dev, &d, &lighten);
        d.RenderTarget[0] = (D3D11_RENDER_TARGET_BLEND_DESC){TRUE, D3D11_BLEND_ONE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                                                            D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
                                                            D3D11_COLOR_WRITE_ENABLE_ALL};
        ID3D11Device_CreateBlendState(g_dev, &d, &layer);
    }
    if (cb) {
        upload(&cbuf, &cbuf_size, D3D11_BIND_CONSTANT_BUFFER, cb, 16 * sizeof(float));
        ID3D11DeviceContext1_PSSetConstantBuffers(g_ctx, 0, 1, &cbuf);
    }
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    ID3D11DeviceContext1_OMSetBlendState(g_ctx, over == 3 ? layer : over == 2 ? lighten : over ? premul : NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext1_OMSetDepthStencilState(g_ctx, NULL, 0);
    ID3D11DeviceContext1_RSSetState(g_ctx, NULL);
    ID3D11DeviceContext1_RSSetViewports(g_ctx, 1, vp);
    ID3D11DeviceContext1_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext1_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext1_VSSetShader(g_ctx, vs, NULL, 0);
    ID3D11DeviceContext1_PSSetShader(g_ctx, ps, NULL, 0);
    ID3D11DeviceContext1_PSSetShaderResources(g_ctx, 0, 1, &src);
    ID3D11DeviceContext1_PSSetSamplers(g_ctx, 0, 1, &smp);
    ID3D11DeviceContext1_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext1_PSSetShaderResources(g_ctx, 0, 1, &none);
    ID3D11DeviceContext1_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
}

/* draw `src` over its rectangle `vp` of `dst`, bilinear; with `over` (premultiplied alpha), blended over it */
static void blit(ID3D11Texture2D *dst, const D3D11_VIEWPORT *vp, ID3D11ShaderResourceView *src, int over) {
    static ID3D11PixelShader *ps;
    if (!ps) ps = pixel_shader("Texture2D t : register(t0); SamplerState s : register(s0);"
                               " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); }");
    ID3D11RenderTargetView *rtv;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)dst, NULL, &rtv))) return;
    pass(rtv, vp, ps, src, NULL, over);
    ID3D11RenderTargetView_Release(rtv);
}

/* the frame `src` (sw x sh) shrunk into `vp` of `dst`, each pixel the average of the frame's pixels under it (an n x n
 * grid of bilinear taps over its footprint, n the frame's pixels it spans): blit's one tap used 4 of the 9 pixels
 * behind each at render scale 4 and threw the rest of the supersampling away. Not shrinking: blit's one tap.
 * linear: src is linear light (an upscaler's, in HDR), dst gets it as displayed; over: as in pass() */
static void downsample(ID3D11Texture2D *dst, const D3D11_VIEWPORT *vp, ID3D11ShaderResourceView *src, UINT sw, UINT sh, int linear,
                       int over) {
    static ID3D11PixelShader *ps;
    if (!ps)
        ps = pixel_shader("Texture2D t : register(t0); SamplerState s : register(s0); cbuffer c : register(b0) { float4 size; float4 lin; };"
                          " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
                          " int2 n = clamp((int2)ceil(size.xy / size.zw - 0.01), 1, 8); float2 step = 1 / (size.zw * n);"
                          " float4 sum = 0; [loop] for (int y = 0; y < n.y; y++) [loop] for (int x = 0; x < n.x; x++)"
                          " sum += t.SampleLevel(s, uv + (float2(x, y) + 0.5 - n * 0.5) * step, 0); sum /= n.x * n.y;"
                          " return lin.x > 0 ? float4(pow(max(sum.rgb, 0), 1 / 2.2), sum.a) : sum; }");
    float cb[16] = {(float)sw, (float)sh, vp->Width, vp->Height, (float)linear};
    ID3D11RenderTargetView *rtv;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)dst, NULL, &rtv))) return;
    pass(rtv, vp, ps, src, cb, over);
    ID3D11RenderTargetView_Release(rtv);
}

/* ---------------- temporal upscaling (DLSS, FSR 3) ---------------- */

static int g_fsr; /* UPSCALING, below */

/* up12.cpp: DLSS (2) or FSR 3 (3) on the frame, its depth and motion; a view of the result, or NULL */
ID3D11ShaderResourceView *upscale_run(int which, ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *color,
                                      ID3D11Texture2D *depth, ID3D11Texture2D *motion, unsigned iw, unsigned ih,
                                      unsigned ow, unsigned oh, float jx, float jy, int reset, float ms, int hdr);
/* up12.cpp: the D3D12 device and the upscaler's library started on a thread of their own (they took ~2 s), and
 * whether that is still going */
void upscale_warm(int which, ID3D11Device *dev, ID3D11DeviceContext *ctx);
int upscale_warming(void);

/* depth surface z of s as the game reads its memory (24-bit depth over 8-bit stencil) as A8R8G8B8, at the screen's own
 * size, for the depth of field (#43) */
static ID3D11ShaderResourceView *depth_bytes(const Target *z, const Surface *s) {
    static ID3D11PixelShader *ps;
    static Surf out;
    if (!ps)
        ps = pixel_shader("Texture2D t : register(t0); cbuffer c : register(b0) { float4 a; };"
                          " float4 main(float4 pos : SV_Position) : SV_Target {"
                          " uint z = (uint)round(t.Load(int3(pos.xy * a.xy, 0)).r * 16777215.0);"
                          " return float4((z >> 8) & 255, z & 255, 0, z >> 16) / 255.0; }");
    surf(&out, s->width / s->aa_x, s->height / s->aa_y, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
    if (!out.rtv) return g_dummy_srv;
    D3D11_VIEWPORT vp = {0, 0, (float)out.w, (float)out.h, 0, 1};
    float cb[16] = {(float)z->hw * s->width / z->w / out.w, (float)z->hh * s->height / z->h / out.h};
    pass(out.rtv, &vp, ps, z->srv, cb, 0);
    return out.srv;
}

/* MENU SIDES (ULTRAWIDE): a 2D screen's sides, which it leaves black (its 640 columns go into the middle 16:9), filled
 * from its own picture: the middle shrunk to an eighth (a 4x4 grid of bilinear taps each) and blurred there (9 taps
 * across, 5 down: the menus' black bands stay put), then each side the middle's edge mirrored outwards and stretched
 * (a side's outer edge shows a sixteenth of the way in: further in, a title or line of text came out as streaks), one
 * tap a pixel, darker outwards. Kept only where it is brighter than what is there, so the full-width bars and rules the
 * game draws over the sides stay. Not with a 3D scene across the screen (the showroom, the grid, a race and its pause
 * menu), whose sides are its own. */
static int g_menu_sides = -1;  /* recomp.ini menusides: 1 filled, 0 black */
void render_menusides(int on) { g_menu_sides = on; }

static void menu_sides(ID3D11Texture2D *frame, ID3D11ShaderResourceView *frame_srv, UINT w, UINT h) {
    static ID3D11PixelShader *shrink, *blur, *fill;
    static Surf low, soft;
    if (!shrink) {
        shrink = pixel_shader("Texture2D t : register(t0); SamplerState s : register(s0); cbuffer c : register(b0) { float4 a; };"
                              " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
                              " float2 p = float2(a.x + uv.x * a.y, uv.y); float4 sum = 0;"
                              " [unroll] for (int y = 0; y < 4; y++) [unroll] for (int x = 0; x < 4; x++)"
                              " sum += t.SampleLevel(s, p + (float2(x, y) - 1.5) * a.zw, 0); return sum / 16; }");
        blur = pixel_shader("Texture2D t : register(t0); SamplerState s : register(s0); cbuffer c : register(b0) { float4 a; };"
                            " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { float4 sum = 0;"
                            " [unroll] for (int i = -4; i <= 4; i++) [unroll] for (int j = -2; j <= 2; j++)"
                            " sum += t.SampleLevel(s, uv + float2(i * 1.5, j) * a.xy, 0); return sum / 45; }");
        fill = pixel_shader("Texture2D t : register(t0); SamplerState s : register(s0); cbuffer c : register(b0) { float4 a; };"
                            " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
                            " float m0 = a.x, mw = a.y, d = pos.x < m0 ? m0 - pos.x : pos.x - (m0 + mw);"
                            " float u = d / (16 * m0); u = pos.x < m0 ? u : 1 - u;"
                            " float4 c = t.SampleLevel(s, float2(u, pos.y / a.z), 0);"
                            " return float4(c.rgb * lerp(0.6, 0.2, saturate(d / m0)), 1); }");
    }
    UINT mw = (UINT)(w / g_widen + 0.5f), m0 = (w - mw) / 2;
    surf(&low, mw / 8 ? mw / 8 : 1, h / 8 ? h / 8 : 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
    surf(&soft, low.w, low.h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
    if (!low.rtv || !soft.rtv || m0 < 1) return;
    D3D11_VIEWPORT sv = {0, 0, (float)low.w, (float)low.h, 0, 1};
    float cs[16] = {(float)m0 / w, (float)mw / w, 2.0f / w, 2.0f / h}, cb[16] = {1.0f / low.w, 1.0f / low.h};
    pass(low.rtv, &sv, shrink, frame_srv, cs, 0);
    pass(soft.rtv, &sv, blur, low.srv, cb, 0);
    ID3D11RenderTargetView *rtv;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)frame, NULL, &rtv))) return;
    float cf[16] = {(float)m0, (float)mw, (float)h};
    D3D11_VIEWPORT left = {0, 0, (float)m0, (float)h, 0, 1}, right = {(float)(m0 + mw), 0, (float)(w - m0 - mw), (float)h, 0, 1};
    pass(rtv, &left, fill, soft.srv, cf, 2);
    pass(rtv, &right, fill, soft.srv, cf, 2);
    ID3D11RenderTargetView_Release(rtv);
}

/* the frame `composed` (w x h) rebuilt by DLSS or FSR 3 from its scene's motion and depth (snap) into `back`'s
 * rectangle vp, its HUD (Hud) laid over the result; 0 when it cannot (the caller scales it as before). Never smaller
 * than the input: a frame larger than the window is anti-aliased at its own size and then shrunk (twice the window or
 * more: only shrunk, render_present).
 * Once per game frame; a frame shown again reuses it. */
/* the scene's motion and depth at the frame's size w x h (the scene is drawn at twice the width, for the game's
 * anti-aliasing): the nearest sample, by position; for the upscalers */
static Surf g_in_mv, g_in_z;
static const Snapshot *g_in_of;
static uint32_t g_in_frame;
static int frame_inputs(const Snapshot *snap, UINT w, UINT h, uint32_t steps) { /* steps: game frames since the last one shown */
    if (g_in_of == snap && g_in_frame == snap->frame && g_in_mv.w == w && g_in_mv.h == h) return 1;
    surf(&g_in_mv, w, h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_RENDER_TARGET);
    surf(&g_in_z, w, h, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_RENDER_TARGET);
    if (!g_in_mv.rtv || !g_in_z.rtv) return 0;
    static ID3D11PixelShader *take;
    if (!take)
        take = pixel_shader("Texture2D t : register(t0); cbuffer c : register(b0) { float4 a; };"
                            " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
                            " uint sw, sh; t.GetDimensions(sw, sh); float4 v = t.Load(int3(uv * float2(sw, sh), 0));"
                            " return a.y > 0 ? saturate(a.z / (a.z - a.y) * (1 - a.y / max(v.x * a.z, a.y))) : a.x * v; }");
    D3D11_VIEWPORT ivp = {0, 0, (float)w, (float)h, 0, 1};
    float motion[16] = {(float)steps}, depth[16] = {1}, v[3];
    /* a race's depth is the distance over the far plane's (w-buffered); FSR 3 reads depth as a projection writes it */
    if (g_fsr == 3 && g_wbuf && forza_view(v)) depth[1] = v[1], depth[2] = v[2];
    pass(g_in_mv.rtv, &ivp, take, snap->mv_srv, motion, 0);
    pass(g_in_z.rtv, &ivp, take, snap->depth_srv, depth, 0);
    g_in_of = snap, g_in_frame = snap->frame;
    return 1;
}

static int temporal(ID3D11Texture2D *back, const D3D11_VIEWPORT *vp, ID3D11Texture2D *composed,
                    ID3D11ShaderResourceView *composed_srv, UINT w, UINT h, const Snapshot *snap, int hdr) {
    static ID3D11ShaderResourceView *out;
    static uint32_t last = ~0u, last_addr, last_nth;
    static int failed, out_hdr, out_over; /* as `out` was made, should HDR be switched while a frame is shown again */
    UINT ow = g_out_w, oh = g_out_h;
    if (upscale_warming()) return 0; /* still starting: this frame the plain way */
    const Hud *hud = &snap->hud;
    int over = hud->on && hud->clean.w == w && hud->clean.h == h && hud->clean.f == SCREEN_FORMAT(hdr);
    ID3D11Texture2D *whole = composed;
    if (over) composed = hud->clean.tex, composed_srv = hud->clean.srv;
    if (snap->frame != last || snap->addr != last_addr || !out) {
        int reset = last == ~0u || snap->frame - last > (uint32_t)g_vblank_hz / 15; /* no history: a cut, or the first frame */
        /* a frame the card had no time for was never here, and the motion is from one game frame to the next: as if even */
        if (!frame_inputs(snap, w, h, reset ? 1 : snap->nth - last_nth)) return 0;
        if (hdr) { /* both take colours past white as linear light only */
            static Surf lin;
            static ID3D11PixelShader *ps;
            if (!ps)
                ps = pixel_shader("Texture2D t : register(t0); float4 main(float4 pos : SV_Position) : SV_Target {"
                                  " return float4(pow(max(t.Load(int3(pos.xy, 0)).rgb, 0), 2.2), 1); }");
            surf(&lin, w, h, SCREEN_FORMAT(1), D3D11_BIND_RENDER_TARGET);
            if (!lin.rtv) return 0;
            pass(lin.rtv, &(D3D11_VIEWPORT){0, 0, (float)w, (float)h, 0, 1}, ps, composed_srv, NULL, 0);
            composed = lin.tex;
        }
        out = upscale_run(g_fsr, g_dev, (ID3D11DeviceContext *)g_ctx, composed, g_in_z.tex, g_in_mv.tex, w, h, ow, oh, snap->jitter[0],
                          snap->jitter[1], reset, 1000.0f / 60, hdr);
        if (!out) {
            if (!failed++) fprintf(stderr, "[render] temporal upscaling cannot run: FSR 1 instead, without jitter\n");
            render_fsr(1);
            return 0;
        }
        last = snap->frame, last_addr = snap->addr, last_nth = snap->nth, out_hdr = hdr, out_over = over;
        if (DeleteFileA("build/up.now")) { /* creating build/up.now saves the upscaler's input and output (build/up_*.bmp),
                                               * the HUD's layer and the frame with both */
            ID3D11Resource *o;
            ID3D11ShaderResourceView_GetResource(out, &o);
            screenshot(over ? hud->clean.tex : whole, "build/up_color.bmp"), screenshot((ID3D11Texture2D *)o, "build/up_out.bmp");
            if (over) screenshot(whole, "build/up_frame.bmp"), screenshot(hud->layer.tex, "build/up_hud.bmp");
            ID3D11Resource_Release(o);
        }
    }
    downsample(back, vp, out, ow, oh, out_hdr, 0);
    if (out_over) downsample(back, vp, hud->layer.srv, hud->layer.w, hud->layer.h, 0, 3);
    return 1;
}

/* AMD FidelityFX Super Resolution 1 (Copyright (c) 2021 Advanced Micro Devices, Inc.; MIT: third_party/fsr1-LICENSE.txt),
 * as its ffx_fsr1.h does it: EASU, an edge-adaptive Lanczos-like upscale
 * over 12 taps, then RCAS, a contrast-adaptive sharpen, both in the frame's gamma space. Loads instead of gathers;
 * b0 = {input w, h, output w, h, output origin x, y, sharpness (2^-stops)}. */
static const char g_easu[] =
    "Texture2D t : register(t0); cbuffer C : register(b0) { float4 size; float4 vp; };\n"
    "float3 L(int2 p) { return t.Load(int3(clamp(p, int2(0, 0), int2(size.xy) - 1), 0)).rgb; }\n"
    "float Y(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }\n"
    "void Set(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {\n"
    "  float lenX = abs(lD - lB) / max(max(abs(lD - lC), abs(lC - lB)), 1e-5); dir.x += (lD - lB) * w;\n"
    "  lenX = saturate(lenX); len += lenX * lenX * w;\n"
    "  float lenY = abs(lE - lA) / max(max(abs(lE - lC), abs(lC - lA)), 1e-5); dir.y += (lE - lA) * w;\n"
    "  lenY = saturate(lenY); len += lenY * lenY * w; }\n"
    "void Tap(inout float3 aC, inout float aW, float2 off, float2 dir, float2 len, float lob, float clp, float3 c) {\n"
    "  float2 v = float2(dot(off, dir), dot(off, float2(-dir.y, dir.x))) * len;\n"
    "  float d2 = min(dot(v, v), clp), wB = 0.4 * d2 - 1.0, wA = lob * d2 - 1.0;\n"
    "  float w = (1.5625 * wB * wB - 0.5625) * (wA * wA); aC += c * w; aW += w; }\n"
    "float4 main(float4 pos : SV_Position) : SV_Target {\n"
    "  float2 pp = pos.xy * size.xy / size.zw - 0.5, fp = floor(pp); pp -= fp; int2 f = int2(fp);\n"
    "  float3 b = L(f + int2(0, -1)), c = L(f + int2(1, -1)), e = L(f + int2(-1, 0)), F = L(f), g = L(f + int2(1, 0)),\n"
    "         h = L(f + int2(2, 0)), i = L(f + int2(-1, 1)), j = L(f + int2(0, 1)), k = L(f + int2(1, 1)),\n"
    "         l = L(f + int2(2, 1)), n = L(f + int2(0, 2)), o = L(f + int2(1, 2));\n"
    "  float bL = Y(b), cL = Y(c), eL = Y(e), fL = Y(F), gL = Y(g), hL = Y(h), iL = Y(i), jL = Y(j), kL = Y(k),\n"
    "        lL = Y(l), nL = Y(n), oL = Y(o);\n"
    "  float2 dir = 0; float len = 0;\n"
    "  Set(dir, len, (1 - pp.x) * (1 - pp.y), bL, eL, fL, gL, jL);\n"
    "  Set(dir, len, pp.x * (1 - pp.y), cL, fL, gL, hL, kL);\n"
    "  Set(dir, len, (1 - pp.x) * pp.y, fL, iL, jL, kL, nL);\n"
    "  Set(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);\n"
    "  float dirR = dot(dir, dir); bool zro = dirR < 1.0 / 32768.0;\n"
    "  dirR = zro ? 1.0 : rsqrt(dirR); dir.x = zro ? 1.0 : dir.x; dir *= dirR;\n"
    "  len = len * 0.5; len *= len;\n"
    "  float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n"
    "  float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n"
    "  float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len, clp = 1.0 / lob;\n"
    "  float3 mn = min(min(F, g), min(j, k)), mx = max(max(F, g), max(j, k)), aC = 0; float aW = 0;\n"
    "  Tap(aC, aW, float2(0, -1) - pp, dir, len2, lob, clp, b); Tap(aC, aW, float2(1, -1) - pp, dir, len2, lob, clp, c);\n"
    "  Tap(aC, aW, float2(-1, 1) - pp, dir, len2, lob, clp, i); Tap(aC, aW, float2(0, 1) - pp, dir, len2, lob, clp, j);\n"
    "  Tap(aC, aW, float2(0, 0) - pp, dir, len2, lob, clp, F); Tap(aC, aW, float2(-1, 0) - pp, dir, len2, lob, clp, e);\n"
    "  Tap(aC, aW, float2(1, 1) - pp, dir, len2, lob, clp, k); Tap(aC, aW, float2(2, 1) - pp, dir, len2, lob, clp, l);\n"
    "  Tap(aC, aW, float2(2, 0) - pp, dir, len2, lob, clp, h); Tap(aC, aW, float2(1, 0) - pp, dir, len2, lob, clp, g);\n"
    "  Tap(aC, aW, float2(1, 2) - pp, dir, len2, lob, clp, o); Tap(aC, aW, float2(0, 2) - pp, dir, len2, lob, clp, n);\n"
    "  return float4(min(mx, max(mn, aC / aW)), 1); }\n";
static const char g_rcas[] =
    "Texture2D t : register(t0); cbuffer C : register(b0) { float4 size; float4 vp; };\n"
    "float3 L(int2 p) { return t.Load(int3(clamp(p, int2(0, 0), int2(size.zw) - 1), 0)).rgb; }\n"
    "float Y(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }\n"
    "float4 main(float4 pos : SV_Position) : SV_Target {\n"
    "  int2 p = int2(pos.xy - vp.xy);\n"
    "  float3 b = L(p + int2(0, -1)), d = L(p + int2(-1, 0)), e = L(p), f = L(p + int2(1, 0)), h = L(p + int2(0, 1));\n"
    "  float bL = Y(b), dL = Y(d), eL = Y(e), fL = Y(f), hL = Y(h);\n"
    "  float range = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);\n"
    "  float nz = 1.0 - 0.5 * saturate(abs(0.25 * (bL + dL + fL + hL) - eL) / max(range, 1e-5));\n"
    "  float3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n"
    "  float3 hitMin = min(mn4, e) / max(4.0 * mx4, 1e-5), hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, -1e-5);\n"
    "  float3 l3 = max(-hitMin, hitMax);\n"
    "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(l3.r, max(l3.g, l3.b)), 0.0)) * vp.z * nz;\n"
    "  return float4((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), 1); }\n";

/* draw `src` (w x h) upscaled over its rectangle `vp` of `dst` with FSR 1 */
static void fsr(ID3D11Texture2D *dst, const D3D11_VIEWPORT *vp, ID3D11ShaderResourceView *src, UINT w, UINT h, int hdr) {
    static ID3D11PixelShader *easu, *rcas; /* past white (hdr) RCAS leaves a pixel as it is: no lobe fits below 1 */
    static Surf mid;
    UINT ow = (UINT)vp->Width, oh = (UINT)vp->Height;
    if (!easu) easu = pixel_shader(g_easu), rcas = pixel_shader(g_rcas);
    surf(&mid, ow, oh, SCREEN_FORMAT(hdr), D3D11_BIND_RENDER_TARGET); /* EASU's output, the picture's size */
    if (!mid.rtv || !mid.srv) fail("FSR target", 0);
    float cb[16] = {(float)w, (float)h, (float)ow, (float)oh, vp->TopLeftX, vp->TopLeftY, 0.87f /* 0.2 stops */};
    D3D11_VIEWPORT whole = {0, 0, (float)ow, (float)oh, 0, 1};
    pass(mid.rtv, &whole, easu, src, cb, 0);
    ID3D11RenderTargetView *rtv;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)dst, NULL, &rtv))) return;
    pass(rtv, vp, rcas, mid.srv, cb, 0);
    ID3D11RenderTargetView_Release(rtv);
}

static int g_fsr = DEF_FSR;
/* UPSCALING: 0 bilinear, 1 FSR 1, 2 DLSS, 3 FSR 3; the temporal two need the scene's motion vectors and jitter */
static void render_fsr_(int mode) {
    g_fsr = mode;
    g_jitter_on = mode >= 2;
    render_motion(mode >= 2);
    for (int i = 0; i < 5 && g_dev && mode < 2; i++) { /* the HUD's layers, up to 672 MB: 0 x 0 frees */
        Hud *h = i < 4 ? &g_snaps[i].hud : &g_hud_menu;
        h->on = 0, surf(&h->clean, 0, 0, 0, 0), surf(&h->layer, 0, 0, 0, 0);
    }
    if (g_dev) upscale_warm(mode, g_dev, (ID3D11DeviceContext *)g_ctx); /* chosen in the settings: started now */
}
void render_fsr(int mode) { /* other threads' way in: with the GPU lock */
    gpu_enter();
    render_fsr_(mode);
    gpu_leave();
}

/* the name and version in the bottom-right corner of the window, white over a soft shadow, drawn with GDI into a
 * texture whenever the window's height changes */
/* a line of text in the bottom-right corner (white, a shadow, 80% opaque), row 0 the lowest; made again when its text
 * or the window's height changes */
typedef struct {
    ID3D11ShaderResourceView *srv;
    UINT for_h, tw, th;
    char text[128];
} Label;

static void label(Label *l, const char *text, ID3D11Texture2D *back, UINT sw, UINT sh, int row) {
    if (!l->srv || l->for_h != sh || strcmp(l->text, text)) {
        if (l->srv) ID3D11ShaderResourceView_Release(l->srv), l->srv = NULL;
        l->for_h = sh;
        snprintf(l->text, sizeof l->text, "%s", text);
        UINT tw, th;
        int px = sh / 60 < 12 ? 12 : sh / 60;
        HDC dc = CreateCompatibleDC(NULL);
        HFONT font = CreateFontA(-px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
        HGDIOBJ old_font = SelectObject(dc, font);
        SIZE sz;
        GetTextExtentPoint32A(dc, text, (int)strlen(text), &sz);
        /* drawn wider than measured, then cut where the ink ends: under Proton, Segoe UI's stand-in came out wider than
         * it measured and lost its last letter ("v0.3.") */
        UINT bw = sz.cx * 3 / 2 + px + 2, ink = 0;
        th = sz.cy + 2;
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), (LONG)bw, -(LONG)th, 1, 32, BI_RGB}};
        uint32_t *bits;
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
        HGDIOBJ old_bm = SelectObject(dc, bm);
        memset(bits, 0, bw * th * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutA(dc, 0, 0, text, (int)strlen(text)); /* coverage only: GDI leaves alpha alone */
        GdiFlush();
        for (UINT y = 0; y < th - 2; y++)
            for (UINT x = ink; x < bw - 2; x++)
                if (bits[y * bw + x] & 0xFF) ink = x + 1;
        tw = (ink ? ink : (UINT)sz.cx) + 2;
        uint32_t *px_out = malloc(tw * th * 4);
        for (UINT y = 0; y < th; y++)
            for (UINT x = 0; x < tw; x++) { /* the text at (0,0), its shadow at (1,1), premultiplied, 80% opaque */
                float t = x < tw - 2 && y < th - 2 ? (bits[y * bw + x] & 0xFF) / 255.0f : 0;
                float sh_ = x && y ? (bits[(y - 1) * bw + x - 1] & 0xFF) / 255.0f * 0.7f : 0;
                float a = (t + sh_ * (1 - t)) * 0.8f, c = t * 0.8f;
                uint32_t ca = (uint32_t)(a * 255 + 0.5f), cc = (uint32_t)(c * 255 + 0.5f);
                px_out[y * tw + x] = ca << 24 | cc << 16 | cc << 8 | cc;
            }
        SelectObject(dc, old_bm), SelectObject(dc, old_font);
        DeleteObject(bm), DeleteObject(font), DeleteDC(dc);
        D3D11_TEXTURE2D_DESC td = {tw, th, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE,
                                   D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA init = {px_out, tw * 4, 0};
        ID3D11Texture2D *t;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &t)))
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t, NULL, &l->srv), ID3D11Texture2D_Release(t);
        free(px_out);
        l->tw = tw, l->th = th;
    }
    float margin = (float)(l->th / 2);
    D3D11_VIEWPORT vp = {(float)sw - l->tw - margin, (float)sh - (float)l->th * (row + 1) - margin / 2, (float)l->tw,
                         (float)l->th, 0, 1}; /* in float: a window narrower than the text clips it, not wraps */
    if (l->srv) blit(back, &vp, l->srv, 1);
}

/* the name and version; above them, what there is of: how far the shader warm-up has got, Photo Mode's keys, a picture
 * saved, a steering wheel to set up */
static void version_text(ID3D11Texture2D *back, UINT sw, UINT sh) {
    static Label version, line[5];
    char t[5][128] = {""};
    if (g_warm_busy) snprintf(t[0], sizeof t[0], "Preparing graphics: %ld of %ld", g_warm_done, g_warm_total);
    input_photo_text(0, t[1], sizeof t[1]), input_photo_text(1, t[2], sizeof t[2]);
    snprintf(t[3], sizeof t[3], "%s", photo_note());
    wheel_hint(t[4], sizeof t[4]);
    label(&version, RECOMP_NAME " v" RECOMP_VERSION, back, sw, sh, 0);
    for (int i = 0, row = 1; i < 5; i++)
        if (t[i][0]) label(&line[i], t[i], back, sw, sh, row++);
}

/* A picture asked for (photo_take): the frame before our own text goes on it. One drawn at twice the window's size or
 * more is kept at half its own (3840x2160 of 7680x4320), four pixels to one, else it is what the window shows. The GPU
 * copies it, a later present finds the copy ready and photo.c's thread writes it from there: nothing here waits. */
static void photo_frame(ID3D11Texture2D *back, const D3D11_VIEWPORT *vp, ID3D11ShaderResourceView *frame, UINT w, UINT h) {
    static struct {
        ID3D11Texture2D *copy;
        int mapped;
        Photo photo;
    } g[4], *free_one; /* pictures on their way: one pressed while all are is dropped */
    free_one = NULL;
    for (int i = 0; i < 4; i++) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (g[i].copy && !g[i].mapped) {
            HRESULT hr = ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)g[i].copy, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (SUCCEEDED(hr)) g[i].mapped = 1, g[i].photo.px = m.pData, g[i].photo.pitch = m.RowPitch, photo_save(&g[i].photo);
            else if (hr != DXGI_ERROR_WAS_STILL_DRAWING) photo_failed(), ID3D11Texture2D_Release(g[i].copy), g[i].copy = NULL;
        } else if (g[i].copy && g[i].photo.done) {
            ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)g[i].copy, 0);
            ID3D11Texture2D_Release(g[i].copy), g[i].copy = NULL, g[i].mapped = 0;
        }
        if (!g[i].copy) free_one = &g[i];
    }
    if (!photo_wanted() || !free_one) return;
    static Surf half;
    ID3D11Texture2D *from = NULL;
    D3D11_BOX box = {(UINT)vp->TopLeftX, (UINT)vp->TopLeftY, 0, (UINT)(vp->TopLeftX + vp->Width), (UINT)(vp->TopLeftY + vp->Height), 1};
    if (g_supersampled) {
        D3D11_VIEWPORT hv = {0, 0, floorf(h / 2 * vp->Width / vp->Height + 0.5f), (float)(h / 2), 0, 1};
        surf(&half, (UINT)hv.Width, h / 2, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
        if (half.tex) {
            downsample(from = half.tex, &hv, frame, w, h, 0, 0), box = (D3D11_BOX){0, 0, 0, half.w, half.h, 1};
            ID3D11Texture2D_AddRef(from);
        }
    }
    if (!from && !(from = in_8bit(back))) {
        photo_failed();
        return;
    }
    D3D11_TEXTURE2D_DESC td = {box.right - box.left, box.bottom - box.top, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0},
                               D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &free_one->copy))) {
        free_one->copy = NULL;
        photo_failed();
        ID3D11Texture2D_Release(from);
        return;
    }
    ID3D11DeviceContext1_CopySubresourceRegion(g_ctx, (ID3D11Resource *)free_one->copy, 0, 0, 0, 0, (ID3D11Resource *)from, 0, &box);
    ID3D11Texture2D_Release(from);
    free_one->photo.w = td.Width, free_one->photo.h = td.Height;
}

/* an achievement just earned (achieve.c), at the bottom middle as the Xbox 360 showed them, in our colours: a red ring
 * with the emblem (the exe's icon) pops up, a dark bar opens out of it with "Achievement unlocked" over the name, and
 * after 4 s it closes back and the ring shrinks away; our own chime (audio.c) with it; one at a time. The emblem and
 * text are drawn with GDI into a texture, the shapes by a pixel shader. */
static void toast_text(HDC dc, uint32_t *cov, int w, int h, float *px, int x, int y, int size, int weight, const char *s,
                       float r, float g, float b) {
    HFONT font = CreateFontA(-size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
    HGDIOBJ old = SelectObject(dc, font);
    memset(cov, 0, (size_t)w * h * 4);
    SetBkMode(dc, TRANSPARENT), SetTextColor(dc, RGB(255, 255, 255));
    TextOutA(dc, x, y, s, (int)strlen(s));
    GdiFlush();
    for (int i = 0; i < w * h; i++) { /* the coverage over what is there, straight alpha */
        float c = (cov[i] & 0xFF) / 255.0f, *p = px + 4 * i;
        p[0] = p[0] * (1 - c) + r * c, p[1] = p[1] * (1 - c) + g * c, p[2] = p[2] * (1 - c) + b * c;
        p[3] = p[3] + c * (1 - p[3]);
    }
    SelectObject(dc, old), DeleteObject(font);
}

static void achieve_toast(ID3D11Texture2D *back, UINT sw, UINT sh) {
    static ID3D11PixelShader *ps;
    static ID3D11ShaderResourceView *srv;
    static UINT for_h, tw, th;
    static int shown = -1;
    static ULONGLONG start;
    if (!ps) /* the bar a pill from the circle's centre to its open end, the text in it, the circle and emblem over it;
              * premultiplied. a: width, height, how open (0-1), the circle's scale; b.x: the text's opacity */
        ps = pixel_shader(
            "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer c : register(b0) { float4 a; float4 b; };"
            " float cover(float d) { return saturate(0.5 - d); }"
            " float4 over(float4 top, float4 under) { return top + under * (1 - top.a); }"
            " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
            " float W = a.x, H = a.y, r = H * 0.5, rb = r * 0.8, xe = r + a.z * (W - 2 * r); float2 p = uv * float2(W, H);"
            " float db = length(p - float2(clamp(p.x, r, xe), r)) - rb, bar = a.z > 0 ? cover(db) : 0;"
            " float rim = cover(abs(db + 1.5) - 1.5);"
            " float4 col = float4(float3(0.06, 0.045, 0.05) + rim * float3(0.10, 0.08, 0.08), 1) * bar * 0.93;"
            " float4 text = p.x > H ? t.Sample(s, uv) * b.x * cover(p.x - (xe + rb * 0.4)) * bar : 0;"
            " col = over(text, col);"
            " float2 c = float2(r, r); float rc = r * a.w, dc = length(p - c) - rc, ring = rc * 0.13;"
            " float disc = cover(dc), inner = cover(dc + ring);"
            " float4 circle = float4(float3(0.89, 0.15, 0.18) * (disc - inner) + float3(0.07, 0.05, 0.06) * inner, disc);"
            " float4 icon = a.w > 0.01 ? t.Sample(s, (c + (p - c) / a.w) / float2(W, H)) * inner : 0;"
            " return over(over(icon, circle), col); }");
    ULONGLONG now = GetTickCount64();
    if (shown >= 0 && now - start > 5000) shown = -1;
    if (shown < 0) {
        if (srv) ID3D11ShaderResourceView_Release(srv), srv = NULL;
        if ((shown = achieve_toast_next()) < 0) return;
        start = now, for_h = 0;
        audio_chime();
    }
    if (!srv || for_h != sh) { /* the emblem in the circle's place, the two lines of text right of it */
        if (srv) ID3D11ShaderResourceView_Release(srv), srv = NULL;
        for_h = sh;
        int h = sh / 12 < 56 ? 56 : (int)sh / 12, icon = h * 56 / 100, tx = h + h / 8;
        HDC dc = CreateCompatibleDC(NULL);
        static const char label[] = "Achievement unlocked";
        int need = h * 2; /* as wide as the label and the name need */
        for (int k = 0; k < 2; k++) {
            HFONT font = CreateFontA(k ? -(h / 3) : -(h * 22 / 100), 0, 0, 0, k ? FW_BOLD : FW_SEMIBOLD, 0, 0, 0,
                                     DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
            HGDIOBJ of = SelectObject(dc, font);
            const char *s = k ? achieve_name(shown) : label;
            SIZE ext = {0};
            GetTextExtentPoint32A(dc, s, (int)strlen(s), &ext);
            SelectObject(dc, of), DeleteObject(font);
            if (ext.cx > need) need = ext.cx;
        }
        int w = tx + need + h / 2;
        tw = w, th = h;
        float *px = calloc((size_t)w * h, 16);
        HICON ico = (HICON)LoadImageA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1), IMAGE_ICON, icon, icon, 0);
        ICONINFO ii;
        if (ico && GetIconInfo(ico, &ii)) { /* the emblem's 32-bit colour, straight alpha */
            BITMAPINFO ib_i = {{sizeof(BITMAPINFOHEADER), icon, -icon, 1, 32, BI_RGB}};
            uint32_t *ib = malloc((size_t)icon * icon * 4);
            HDC sdc = GetDC(NULL);
            int o = (h - icon) / 2;
            if (ii.hbmColor && GetDIBits(sdc, ii.hbmColor, 0, icon, ib, &ib_i, DIB_RGB_COLORS))
                for (int y = 0; y < icon; y++)
                    for (int x = 0; x < icon; x++) {
                        uint32_t v = ib[y * icon + x];
                        float a = (v >> 24) / 255.0f, *p = px + 4 * ((y + o) * w + x + o);
                        p[0] = ((v >> 16) & 0xFF) / 255.0f, p[1] = ((v >> 8) & 0xFF) / 255.0f, p[2] = (v & 0xFF) / 255.0f;
                        p[3] = a;
                    }
            ReleaseDC(NULL, sdc), free(ib);
            if (ii.hbmColor) DeleteObject(ii.hbmColor);
            if (ii.hbmMask) DeleteObject(ii.hbmMask);
        }
        if (ico) DestroyIcon(ico);
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
        uint32_t *cov;
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&cov, NULL, 0);
        HGDIOBJ old_bm = SelectObject(dc, bm);
        toast_text(dc, cov, w, h, px, tx, h * 15 / 100, h * 22 / 100, FW_SEMIBOLD, label, 0.68f, 0.62f, 0.63f);
        toast_text(dc, cov, w, h, px, tx, h * 40 / 100, h / 3, FW_BOLD, achieve_name(shown), 1, 1, 1);
        SelectObject(dc, old_bm), DeleteObject(bm), DeleteDC(dc);
        uint32_t *out = malloc((size_t)w * h * 4);
        for (int i = 0; i < w * h; i++) { /* premultiplied BGRA */
            float *p = px + 4 * i;
            uint32_t a = (uint32_t)(p[3] * 255 + 0.5f);
            out[i] = a << 24 | (uint32_t)(p[0] * p[3] * 255 + 0.5f) << 16 | (uint32_t)(p[1] * p[3] * 255 + 0.5f) << 8 |
                     (uint32_t)(p[2] * p[3] * 255 + 0.5f);
        }
        free(px);
        D3D11_TEXTURE2D_DESC td = {tw, th, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE,
                                   D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA init = {out, tw * 4, 0};
        ID3D11Texture2D *t;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &t)))
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t, NULL, &srv), ID3D11Texture2D_Release(t);
        free(out);
    }
    /* the circle pops up (0-0.25 s, a little past full size and back), the bar opens out of it (0.2-0.55 s) and the
     * text fades in; from 4.3 s the same backwards */
    float t = (now - start) / 1000.0f, k;
#define RAMP(t0, t1) ((k = ((t) - (t0)) / ((t1) - (t0))) < 0 ? 0 : k > 1 ? 1 : k)
    float pop = RAMP(0, 0.25f), shrink = RAMP(4.65f, 4.9f), open_ = RAMP(0.2f, 0.55f) - RAMP(4.35f, 4.7f);
    float scale = (1 + 2.2f * (pop - 1) * (pop - 1) * (pop - 1) + 1.2f * (pop - 1) * (pop - 1)) * (1 - shrink * shrink);
    float cb[16] = {(float)tw, (float)th, 1 - (1 - open_) * (1 - open_) * (1 - open_), scale,
                    RAMP(0.45f, 0.7f) - RAMP(4.25f, 4.45f)};
#undef RAMP
    D3D11_VIEWPORT vp = {(float)(sw - tw) / 2, (float)sh - th - sh * 0.07f, (float)tw, (float)th, 0, 1};
    ID3D11RenderTargetView *rtv;
    if (srv && SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)back, NULL, &rtv)))
        pass(rtv, &vp, ps, srv, cb, 1), ID3D11RenderTargetView_Release(rtv);
}

/* ---------------- HDR: the window ---------------- */

/* The finished picture (colours as displayed, white 1) as the light an HDR window shows: scRGB, linear, 1 = 80 nits.
 * Gamma 2.2, as an SDR screen has; Windows gives SDR windows sRGB's curve, whose darkest greys come out lighter. Past
 * white each channel eases towards the peak, never past it. (Scaled together, to keep a glint's hue, the others fell
 * below what SDR shows: a white glint on blue paint came out blue, and darker.) a: white and the peak, in 80 nits */
static const char g_hdr_ps[] =
    "Texture2D t : register(t0); cbuffer c : register(b0) { float4 a; };"
    " float4 main(float4 pos : SV_Position) : SV_Target {"
    " float3 v = pow(max(t.Load(int3(pos.xy, 0)).rgb, 0), 2.2);"
    " float room = max(a.y / a.x - 1, 0.001);"
    " return float4((min(v, 1) + room * (1 - exp(-max(v - 1, 0) / room))) * a.x, 1); }";
static void hdr_encode(ID3D11RenderTargetView *rtv, UINT w, UINT h, ID3D11ShaderResourceView *picture, float white, float peak) {
    static ID3D11PixelShader *ps;
    if (!ps) ps = pixel_shader(g_hdr_ps);
    float cb[16] = {white / 80, peak / 80};
    pass(rtv, &(D3D11_VIEWPORT){0, 0, (float)w, (float)h, 0, 1}, ps, picture, cb, 0);
}

/* HDRTEST=1: colours through hdr_encode and read back: white where it is set, everything up to it on the curve, past it
 * rising and never over the peak, each channel by itself */
static void hdr_selftest(void) {
    static const float in[8][4] = {{0, 0, 0}, {.5f, .5f, .5f}, {1, 1, 1}, {1.2f, 1.2f, 1.2f}, {2, 2, 2}, {3, 3, 3}, {2, .5f, .25f}, {-1, .5f, 0}};
    const float white = 200, peak = 1000, (*o)[4];
    D3D11_TEXTURE2D_DESC td = {8, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE};
    D3D11_SUBRESOURCE_DATA init = {in, sizeof in};
    ID3D11Texture2D *src = NULL, *st = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    static Surf out;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Device_CreateTexture2D(g_dev, &td, &init, &src);
    if (src) ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)src, NULL, &srv);
    surf(&out, 8, 1, td.Format, D3D11_BIND_RENDER_TARGET);
    td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &st);
    if (!srv || !out.rtv || !st) fail("HDRTEST textures", 0);
    hdr_encode(out.rtv, 8, 1, srv, white, peak);
    ID3D11DeviceContext1_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)out.tex);
    if (FAILED(ID3D11DeviceContext1_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) fail("HDRTEST readback", 0);
    o = m.pData;
#define CLOSE(a, b) (fabsf((a) - (b)) < 0.002f * (1 + (b)))
    int ok = o[0][0] == 0 && CLOSE(o[1][0], powf(.5f, 2.2f) * 2.5f) && CLOSE(o[2][0], 2.5f) && o[3][0] > o[2][0] && o[4][0] > o[3][0] &&
             o[5][0] > o[4][0] && o[5][0] <= 12.5f && CLOSE(o[6][0], o[4][0]) && CLOSE(o[6][1], o[1][0]) &&
             CLOSE(o[6][2], powf(.25f, 2.2f) * 2.5f) && o[7][0] == 0 && CLOSE(o[7][1], o[1][1]);
#undef CLOSE
    fprintf(stderr, "[hdr] self-test %s: 0, 0.5, 1, 1.2, 2 and 3 show at %.1f, %.1f, %.1f, %.1f, %.1f and %.1f nits\n", ok ? "passed" : "FAILED",
            o[0][0] * 80, o[1][0] * 80, o[2][0] * 80, o[3][0] * 80, o[4][0] * 80, o[5][0] * 80);
    ID3D11DeviceContext1_Unmap(g_ctx, (ID3D11Resource *)st, 0);
    ID3D11ShaderResourceView_Release(srv), ID3D11Texture2D_Release(src), ID3D11Texture2D_Release(st);
}

/* the window's surfaces at its size, floating point while HDR is wanted and its screen shows it, and with them the game's
 * (targets_hdr); white and peak: how bright to show them, in nits */
static void window_size(UINT w, UINT h, float *white, float *peak) {
    static UINT sw, sh;
    static int refused;
    AcquireSRWLockShared(&g_vb_lock);
    Screen s = g_screen;
    ReleaseSRWLockShared(&g_vb_lock);
    int hdr = g_hdr_want && s.hdr && !refused;
    *peak = g_hdr_peak ? g_hdr_peak : s.peak >= 100 ? s.peak : 600; /* a screen that names none: a modest HDR one's */
    /* auto: as bright as Windows' own, with half of what the screen can left for the light past it */
    *white = g_hdr_white ? g_hdr_white : fminf(s.white > 0 ? s.white : 200, *peak / 2);
    if (*white > *peak) *white = *peak;
    if (!sw) sw = g_win_w, sh = g_win_h;
    if (w == sw && h == sh && hdr == g_hdr) return;
    HRESULT hr = IDXGISwapChain1_ResizeBuffers(g_swap, 0, w, h, SCREEN_FORMAT(hdr), 0);
    if (FAILED(hr) && hdr && !g_hdr) { /* as before then, at the new size */
        fprintf(stderr, "[render] no HDR window (%08lX): SDR\n", (unsigned long)hr);
        refused = 1, hdr = 0, hr = IDXGISwapChain1_ResizeBuffers(g_swap, 0, w, h, SCREEN_FORMAT(0), 0);
    }
    sw = w, sh = h;
    if (FAILED(hr) || hdr == g_hdr) return;
    g_hdr = hdr;
    IDXGISwapChain3 *sc;
    if (SUCCEEDED(IDXGISwapChain1_QueryInterface(g_swap, &IID_IDXGISwapChain3, (void **)&sc))) {
        IDXGISwapChain3_SetColorSpace1(sc, hdr ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        IDXGISwapChain3_Release(sc);
    }
    targets_hdr();
    if (hdr) fprintf(stderr, "[render] HDR on: white at %.0f nits, light up to %.0f (the screen says %.0f, Windows' white %.0f)\n",
                     *white, *peak, s.peak, s.white);
    else fprintf(stderr, "[render] HDR off\n");
}

/* The CRTC now scans out the framebuffer at guest address `addr`: show its host target. The frame (640x480, or the
 * game's own 1280x720 / 1920x1080 with VIDEOMODE) and the video overlay are composed at RENDER_SCALE, then fitted
 * into the window at the picture's aspect, black bars around: 16:9 when the game renders anamorphic widescreen, as
 * it does with the widescreen video flag, and in the HD modes. The swap chain follows the window's size. */
static uint32_t g_shown, g_new; /* frames that reached the window, and new game frames among them (FPSLOG) */

/* A new game frame came more than 50 ms after the last (three frames late at 60): always logged, with what happened
 * in between, so the log of any session says what its stutters were. Not more than one line a second. */
/* HITCHLOG=1: after each hitch line, the threads that ran most in its gap and their CPU ms (thread_name's names):
 * whether the game's own thread was busy or other threads had the cores. The threads are listed every 2 s and
 * their CPU times read at each frame */
static void hitch_threads(int report, double gap) {
    enum { MAXT = 128 };
    static HANDLE h[MAXT];
    static DWORD tid[MAXT];
    static ULONGLONG cpu[MAXT];
    static int n, frames;
    if (frames++ % 288 == 0) { /* the threads again: new ones started, old ones ended */
        HANDLE nh[MAXT];
        DWORD ntid[MAXT];
        ULONGLONG ncpu[MAXT];
        int m = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te = {sizeof te};
        for (BOOL ok = Thread32First(snap, &te); ok && m < MAXT; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
            HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
            if (!t) continue;
            ncpu[m] = 0;
            for (int i = 0; i < n; i++)
                if (tid[i] == te.th32ThreadID) ncpu[m] = cpu[i]; /* its time so far, for this frame's difference */
            nh[m] = t, ntid[m++] = te.th32ThreadID;
        }
        CloseHandle(snap);
        for (int i = 0; i < n; i++) CloseHandle(h[i]);
        memcpy(h, nh, m * sizeof *h), memcpy(tid, ntid, m * sizeof *tid), memcpy(cpu, ncpu, m * sizeof *cpu), n = m;
    }
    static HRESULT(WINAPI * get)(HANDLE, PWSTR *);
    if (!get) get = (HRESULT(WINAPI *)(HANDLE, PWSTR *))(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription");
    /* cycles (QueryThreadCycleTime: exact, where GetThreadTimes counts in 15.6 ms ticks) to ms, by the TSC's rate
     * measured against the performance counter since the first frame */
    static ULONGLONG tsc0;
    static LARGE_INTEGER q0, qf;
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    if (!tsc0) tsc0 = __rdtsc(), q0 = q, QueryPerformanceFrequency(&qf);
    double secs = (double)(q.QuadPart - q0.QuadPart) / qf.QuadPart, per_ms = secs > 0.5 ? (__rdtsc() - tsc0) / secs / 1000 : 4e6;
    double ms[MAXT];
    for (int i = 0; i < n; i++) {
        ULONG64 now = cpu[i];
        QueryThreadCycleTime(h[i], &now);
        ms[i] = cpu[i] ? (now - cpu[i]) / per_ms : 0, cpu[i] = now;
    }
    if (!report) return;
    fprintf(stderr, "[hitch]   CPU in those %.0f ms:", gap);
    for (int shown = 0; shown < 8; shown++) { /* the busiest, down to 2 ms */
        int best = -1;
        for (int i = 0; i < n; i++)
            if (ms[i] >= 2 && (best < 0 || ms[i] > ms[best])) best = i;
        if (best < 0) break;
        PWSTR name = NULL;
        if (get && SUCCEEDED(get(h[best], &name)) && name && *name) fprintf(stderr, " %ls %.0f,", name, ms[best]);
        else fprintf(stderr, " thread %lu %.0f,", tid[best], ms[best]);
        if (name) LocalFree(name);
        ms[best] = 0;
    }
    fprintf(stderr, "\n");
}

static volatile LONG64 g_last_frame_qpc; /* HITCHLOG's stall watcher: when the last new frame came */
static DWORD WINAPI stall_watch(void *p) { /* HITCHLOG: a race 35 ms without a new frame: where the guest threads are */
    (void)p;
    thread_name("stall watch");
    LARGE_INTEGER hz;
    QueryPerformanceFrequency(&hz);
    LONG64 dumped = 0;
    for (;;) {
        Sleep(5);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONG64 last = g_last_frame_qpc;
        if (!last || last == dumped || !forza_racing() || (now.QuadPart - last) * 1000 / hz.QuadPart < 35) continue;
        dumped = last;
        fprintf(stderr, "[stall] %lld ms without a frame so far:\n", (long long)((now.QuadPart - last) * 1000 / hz.QuadPart));
        guest_threads_report("stall");
        nv2a_brief();
        static const char *const names[] = {"gpu", "texture pack", "shader"};
        profile_stacks(names, 3);
    }
}

static void hitch_check(void) {
    static LARGE_INTEGER hz, last, logged;
    static uint32_t compiles, uploads, targets, loads, evictions;
    static int64_t tex_ticks;
    LARGE_INTEGER now;
    if (!hz.QuadPart) QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&now);
    uint32_t tl, te;
    int queued;
    texpack_stats(&tl, &te, &queued);
    double gap = last.QuadPart ? (now.QuadPart - last.QuadPart) * 1000.0 / hz.QuadPart : 0;
    static int hitchlog = -1;
    if (hitchlog < 0 && (hitchlog = getenv("HITCHLOG") != NULL)) CloseHandle(CreateThread(NULL, 0, stall_watch, NULL, 0, NULL));
    g_last_frame_qpc = now.QuadPart;
    if (gap > 50 && (now.QuadPart - logged.QuadPart) > hz.QuadPart) {
        fprintf(stderr, "[hitch] %.0f ms between frames on %s: %u shaders compiled, %u textures decoded (%.1f ms), %u "
                "render targets made, texture pack %u loaded / %u dropped (%d waiting)\n", gap,
                *forza_screen() ? forza_screen() : "?", g_compiles_made - compiles, g_tex_uploads - uploads,
                (g_tex_ticks - tex_ticks) * 1000.0 / hz.QuadPart, g_targets_made - targets, tl - loads, te - evictions,
                queued);
        logged = now;
        if (hitchlog) hitch_threads(1, gap);
    } else if (hitchlog) hitch_threads(0, 0);
    last = now, compiles = g_compiles_made, uploads = g_tex_uploads, targets = g_targets_made, loads = tl,
    evictions = te, tex_ticks = g_tex_ticks;
}
/* the graphics card's pace (#51): an event ahead of each Present. Nothing else holds the port to the card (the game's
 * fences are answered once its commands are recorded, and Present never waits), so at a frame rate above what the card
 * manages its queue only grew: 1 picture a second, then the driver blocked and the game stopped too */
static ID3D11Query *g_pace[2];
static uint32_t g_paced;
static void pace_mark(void) {
    ID3D11Query **q = &g_pace[g_paced++ & 1];
    D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
    if (!*q) ID3D11Device_CreateQuery(g_dev, &qd, q);
    if (*q) ID3D11DeviceContext1_End(g_ctx, (ID3D11Asynchronous *)*q);
}
/* the card has not finished the present before last: the next picture and the game's next frame wait (with the GPU
 * lock held; not for a lost device, which answers with an error) */
int render_behind(void) {
    ID3D11Query *q = g_pace[g_paced & 1];
    return q && ID3D11DeviceContext1_GetData(g_ctx, (ID3D11Asynchronous *)q, NULL, 0, 0) == S_FALSE;
}
void render_skip(void) { g_frame++; } /* a vblank without a present: textures are still looked at again */

static void present(uint32_t addr) {
    /* PRESENTLOG=1 (a test): every 180 presents, the average ms of each step (PMARK) */
    static int plog = -1, pn;
    static double pt[6];
    static LARGE_INTEGER pf, pq0;
    LARGE_INTEGER pq;
    if (plog < 0) plog = getenv("PRESENTLOG") != NULL, QueryPerformanceFrequency(&pf);
#define PMARK(i) if (plog) QueryPerformanceCounter(&pq), pt[i] += (double)(pq.QuadPart - pq0.QuadPart) * 1000 / pf.QuadPart, pq0 = pq
    if (plog) QueryPerformanceCounter(&pq0);
    static uint32_t last_addr, newest; /* newest: the latest scene shown (Snapshot.nth) */
    static int frame, shot = -2, live; /* live: the frame shown is that scene's */
    static char screen[64]; /* the screen on top, for resolve()'s waiting */
    if (strncmp(screen, forza_screen(), sizeof screen - 1)) strncpy(screen, forza_screen(), sizeof screen - 1), g_scene_frame = g_frame;
    static int mouse;
    if (mouse != mouse_use()) mouse = mouse_use(), PostMessageA(g_hwnd, WM_APP + 1, 0, 0); /* the cursor goes or comes back */
    static ID3D11Texture2D *composed;
    static ID3D11ShaderResourceView *composed_srv;
    static UINT cw, ch;
    static int chdr;
    if (shot == -2) shot = getenv("SCREENSHOT") ? atoi(getenv("SCREENSHOT")) : -1;
    if (frame % 15 == 0 && texpack_poll_keys()) render_texpack(1);
    texture_age();
    if (frame % 15 == 0 && DeleteFileA("build/wbuf.now")) fprintf(stderr, "[render] w-buffer %s\n", (g_wbuf ^= 1) ? "on" : "off");
    if (frame % 15 == 0 && DeleteFileA("build/rt.now")) shot = frame + 1; /* SCREENSHOT's pictures of the next frame, now */
    PMARK(0); /* the texture pack's keys, textures aged, trigger files */
    RECT cr;
    GetClientRect(g_hwnd, &cr);
    if (cr.right <= 0 || cr.bottom <= 0) { /* minimised */
        pace_mark(); /* the game draws on */
        live = 0;    /* the next one shown may be another in the same buffer */
        g_frame++;
        return;
    }
    UINT sw = cr.right, sh = cr.bottom;
    float white, peak;
    window_size(sw, sh, &white, &peak);
    float aspect = g_wide ? 16.0f / 9 * g_widen : 4.0f / 3;
    D3D11_VIEWPORT vp = {0, 0, (float)sw, (float)sh, 0, 1};
    if (vp.Width > vp.Height * aspect) vp.Width = roundf(vp.Height * aspect), vp.TopLeftX = floorf((sw - vp.Width) / 2);
    else vp.Height = roundf(vp.Width / aspect), vp.TopLeftY = floorf((sh - vp.Height) / 2); /* whole pixels, for FSR 1 */
    Target *t = find_target(addr, 0);
    if (t) g_present_w = t->w, g_present_h = t->h, g_present_hw = t->hw; /* the scene is a target at least this size */
    UINT w = t ? t->hw : (UINT)(640 * RENDER_SCALE * g_widen), h = t ? t->hh : 480 * RENDER_SCALE;
    int hdr = t ? t->hdr : g_hdr;
    /* a window as tall as the frame but a hair too narrow (1706x960, 2292x960 with ULTRAWIDE) left the picture a line or two
     * short, too few for FSR 1: it gets the frame's lines */
    if (vp.Height < h && h - vp.Height <= 2 && h <= sh) vp.Height = (float)h, vp.TopLeftY = floorf((sh - vp.Height) / 2);
    if (!composed || w != cw || h != ch || hdr != chdr) {
        if (composed) ID3D11ShaderResourceView_Release(composed_srv), ID3D11Texture2D_Release(composed);
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, SCREEN_FORMAT(hdr), {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &composed)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)composed, NULL, &composed_srv)))
            fail("composed frame", 0);
        cw = w, ch = h, chdr = hdr;
        fprintf(stderr, "[render] presenting %ux%u frames\n", t ? t->w : 640, h / RENDER_SCALE);
    }
    ID3D11Texture2D *back;
    PMARK(1); /* the window, the frame's target and its composed copy */
    if (FAILED(IDXGISwapChain1_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&back))) {
        /* the driver went and the window changed size before Present could say so: it has no buffers any more */
        if (ID3D11Device_GetDeviceRemovedReason(g_dev) != S_OK) fail("GetBuffer", 0);
        return;
    }
    static Surf picture; /* HDR: what follows draws in colours as displayed here; hdr_encode makes the window's of it */
    ID3D11Texture2D *window = NULL;
    if (g_hdr) {
        surf(&picture, sw, sh, SCREEN_FORMAT(1), D3D11_BIND_RENDER_TARGET);
        if (picture.rtv) window = back, back = picture.tex, ID3D11Texture2D_AddRef(back);
    }
    if (t) {
        D3D11_BOX box = {0, 0, 0, w, h, 1};
        ID3D11DeviceContext1_CopySubresourceRegion(g_ctx, (ID3D11Resource *)composed, 0, 0, 0, 0,
                                                   (ID3D11Resource *)t->tex, 0, &box);
    }
    composite_overlay(composed, t ? t->srv : NULL);
    if (g_menu_sides < 0) g_menu_sides = cfg_get("MENUSIDES", "menusides", 1);
    if (g_widen > 1 && g_menu_sides && g_frame - g_wide3d_frame > (uint32_t)g_vblank_hz / 5 && !forza_race_view())
        menu_sides(composed, composed_srv, w, h);
    PMARK(2); /* the back buffer, the frame copied, the overlay */
    ID3D11RenderTargetView *back_rtv;
    if (SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)back, NULL, &back_rtv))) {
        static const float black[4] = {0, 0, 0, 1}; /* the bars around the picture */
        ID3D11DeviceContext1_ClearRenderTargetView(g_ctx, back_rtv, black);
        ID3D11RenderTargetView_Release(back_rtv);
    }
    /* a frame at least twice the window's size each way is anti-aliased by shrinking it: DLSS or FSR 3 would run at
     * the frame's size (DLAA at 7680x4320 for 1080i at scale 4: ~99 new frames a second against 144 without) to be
     * shrunk anyway; they, their motion vectors and the jitter rest meanwhile */
    g_supersampled = vp.Width * 2 <= w && vp.Height * 2 <= h;
    g_out_w = (UINT)vp.Width, g_out_h = (UINT)vp.Height;
    if (g_out_w < w || g_out_h < h) g_out_w = w, g_out_h = h;
    /* a menu comes in the buffers the last scene was in, whose motion is still kept under their addresses: a frame's own is
     * newer than any shown before. The same address again is the same frame (nv2a_flip_count cannot tell: the driver writes
     * the address at every vblank), unless a video plays over it */
    const Snapshot *snap = t && !g_ov.on ? scene_of(t->addr) : NULL;
    live = snap && (snap->nth > newest || (live && addr == last_addr));
    if (live) newest = snap->nth;
    else snap = NULL;
    static int show_mv = -1; /* MVSHOW=1: the scene's motion instead of the picture (red right, green down, x40) */
    if (show_mv < 0) show_mv = getenv("MVSHOW") != NULL;
    if (show_mv && snap) {
        static ID3D11PixelShader *mvps;
        if (!mvps)
            mvps = pixel_shader("Texture2D t : register(t0); SamplerState s : register(s0);"
                                " float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
                                " float2 m = t.Sample(s, uv).xy * 40; return float4(max(m.x, 0) + max(-m.y, 0),"
                                " max(m.y, 0) + max(-m.y, 0) * 0.5, max(-m.x, 0), 1); }");
        ID3D11RenderTargetView *brtv;
        if (SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)back, NULL, &brtv)))
            pass(brtv, &vp, mvps, snap->mv_srv, NULL, 0), ID3D11RenderTargetView_Release(brtv);
    } else if (g_fsr >= 2 && !g_supersampled && snap && temporal(back, &vp, composed, composed_srv, w, h, snap, hdr)) {
    } else if (g_fsr && vp.Width >= w && vp.Height >= h && (vp.Width > w || vp.Height > h)) fsr(back, &vp, composed_srv, w, h, hdr);
    else downsample(back, &vp, composed_srv, w, h, 0, 0);
    PMARK(3); /* cleared, then scaled to the window (upscaler, FSR 1 or shrunk) */
    photo_frame(back, &vp, composed_srv, w, h);
    version_text(back, sw, sh);
    achieve_toast(back, sw, sh);
    if (t && (frame++ == shot || DeleteFileA("build/targets.now"))) { /* or once build/targets.now is created */
        screenshot(back, "build/frame.bmp");
        for (int i = 0; i < MAX_TARGETS; i++)
            if (g_targets[i].tex && !g_targets[i].depth) {
                char path[64];
                snprintf(path, sizeof path, "build/rt_%08X.bmp", g_targets[i].addr);
                screenshot(g_targets[i].tex, path);
            }
    }
    { /* SHOTEVERY=<n>: also save the screen every n frames to build/shot_<frame>.bmp */
        static int every = -2;
        if (every == -2) every = getenv("SHOTEVERY") ? atoi(getenv("SHOTEVERY")) : 0;
        if (every > 0 && frame % every == 0) {
            char path[64];
            snprintf(path, sizeof path, "build/shot_%d.bmp", frame);
            screenshot(back, path);
        }
    }
    if (window) {
        ID3D11RenderTargetView *rtv;
        if (SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)window, NULL, &rtv)))
            hdr_encode(rtv, sw, sh, picture.srv, white, peak), ID3D11RenderTargetView_Release(rtv);
        ID3D11Texture2D_Release(window);
    }
    ID3D11Texture2D_Release(back);
    if (addr != last_addr) hitch_check(); /* the game flips between buffers: a new address is a new frame */
    g_new += addr != last_addr, last_addr = addr;
    g_frame++;
    /* pacing comes from the emulated vblank, and this thread holds the guest lock: never wait for the display (above
     * its refresh, a waiting present held the lock nearly always and the game stopped); a frame it has no room for is
     * dropped, the next vblank brings a newer one */
    PMARK(4); /* the version, the achievement pop-up, screenshots */
    pace_mark();
    HRESULT hr = IDXGISwapChain1_Present(g_swap, 0, DXGI_PRESENT_DO_NOT_WAIT);
    /* the driver was updated, or hung and was restarted: without this the game went on behind a picture that stood still */
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) fail("Present", hr);
    if (hr != DXGI_ERROR_WAS_STILL_DRAWING) g_shown++;
    PMARK(5); /* Present */
    if (plog && ++pn == 180) {
        fprintf(stderr, "[present] ms each: housekeeping %.2f, target %.2f, copy+overlay %.2f, scale %.2f, extras %.2f, Present %.2f\n",
                pt[0] / pn, pt[1] / pn, pt[2] / pn, pt[3] / pn, pt[4] / pn, pt[5] / pn);
        pn = 0, memset(pt, 0, sizeof pt);
    }
#undef PMARK
}

/* FPSLOG=1: every 2 s, the presents per second, how evenly they come (average and worst spacing, how many over 20 ms)
 * and the time spent presenting each */
void render_present(uint32_t addr) {
    static int log = -1, n, slow;
    static LARGE_INTEGER f, t0, last;
    static double worst, busy;
    if (log < 0) log = getenv("FPSLOG") != NULL, QueryPerformanceFrequency(&f);
    if (!log) {
        present(addr);
        return;
    }
    LARGE_INTEGER start, end;
    QueryPerformanceCounter(&start);
    present(addr);
    QueryPerformanceCounter(&end);
    busy += (end.QuadPart - start.QuadPart) * 1000.0 / f.QuadPart;
    /* what the screen made of the presents: a refresh that showed the last one again (repeated), or a present replaced
     * before any refresh showed it (dropped). Each present on a refresh of its own is neither. */
    static DXGI_FRAME_STATISTICS was;
    static int repeated, dropped, phase[8];
    double vb, real;
    if (display_vblank(&vb, &real)) { /* where in the refresh the present came, eighths after the screen's vblank */
        double ph = fmod(start.QuadPart * 1000.0 / f.QuadPart - vb, real) / real;
        phase[(int)((ph < 0 ? ph + 1 : ph) * 8) & 7]++;
    }
    DXGI_FRAME_STATISTICS st;
    if (SUCCEEDED(IDXGISwapChain1_GetFrameStatistics(g_swap, &st))) {
        if (was.PresentCount && st.PresentCount != was.PresentCount) {
            int dp = (int)(st.PresentCount - was.PresentCount), dr = (int)(st.PresentRefreshCount - was.PresentRefreshCount);
            if (dp < 0 || dr < 0 || dr > 1000) { /* the window went to another screen: its own refresh count */
            } else if (dr > dp) repeated += dr - dp;
            else dropped += dp - dr;
        }
        was = st;
    }
    if (last.QuadPart) {
        double ms = (start.QuadPart - last.QuadPart) * 1000.0 / f.QuadPart;
        if (ms > worst) worst = ms;
        slow += ms > 20, n++;
        static int all = -1; /* FPSLOG=2: every spacing too */
        if (all < 0) all = atoi(getenv("FPSLOG")) == 2;
        if (all) fprintf(stderr, "[fps] %.1f%s", ms, n % 20 ? "" : "\n");
    } else t0 = start;
    last = start;
    double span = (start.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    if (span >= 2000 && n) {
        static int64_t push0;
        static uint32_t uploads0;
        int64_t push = nv2a_push_ticks();
        fprintf(stderr, "[fps] %.1f presents/s (%.1f shown, %.1f new), %.1f ms apart (worst %.1f, %d over 20 ms), %.2f ms presenting, "
                "%.2f ms of push buffer (%.2f ms hashing %.1f MB of textures, %u decoded); %d shaders compiled in %.0f ms; "
                "screen: %d refreshes repeated, %d presents dropped, phase %d %d %d %d %d %d %d %d\n",
                n * 1000.0 / span, g_shown * 1000.0 / span, g_new * 1000.0 / span, span / n, worst, slow, busy / n,
                (push - push0) * 1000.0 / f.QuadPart / n, g_hash_ticks * 1000.0 / f.QuadPart / n, g_hash_bytes / 1e6 / n,
                g_tex_uploads - uploads0, (int)g_compiles, g_compile_ticks * 1000.0 / f.QuadPart, repeated, dropped,
                phase[0], phase[1], phase[2], phase[3], phase[4], phase[5], phase[6], phase[7]);
        repeated = dropped = 0, memset(phase, 0, sizeof phase);
        n = slow = 0, worst = busy = 0, t0 = start, push0 = push, g_hash_ticks = g_hash_bytes = 0, g_shown = g_new = 0;
        uploads0 = g_tex_uploads;
        g_compiles = 0, g_compile_ticks = 0;
    }
}
