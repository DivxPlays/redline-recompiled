/* Photo Mode in replays, and the pictures it and the screenshot key save.
 *
 * The game has a free camera its makers flew and never shipped a way to (CCamFree, number 5 of its 18 cameras). Photo
 * Mode pauses the replay as its own Pause button does, switches to that camera where the picture is now, and flies it:
 * the game draws new frames while paused. A switch of theirs (HIDDEN) leaves out all the replay draws over the picture.
 * hle_xinput.c has the keys and buttons, render.c takes the finished frame and hands it here to become a PNG. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <wincodec.h>

#include "photo.h"
#include "xbox.h"

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

/* ---------------- the camera (the game's thread) ---------------- */

#define FREE_CAM 5
#define PIT_CAM 17        /* the game holds on to it for the whole pit stop */
#define PIT_STOP 0x3278u  /* in a car: 1 and 2 a stop, 3 driving out, 0 none */
#define TIME_SCALE 0x595870u /* 1, or 0 while the replay is paused */
#define SOUND 0x5759F8u      /* what the replay's Pause stops with it: 0x19FB0(0) stops, 0x1A060() goes on */
#define HIDDEN 0x588B10u     /* the replay overlay draws nothing: no bar, black bands or telemetry */
/* the camera manager: the camera in use (+0x50 its number), its view matrix (+0x10, its forward the third column) and
 * place (+0xCC0). The free camera, in it: place +4, forward +0x10, field of view up and down +0x1C, roll +0x20 */
#define FREE_AT 0x2BCu

enum { OFF, WANTED, ON, LEAVING };
static volatile LONG g_photo;
static uint32_t g_mgr;         /* the camera manager Photo Mode is in */
static uint32_t g_camera;      /* the replay's camera before it */
static float g_time;           /* TIME_SCALE before it: 0, the player had paused the replay */
static float g_yaw, g_pitch, g_reach;
static LARGE_INTEGER g_last;
static PhotoMove g_move;

extern GuestFn o_000D9950;

int photo_on(void) { return g_photo != OFF; }
void photo_toggle(void) { g_photo = g_photo == OFF ? WANTED : g_photo == WANTED ? OFF : LEAVING; }
void photo_move(const PhotoMove *m) { g_move = *m; }

void photo_stop(void) { /* the replay is no longer on top, whatever ended it: its camera manager may be gone */
    if (g_photo == OFF) return;
    M8(HIDDEN) = 0;
    g_photo = OFF;
}

static void use_camera(X86Ctx *c, uint32_t mgr, uint32_t car, uint32_t n) { /* as the replay's Change Camera does */
    uint32_t a[3] = {n, car, 0};
    c->ecx = mgr;
    guest_call(c, 0xD7980, 3, a);
}

static void aim(uint32_t cam, uint32_t car) { /* flying goes on from where the free camera is */
    g_yaw = atan2f(MF32(cam + 0x10), MF32(cam + 0x18)), g_pitch = atan2f(MF32(cam + 0x14), hypotf(MF32(cam + 0x10), MF32(cam + 0x18)));
    float d[3];
    for (int i = 0; i < 3; i++) d[i] = MF32(cam + 4 + 4 * i) - MF32(car + 0x14 + 4 * i);
    g_reach = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(g_reach > 100)) g_reach = 100; /* metres from the car it may fly: a TV camera can start further off */
}

static void enter(X86Ctx *c, uint32_t mgr, uint32_t car) {
    uint32_t cam = mgr + FREE_AT, zero = 0;
    float at[6] = {MF32(mgr + 0xCC0), MF32(mgr + 0xCC4), MF32(mgr + 0xCC8), MF32(mgr + 0x18), MF32(mgr + 0x28), MF32(mgr + 0x38)};
    float view[3], len = at[3] * at[3] + at[4] * at[4] + at[5] * at[5];
    int fov = forza_view(view);
    g_mgr = mgr, g_camera = M32(mgr + 0x50);
    use_camera(c, mgr, car, FREE_CAM); /* ahead of the car, looking back at it; then where the picture is taken from now */
    if (len > 0.5f && len < 2 && isfinite(at[0] + at[1] + at[2]))
        for (int i = 0; i < 3; i++) MF32(cam + 4 + 4 * i) = at[i], MF32(cam + 0x10 + 4 * i) = at[3 + i];
    if (fov) MF32(cam + 0x1C) = view[0];
    aim(cam, car);
    if ((g_time = MF32(TIME_SCALE)) != 0) {
        c->ecx = SOUND;
        guest_call(c, 0x19FB0, 1, &zero);
        MF32(TIME_SCALE) = 0;
    }
    M8(HIDDEN) = 1;
    QueryPerformanceCounter(&g_last);
    g_photo = ON;
}

static void leave(X86Ctx *c, uint32_t mgr, uint32_t car) {
    use_camera(c, mgr, car, g_camera);
    if (g_time != 0) {
        c->ecx = SOUND;
        guest_call(c, 0x1A060, 0, NULL);
        MF32(TIME_SCALE) = g_time;
    }
    M8(HIDDEN) = 0;
    g_photo = OFF;
}

/* dt seconds of the player's input, within reach of the car at `car`. Ahead is level wherever it looks: the TV cameras
 * look down a little, and following that soon ended under the track */
static void fly(uint32_t cam, uint32_t car, const PhotoMove *m, float dt) {
    float fov = MF32(cam + 0x1C) * expf(-m->zoom * dt), look = 1.6f * fov * dt; /* zoomed in, it turns as much slower */
    fov = fov < 0.09f ? 0.09f : fov > 1.75f ? 1.75f : fov;                      /* 5 to 100 degrees */
    g_yaw += m->turn * look, g_pitch += m->pitch * look;
    g_pitch = g_pitch < -1.5f ? -1.5f : g_pitch > 1.5f ? 1.5f : g_pitch;
    float f[3] = {sinf(g_yaw) * cosf(g_pitch), sinf(g_pitch), cosf(g_yaw) * cosf(g_pitch)};
    float ahead[3] = {sinf(g_yaw), 0, cosf(g_yaw)}, side[3] = {ahead[2], 0, -ahead[0]}, step = 20 * dt, d[3], far2 = 0; /* 20 m/s at most */
    for (int i = 0; i < 3; i++) {
        d[i] = MF32(cam + 4 + 4 * i) + (ahead[i] * m->ahead + side[i] * m->side + (i == 1) * m->up) * step - MF32(car + 0x14 + 4 * i);
        far2 += d[i] * d[i];
    }
    float k = far2 > g_reach * g_reach ? g_reach / sqrtf(far2) : 1;
    for (int i = 0; i < 3; i++) MF32(cam + 4 + 4 * i) = MF32(car + 0x14 + 4 * i) + d[i] * k, MF32(cam + 0x10 + 4 * i) = f[i];
    MF32(cam + 0x1C) = fov;
    MF32(cam + 0x20) = m->level ? 0 : MF32(cam + 0x20) + m->tilt * 0.6f * dt;
}

/* 0xD9950, the camera manager's update, each frame of a race or replay, paused too (thiscall: the car, the time step,
 * the input) */
void hle_ForzaCameras(X86Ctx *c) {
    uint32_t mgr = c->ecx, car = M32(c->esp + 4);
    int moved = 0;
    if (g_photo == WANTED && car) {
        uint32_t stop = M32(car + PIT_STOP);
        if (M32(mgr + 0x50) == PIT_CAM || stop == 1 || stop == 2) g_photo = OFF;
        else enter(c, mgr, car);
    }
    else if (g_photo == LEAVING && mgr == g_mgr) leave(c, mgr, car);
    if (g_photo == ON && mgr == g_mgr) {
        LARGE_INTEGER now, hz;
        QueryPerformanceCounter(&now), QueryPerformanceFrequency(&hz);
        float dt = (float)(now.QuadPart - g_last.QuadPart) / hz.QuadPart;
        g_last = now;
        moved = M32(mgr + 0x58) != car; /* Change Car, chosen just before: the game starts the camera again there */
        if (!moved) fly(mgr + FREE_AT, car, &g_move, dt < 0.1f ? dt : 0.1f);
    }
    look_cameras(mgr, MF32(c->esp + 8), M32(c->esp + 12));
    c->ecx = mgr;
    o_000D9950(c);
    if (moved) aim(mgr + FREE_AT, car);
}

/* ---------------- the pictures ---------------- */

static volatile LONG g_take, g_saving; /* a picture is wanted; pictures being written */
static volatile LONG g_note;           /* 1 the last was saved, 2 it was not */
static volatile ULONGLONG g_note_at;

void photo_take(void) { InterlockedExchange(&g_take, 1); }
int photo_wanted(void) { return InterlockedExchange(&g_take, 0); }

static int photo_folder(wchar_t dir[MAX_PATH]) { /* Pictures\Redline Recompiled, made if missing (PHOTODIR: a test's) */
    wchar_t pictures[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"PHOTODIR", dir, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        if (FAILED(SHGetFolderPathW(NULL, CSIDL_MYPICTURES | CSIDL_FLAG_CREATE, NULL, 0, pictures)) ||
            _snwprintf(dir, MAX_PATH, L"%ls\\Redline Recompiled", pictures) < 0)
            return 0;
        dir[MAX_PATH - 1] = 0;
    }
    return CreateDirectoryW(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static int new_file(wchar_t path[MAX_PATH]) { /* "Redline 2026-12-23 14-05-33.png", or " (2)" for that second's next */
    wchar_t dir[MAX_PATH];
    SYSTEMTIME t;
    GetLocalTime(&t);
    if (!photo_folder(dir)) return 0;
    for (int i = 1; i < 100; i++) {
        wchar_t again[8] = L"";
        if (i > 1) _snwprintf(again, 8, L" (%d)", i);
        if (_snwprintf(path, MAX_PATH, L"%ls\\Redline %04d-%02d-%02d %02d-%02d-%02d%ls.png", dir, t.wYear, t.wMonth, t.wDay,
                       t.wHour, t.wMinute, t.wSecond, again) < 0)
            return 0;
        HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) return CloseHandle(h), 1;
        if (GetLastError() != ERROR_FILE_EXISTS) return 0;
    }
    return 0;
}

/* a picture as 24-bit PNG: the frame's alpha says nothing about it */
static int photo_write(const wchar_t *path, const uint8_t *px, uint32_t pitch, uint32_t w, uint32_t h) {
    enum { ROWS = 64 };
    IWICImagingFactory *wic = NULL;
    IWICStream *file = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    WICPixelFormatGUID bgr = GUID_WICPixelFormat24bppBGR;
    uint32_t stride = w * 3;
    uint8_t *row = malloc((size_t)stride * ROWS);
    int ok = row && SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic)) &&
             SUCCEEDED(IWICImagingFactory_CreateStream(wic, &file)) &&
             SUCCEEDED(IWICStream_InitializeFromFilename(file, path, GENERIC_WRITE)) &&
             SUCCEEDED(IWICImagingFactory_CreateEncoder(wic, &GUID_ContainerFormatPng, NULL, &enc)) &&
             SUCCEEDED(IWICBitmapEncoder_Initialize(enc, (IStream *)file, WICBitmapEncoderNoCache)) &&
             SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(enc, &frame, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Initialize(frame, NULL)) &&
             SUCCEEDED(IWICBitmapFrameEncode_SetSize(frame, w, h)) && SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(frame, &bgr)) &&
             IsEqualGUID(&bgr, &GUID_WICPixelFormat24bppBGR);
    for (uint32_t y = 0; ok && y < h; y += ROWS) {
        uint32_t n = h - y < ROWS ? h - y : ROWS;
        for (uint32_t j = 0; j < n; j++) {
            const uint8_t *s = px + (size_t)(y + j) * pitch;
            uint8_t *d = row + (size_t)j * stride;
            for (uint32_t x = 0; x < w; x++, s += 4, d += 3) d[0] = s[0], d[1] = s[1], d[2] = s[2];
        }
        ok = SUCCEEDED(IWICBitmapFrameEncode_WritePixels(frame, n, stride, n * stride, row));
    }
    ok = ok && SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) && SUCCEEDED(IWICBitmapEncoder_Commit(enc));
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (file) IWICStream_Release(file);
    if (wic) IWICImagingFactory_Release(wic);
    free(row);
    return ok;
}

static void note(int n) { g_note_at = GetTickCount64(), InterlockedExchange(&g_note, n); }
void photo_failed(void) { note(2); }

static DWORD WINAPI save(void *arg) {
    Photo *p = arg;
    wchar_t path[MAX_PATH];
    thread_name("photo");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int made = new_file(path), ok = made && photo_write(path, p->px, p->pitch, p->w, p->h);
    if (made && !ok) DeleteFileW(path); /* a full disk: no half picture */
    CoUninitialize();
    fprintf(stderr, "[photo] %ux%u %s\n", p->w, p->h, ok ? "saved" : "could not be saved");
    note(ok ? 1 : 2);
    InterlockedExchange(&p->done, 1);
    InterlockedDecrement(&g_saving);
    return 0;
}

void photo_save(Photo *p) { /* its pixels stay the caller's, and must stay, until p->done */
    p->done = 0;
    InterlockedIncrement(&g_saving);
    HANDLE t = CreateThread(NULL, 0, save, p, CREATE_SUSPENDED, NULL);
    if (!t) {
        photo_failed();
        p->done = 1;
        InterlockedDecrement(&g_saving);
        return;
    }
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); /* the game first */
    ResumeThread(t);
    CloseHandle(t);
}

void photo_finish(void) { /* the game is closing: a picture being written gets the time to be whole */
    for (int i = 0; g_saving && i < 500; i++) Sleep(10);
}

const char *photo_note(void) { /* what became of the last picture, for a few seconds */
    int n = g_note;
    if (!n || GetTickCount64() - g_note_at > 4000) return "";
    return n == 1 ? "Saved in Pictures\\Redline Recompiled" : "The picture could not be saved: is the disk full?";
}
