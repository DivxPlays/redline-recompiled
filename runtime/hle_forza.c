/* Forza-specific host replacements: the enhancements that need the game's own code to choose differently. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#define COBJMACROS
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>

#include "xbox.h"

#define ARG(i) M32(c->esp + 4 + 4 * (i))

/* 0x1D96C0, bool __thiscall DisplayMode::Supported(max_width): the check Forza's display-mode picker (0x1DA960) runs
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

/* Frame rate (FRAME RATE: 30, 60, 120, 144). Forza paces itself by three values: the refresh rate (0x554F30: 60, 50
 * for PAL), vblanks per frame (0x554F24, 2 in the image), and from them D3D's presentation interval (0x1D95C0 builds
 * TWO_OR_IMMEDIATE into 0x5DA300, which 0x3B84B0 copies to D3D's 0x3C8F2C) and each frame's time step (0x1D9D10:
 * vblanks per frame / refresh, frame-time mode 0 at 0x5188FC): a fixed 1/30 s, so the game is locked at 30 and a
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

enum { STDB_BLOCK = 512, STDB_MAX_SONGS = 500, STDB_SONGS_PER_GROUP = 6, STDB_MAX_GROUPS = 84 };

typedef struct {
    char name[MAX_PATH];
} MusicTrack;

static int music_track_compare(const void *a, const void *b) {
    int folded = _stricmp(((const MusicTrack *)a)->name, ((const MusicTrack *)b)->name);
    return folded ? folded : strcmp(((const MusicTrack *)a)->name, ((const MusicTrack *)b)->name);
}

static void put_u32(uint8_t *dst, uint32_t value) { memcpy(dst, &value, sizeof value); }

static void put_wstr(uint8_t *dst, size_t max_chars, const char *src) {
    WCHAR wide[ MAX_PATH ];
    int count = MultiByteToWideChar(CP_ACP, 0, src, -1, wide, MAX_PATH);
    if (!count) return;
    WCHAR *dot = wcsrchr(wide, L'.');
    if (dot) *dot = 0;
    wcsncpy((WCHAR *)dst, wide, max_chars - 1);
}

static uint32_t music_duration_ms(const char *path) {
    WCHAR wide[MAX_PATH];
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH)) return 0;
    IMFSourceReader *reader = NULL;
    PROPVARIANT value;
    PropVariantInit(&value);
    uint32_t result = 0;
    if (SUCCEEDED(MFCreateSourceReaderFromURL(wide, NULL, &reader)) &&
        SUCCEEDED(IMFSourceReader_GetPresentationAttribute(reader, MF_SOURCE_READER_MEDIASOURCE,
                                                             &MF_PD_DURATION, &value)) &&
        value.vt == VT_UI8) {
        uint64_t ms = value.uhVal.QuadPart / 10000;
        result = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
    }
    PropVariantClear(&value);
    if (reader) IMFSourceReader_Release(reader);
    return result;
}

static int music_ext_supported(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && (!_stricmp(dot, ".wma") || !_stricmp(dot, ".mp3"));
}

/* Add one correctly escaped Windows argv element to the CreateProcess command line. */
static int ffmpeg_arg(char *cmd, size_t cap, size_t *used, const char *arg) {
    if (*used + 2 >= cap) return 0;
    cmd[(*used)++] = '"';
    size_t slashes = 0;
    for (const char *p = arg;; p++) {
        if (*p == '\\') { slashes++; continue; }
        if (*p == '"') {
            while (slashes) {
                if (*used + 2 >= cap) return 0;
                cmd[(*used)++] = '\\'; cmd[(*used)++] = '\\'; slashes--;
            }
            if (*used + 2 >= cap) return 0;
            cmd[(*used)++] = '\\'; cmd[(*used)++] = '"';
            continue;
        }
        if (!*p) {
            while (slashes) {
                if (*used + 2 >= cap) return 0;
                cmd[(*used)++] = '\\'; cmd[(*used)++] = '\\'; slashes--;
            }
            break;
        }
        while (slashes) {
            if (*used + 1 >= cap) return 0;
            cmd[(*used)++] = '\\'; slashes--;
        }
        if (*used + 2 >= cap) return 0;
        cmd[(*used)++] = *p;
    }
    if (*used + 3 >= cap) return 0;
    cmd[(*used)++] = '"'; cmd[(*used)++] = ' '; cmd[*used] = 0;
    return 1;
}

static int music_ffmpeg_path(char *out, size_t cap) {
    char root[MAX_PATH], pattern[MAX_PATH];
    /* The launcher starts Redline with its own build directory as the working directory. */
    snprintf(root, sizeof root, "ffmpeg");
    snprintf(pattern, sizeof pattern, "%s\\*", root);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            snprintf(out, cap, "%s\\%s\\bin\\ffmpeg.exe", root, fd.cFileName);
            if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) { FindClose(h); return 1; }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    snprintf(root, sizeof root, "%s\\..\\build\\ffmpeg", guest_path_root());
    snprintf(pattern, sizeof pattern, "%s\\*", root);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            snprintf(out, cap, "%s\\%s\\bin\\ffmpeg.exe", root, fd.cFileName);
            if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) { FindClose(h); return 1; }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    snprintf(out, cap, "%s\\ffmpeg.exe", root);
    if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return 1;
    DWORD n = SearchPathA(NULL, "ffmpeg.exe", NULL, (DWORD)cap, out, NULL);
    return n && n < cap;
}

static DWORD music_encode_xbox(const char *ffmpeg, const char *src, const char *dst) {
    char cmd[MAX_PATH * 5] = {0};
    size_t used = 0;
    const char *args[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-i", src, "-map",
                          "0:a:0", "-vn", "-c:a", "wmav2", "-b:a", "128k", "-ar", "44100", "-ac", "2",
                          "-f", "asf", dst};
    for (size_t i = 0; i < sizeof args / sizeof args[0]; i++)
        if (!ffmpeg_arg(cmd, sizeof cmd, &used, args[i])) return ERROR_INSUFFICIENT_BUFFER;
    STARTUPINFOA si = {.cb = sizeof si, .dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES, .wShowWindow = SW_HIDE,
                       .hStdInput = GetStdHandle(STD_INPUT_HANDLE), .hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE),
                       .hStdError = GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION pi = {0};
    if (!CreateProcessA(ffmpeg, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return GetLastError();
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = ERROR_GEN_FAILURE;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code;
}

static void soundtrack_sync(void) {
    char dir[MAX_PATH];
    cfg_str("musicdir", dir, sizeof dir);
    if (!dir[0]) return;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    MusicTrack tracks[STDB_MAX_SONGS];
    uint32_t n = 0;
    int needs_ffmpeg = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !music_ext_supported(fd.cFileName)) continue;
        if (n == STDB_MAX_SONGS) break;
        strncpy(tracks[n].name, fd.cFileName, sizeof tracks[n].name - 1);
        tracks[n].name[sizeof tracks[n].name - 1] = 0;
        if (_stricmp(strrchr(fd.cFileName, '.'), ".wma")) needs_ffmpeg = 1;
        n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (!n) return;
    qsort(tracks, n, sizeof tracks[0], music_track_compare);

    char ffmpeg[MAX_PATH] = {0};
    if (needs_ffmpeg && !music_ffmpeg_path(ffmpeg, sizeof ffmpeg)) {
        fprintf(stderr, "[forza] custom soundtrack: ffmpeg not found in build\\ffmpeg; cannot convert MP3 tracks\n");
        return;
    }

    char base[MAX_PATH], sub[MAX_PATH];
    snprintf(base, sizeof base, "%s\\..\\hdd", guest_path_root());
    CreateDirectoryA(base, NULL);
    snprintf(base, sizeof base, "%s\\..\\hdd\\Partition1", guest_path_root());
    CreateDirectoryA(base, NULL);
    snprintf(base, sizeof base, "%s\\..\\hdd\\Partition1\\TDATA", guest_path_root());
    CreateDirectoryA(base, NULL);
    snprintf(base, sizeof base, "%s\\..\\hdd\\Partition1\\TDATA\\fffe0000", guest_path_root());
    CreateDirectoryA(base, NULL);
    snprintf(base, sizeof base, "%s\\..\\hdd\\Partition1\\TDATA\\fffe0000\\music", guest_path_root());
    CreateDirectoryA(base, NULL);
    char db[MAX_PATH], tmp[MAX_PATH];
    snprintf(db, sizeof db, "%s\\ST.DB", base);
    snprintf(tmp, sizeof tmp, "%s\\ST.DB.tmp", base);

    uint8_t header[STDB_BLOCK] = {0}, soundtrack[STDB_BLOCK] = {0};
    put_u32(header, 1);
    put_u32(header + 4, 1);
    put_u32(header + 8, 2);
    put_u32(header + 12, 1);
    uint32_t groups = (n + STDB_SONGS_PER_GROUP - 1) / STDB_SONGS_PER_GROUP;
    put_u32(header + 0x19c, n + 1);
    put_u32(soundtrack, 0x00021371);
    put_u32(soundtrack + 4, 1);
    put_u32(soundtrack + 8, n);
    static const WCHAR soundtrack_name[] = L"Custom Music";
    memcpy(soundtrack + 0x160, soundtrack_name, sizeof soundtrack_name);

    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
        fprintf(stderr, "[forza] custom soundtrack: COM initialization failed\n");
        return;
    }
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        fprintf(stderr, "[forza] custom soundtrack: Media Foundation startup failed\n");
        if (com == S_OK || com == S_FALSE) CoUninitialize();
        return;
    }
    FILE *f = fopen(tmp, "wb");
    int ok = f != NULL;
    if (ok) ok = fwrite(header, 1, sizeof header, f) == sizeof header &&
                 fwrite(soundtrack, 1, sizeof soundtrack, f) == sizeof soundtrack;
    /* The Xbox reserves space for 100 soundtrack records before the group table. */
    uint8_t zeroes[STDB_BLOCK] = {0};
    for (unsigned i = 0; ok && i < 99; i++) ok = fwrite(zeroes, 1, sizeof zeroes, f) == sizeof zeroes;

    uint32_t total_ms = 0;
    for (uint32_t group = 0; ok && group < groups; group++) {
        uint8_t record[STDB_BLOCK] = {0};
        put_u32(record, 0x00031073);
        put_u32(record + 4, 1);
        put_u32(record + 8, group);
        put_u32(soundtrack + 12 + group * 4, group);
        snprintf(sub, sizeof sub, "%s\\%04u", base, group);
        if (!CreateDirectoryA(sub, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { ok = 0; break; }
        for (uint32_t slot = 0; slot < STDB_SONGS_PER_GROUP; slot++) {
            uint32_t index = group * STDB_SONGS_PER_GROUP + slot;
            if (index >= n) break;
            uint32_t id = index + 1;
            char src[MAX_PATH], dst[MAX_PATH], encoded[MAX_PATH];
            snprintf(src, sizeof src, "%s\\%s", dir, tracks[index].name);
            snprintf(dst, sizeof dst, "%s\\%08u.wma", sub, id);
            snprintf(encoded, sizeof encoded, "%s\\%08u.tmp.wma", sub, id);
            DeleteFileA(encoded);
            int is_wma = !_stricmp(strrchr(src, '.'), ".wma");
            DWORD encode_error = is_wma ? (CopyFileA(src, encoded, FALSE) ? ERROR_SUCCESS : GetLastError())
                                        : music_encode_xbox(ffmpeg, src, encoded);
            if (encode_error || !MoveFileExA(encoded, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                DWORD error = encode_error ? encode_error : GetLastError();
                DeleteFileA(encoded);
                fprintf(stderr, "[forza] custom soundtrack: could not prepare %s as Xbox WMA v8 (error %lu)\n",
                        src, (unsigned long)error);
                ok = 0;
                break;
            }
            put_u32(record + 0x10 + slot * 4, id);
            uint32_t duration = music_duration_ms(src);
            put_u32(record + 0x28 + slot * 4, duration);
            if (UINT32_MAX - total_ms < duration) total_ms = UINT32_MAX;
            else total_ms += duration;
            put_wstr(record + 0x40 + slot * 64, 32, tracks[index].name);
        }
        if (ok) ok = fwrite(record, 1, sizeof record, f) == sizeof record;
    }
    put_u32(soundtrack + 0x15c, total_ms);
    /* Rewrite the soundtrack record now that its group indexes and total duration are known. */
    if (ok && fseek(f, STDB_BLOCK, SEEK_SET) == 0)
        ok = fwrite(soundtrack, 1, sizeof soundtrack, f) == sizeof soundtrack;
    else ok = 0;
    if (f && fclose(f) != 0) ok = 0;
    MFShutdown();
    if (com == S_OK || com == S_FALSE) CoUninitialize();
    if (ok && MoveFileExA(tmp, db, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fprintf(stderr, "[forza] custom soundtrack: %u WMA songs in one playlist (%u groups) from %s\n", n, groups, dir);
    } else {
        DeleteFileA(tmp);
        fprintf(stderr, "[forza] custom soundtrack: failed to write ST.DB for %s\n", dir);
    }
}

void forza_init(void) {
    soundtrack_sync();
    g_fps = cfg_get("FRAMERATE", "framerate", 0);
    if (!g_fps) fprintf(stderr, "[forza] frame rate: auto, %d (the screen's refresh rate)\n", g_fps = screen_rate());
    if (g_fps > 60) g_vblank_hz = g_fps;
    if (g_fps != 30) M32(0x554F24u) = 1; /* before the game builds its presentation interval from it */
    g_autodrive = getenv("AUTODRIVE") != NULL;
    /* ULTRAWIDE: the camera's aspect (0x554F00) comes from these, 16:9 and split-screen's 32:9 (0x95A54, 0x1DA9C0);
     * the game keeps the vertical view and sees more to the sides. The showroom's (0x33AB9E: viewport width / height
     * x 0x495CD4, the 4:3 aspect, which is how much wider a 16:9 screen shows a pixel than 640x480 does) too; the
     * 4:3 camera's other two reads of it (0x95A92, 0x1DA9E7) are for a 4:3 picture, which ULTRAWIDE leaves alone */
    MF32(0x495CDCu) *= render_widen(), MF32(0x495CE0u) *= render_widen(), MF32(0x495CD4u) *= render_widen();
}

/* AUTODRIVE=1 (testing): the player's car drives itself, so a script can finish races (results, replays, career
 * money). 0x597E0 is CHumanDriver's step from the pad to the car's controls (car+0xA0, +0xE88), which the human
 * driver's step (0x5A680) then records for the replay (0xC1E50); the game's debug CAutoHumanDriver (flag 0x588B0E)
 * steps an AI there instead (0x599E0), but one set up so that it wanders off the track. Here the car's own second
 * driver steps there: the AI every player car gets (car+0x44, 0x22A8CF; it takes over after the finish), in the AI
 * cars' mode 0 (in its mode 1 it holds the car on the grid). 0xB0A50 runs a car's drivers, the human one and then
 * that AI, which would write the controls again after they were recorded: for the player's car it runs without it,
 * so the AI steps once, inside the human driver.
 * shortcut: the replay of such a race leaves the race's path after half a minute or so (two plays of one replay agree,
 * so likely the AI changes more of the car than the controls a replay records): it shows that replays play, not that
 * they are faithful; drive a race by hand for that.
 * shortcut: not in a Drivatar lesson (no opponents): the AI's planning there reads a list the race never set up (null
 * [this+0x4C] in 0x2518D0, reached from the AI's step) and the game stops; lessons are driven by hand or W. */
static uint32_t g_auto_car, g_auto_ai; /* the player's car and its AI during 0xB0A50 */
extern GuestFn o_000B0A50;
void hle_ForzaCarDrivers(X86Ctx *c) {
    uint32_t car = M32(c->esp + 4), human = M32(car + 0x40), ai = M32(car + 0x44);
    achieve_car(car, human && M32(human) == 0x4902A4u);
    if (!g_autodrive || !human || M32(human) != 0x4902A4u || !ai) { /* CHumanDriver's vtable */
        o_000B0A50(c);
        return;
    }
    g_auto_car = car, g_auto_ai = ai;
    M32(car + 0x44) = 0;
    o_000B0A50(c);
    M32(car + 0x44) = ai;
    g_auto_car = g_auto_ai = 0;
}

extern GuestFn o_000597E0;
void hle_ForzaHumanControls(X86Ctx *c) {
    uint32_t self = c->ecx, car = M32(self + 0x18), ai = car && car == g_auto_car ? g_auto_ai : 0;
    if (!ai) {
        o_000597E0(c);
        return;
    }
    uint32_t ctl = M32(c->esp + 4), arg = M32(c->esp + 8), mode = M32(ai + 0x64); /* return address, the controls, the
                                                                                    * step's input */
    M32(ai + 0x64) = 0;
    M8(ai + 0x14) = 1; /* plan this step: the race loop shares planning out among the cars (0xB0DDA), but not to this one */
    c->ecx = ai;
    guest_call(c, M32(M32(ai) + 0xC), 1, &arg);
    c->ecx = self;
    M32(ai + 0x64) = mode;
    if (M8(ctl + 3) & 0x60) { /* steering as a float (bits 5-6, 0xDE9D0): into the byte a replay records, as 0x599E0 */
        float f = MF32(ctl + 4), x = (f < 0 ? -f : f) - 1.0f;
        int v = (int)((1.0 - (double)x * x * x * x) * 127.0);
        v = v < 0 ? 0 : v > 127 ? 127 : v;
        M8(ctl + 2) = (uint8_t)(f < 0 ? -v : v);
        M8(ctl + 3) &= ~0x60;
        MF32(ctl + 4) = 0;
    }
    c->esp += 12; /* ret 8 */
}

/* D3D's Lock2DSurface(pixel container, level, face, locked rect, rect, flags): the CPU is about to read or write a
 * surface; once D3D has waited for the GPU, a level 0 the game rendered to is copied back from its host target
 * (render.c), which is all that was ever drawn. Data (+4) is the surface's physical address. */
void render_readback(uint32_t addr, uint32_t fmt, uint32_t size);
extern GuestFn o_003BFCA0;
void hle_Lock2DSurface(X86Ctx *c) {
    uint32_t p = ARG(0), level = ARG(1);
    o_003BFCA0(c);
    if (!level) render_readback(M32(p + 4), M32(p + 0xC), M32(p + 0x10));
}

void forza_vblank(void) {
    static uint32_t shown, vblanks;
    if (g_fps == 30) return;
    uint32_t now = nv2a_display();
    vblanks++;
    if (now != shown) { /* a new frame on screen: the next ones step as long as it took (at most 4 vblanks: loads) */
        if (shown) M32(0x554F30u) = g_vblank_hz / (vblanks < 4 ? vblanks : 4); /* 60, 120, 144: whole numbers */
        shown = now, vblanks = 0;
    }
}

/* ---------------- Recomp Settings menu ----------------
 * Main menu items after OPTIONS: ACHIEVEMENTS (page 4), RECOMP SETTINGS and QUIT GAME. RECOMP SETTINGS opens a
 * screen built like Options (0x15A870: a title, then items added by 0x199580(label, description, icon, screen factory,
 * 0)) whose rows are this port's settings and pages of keyboard keys and controller buttons. A row's "factory" (called with ecx = the row's holder, which tells the rows apart) cycles its value in
 * recomp.ini, starts waiting for a new key, or opens a page; one that returns no screen is taken as a return to this
 * one. Menu text is a LocString {own text, -, string table 0x5BB308, u16 id} resolved by the table's Lookup (0x340C0)
 * whenever it is drawn, so ids from 0xF000 up are answered here, with the values as saved. */
extern GuestFn o_000340C0; /* lifted originals */
extern GuestFn o_0035B040;
extern GuestFn o_00098230;

#define STRINGS 0x5BB308u /* the UI string table */
#define MY_ID 0xF000u     /* 0: entry and title, 1: its description, then label and description per row
                           * (the game's own string tables stop at id 10010) */
#define SLOTS 256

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
    {"widescreen", "WIDESCREEN", "Native 16:9 picture instead of 4:3. Takes effect the next time the game starts.",
     1, 2, {1, 0}, {"ON", "OFF"}, NULL},
    {"ultrawide", "ULTRAWIDE", "A wider view on an ultrawide screen; the HUD and menus stay 16:9. Takes effect the next time the game starts.",
     0, 2, {0, 1}, {"OFF", "ON"}, NULL},
    {"menusides", "MENU SIDES", "With ULTRAWIDE: the menus' sides filled from their picture, blurred, or black as before.",
     1, 2, {1, 0}, {"FILLED", "BLACK"}, render_menusides},
    {"videomode", "VIDEO MODE", "Render resolution; 720p and 1080i are HD. Takes effect the next time the game starts.",
     480, 3, {480, 720, 1080}, {"480P", "720P", "1080I"}, NULL},
    {"renderscale", "RENDER SCALE", "Draws each frame this many times larger; sharper, but slower. Takes effect at the next start.",
     DEF_RENDERSCALE, 4, {1, 2, 3, 4}, {"1X", "2X", "3X", "4X"}, NULL},
    {"fullscreen", "FULLSCREEN", "Borderless: fills the whole screen, with no title bar or frame. Alt+Enter switches it too.",
     0, 2, {0, 1}, {"OFF", "ON"}, render_fullscreen},
    {"anisotropy", "TEXTURE FILTER", "Anisotropic filtering keeps the road and other textures sharp at a distance.",
     DEF_ANISOTROPY, 5, {1, 2, 4, 8, 16}, {"OFF", "2X", "4X", "8X", "16X"}, render_anisotropy},
    {"fsr", "UPSCALING", "DLSS (NVIDIA RTX) and FSR 3 rebuild the picture from several frames; FSR 1 sharpens one.",
     DEF_FSR, 4, {1, 2, 3, 0}, {"FSR 1", "DLSS", "FSR 3", "BILINEAR"}, render_fsr},
    {"framerate", "FRAME RATE", "AUTO: the screen's refresh rate, so frames come evenly. 30 as on the Xbox. Takes effect at the next start.",
     0, 5, {0, 60, 120, 144, 30}, {"AUTO", "60", "120", "144", "30"}, NULL},
    {"prompts", "BUTTON PROMPTS", "The buttons the game shows. AUTO follows the keyboard or controller last used.",
     0, 5, {0, 1, 2, 3, 4}, {"AUTO", "KEYBOARD", "XBOX", "PLAYSTATION", "ORIGINAL"}, input_set_prompts},
    {"shoulders", "SHIFT ON SHOULDERS", "Controllers in a race: RB shifts up, LB down; camera and HUD move to the right and left stick clicks.",
     0, 2, {0, 1}, {"OFF", "ON"}, input_set_shoulders},
    {"rumble", "RUMBLE STRENGTH", "How hard controllers rumble. Options > Controller Options turns it off.", 100, 4,
     {100, 75, 50, 25}, {"100%", "75%", "50%", "25%"}, input_set_rumble},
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
};
#define NSETTINGS (int)(sizeof g_settings / sizeof g_settings[0])

static int setting_index(int i) { /* of the saved value; the first if it is none of them */
    const Setting *s = &g_settings[i];
    int v = cfg_saved(s->key, s->def);
    for (int k = 0; k < s->n; k++)
        if (s->values[k] == v) return k;
    return 0;
}

/* screens: 0 Recomp Settings, 1 driving keys, 2 menu keys, 3 quit, 4 achievements, 5 controller buttons, 6 mods; the
 * rows of all of them in one list */
enum { R_SETTING, R_PAGE, R_KEY, R_QUIT, R_ACH, R_PAD, R_PADRESET, R_MOD };
typedef struct {
    int screen, kind, i, menu;
} Row;
static Row g_rows[(SLOTS - 2) / 2];
static int g_nrows;
static const char *const g_pages[7][2] = {
    {"", ""},
    {"DRIVING KEYS", "Keyboard keys for racing. The arrow keys also steer, accelerate and brake."},
    {"MENU KEYS", "Keyboard keys for the menus and the pause menu."},
    {"QUIT GAME", "Close the game and return to Windows."},
    {"ACHIEVEMENTS", "What this profile has earned, and how to earn the rest."},
    {"CONTROLLER BUTTONS", "A controller's buttons for racing. They stay yours in every controller layout."},
    {"MODS", "Players' mods: folders in the mods folder whose files take the place of the disc's."}};
#define QUIT_ROW (NSETTINGS + 2) /* the main menu's QUIT GAME and its screen's title, listed on no screen (-1) */
#define ACH_ROW (NSETTINGS + 4)  /* the main menu's ACHIEVEMENTS, likewise */

static void build_rows(void) {
    if (g_nrows) return;
    for (int i = 0; i < NSETTINGS; i++) g_rows[g_nrows++] = (Row){0, R_SETTING, i, 0};
    g_rows[g_nrows++] = (Row){0, R_PAGE, 1, 0};
    g_rows[g_nrows++] = (Row){0, R_PAGE, 2, 0};
    g_rows[g_nrows++] = (Row){-1, R_PAGE, 3, 0};
    g_rows[g_nrows++] = (Row){3, R_QUIT, 0, 0};
    g_rows[g_nrows++] = (Row){-1, R_PAGE, 4, 0};
    for (int i = 0; i < achieve_count(); i++) g_rows[g_nrows++] = (Row){4, R_ACH, i, 0};
    for (int menu = 0; menu < 2; menu++)
        for (int k = 0; k < input_nbindings(menu); k++) g_rows[g_nrows++] = (Row){1 + menu, R_KEY, k, menu};
    g_rows[g_nrows++] = (Row){0, R_PAGE, 5, 0}; /* after MENU KEYS: screen 0's rows show in this list's order */
    g_rows[g_nrows++] = (Row){5, R_PADRESET, 0, 0};
    for (int a = 0; a < input_pad_actions(); a++) g_rows[g_nrows++] = (Row){5, R_PAD, a, 0};
    g_rows[g_nrows++] = (Row){0, R_PAGE, 6, 0};
    for (int m = 0; m < (mods_count() ? mods_count() : 1); m++) g_rows[g_nrows++] = (Row){6, R_MOD, m, 0}; /* or none */
}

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
        snprintf(t, n, "ACHIEVEMENTS: %d OF %d", achieve_earned(), achieve_count());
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
            snprintf(t, n, "%s: %s", mods_name(g_rows[r].i), mods_on(g_rows[r].i) ? "ON" : "OFF");
            for (char *q = t; *q; q++) *q = (char)toupper((unsigned char)*q);
        }
    } else if (g_rows[r].kind == R_PAD) {
        if (k % 2) snprintf(t, n, "Select, then press its controller button (Start cancels). In races; menus keep theirs.");
        else input_pad_text(g_rows[r].i, t, n);
    }
    else if (k % 2 == 0) input_binding_text(g_rows[r].menu, g_rows[r].i, t, n);
    else snprintf(t, n, "Select, then press the new key.");
}

void hle_ForzaStringLookup(X86Ctx *c) { /* StringTable::Lookup(id) (thiscall) -> wide string */
    enum { CHARS = 256 };
    uint32_t id = ARG(0) & 0xFFFF;
    if (id < MY_ID || id >= MY_ID + SLOTS) {
        o_000340C0(c);
        return;
    }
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
} g_holders[256]; /* the item each row was added as, newest last (a screen is built anew whenever it opens) */
static int g_nholders;

/* screen->AddItem(label id, label id + 1, icon, fn) (0x199580); returns the item's holder, the vector's last entry */
static uint32_t add_item(X86Ctx *c, uint32_t screen, uint32_t label, uint32_t icon, void (*fn)(X86Ctx *c)) {
    uint32_t a[5] = {locstr(0, label), locstr(1, label + 1), icon, hle_thunk(fn), 0};
    c->ecx = screen;
    guest_call(c, 0x199580, 5, a);
    return M32(M32(screen + 0x2010) - 4);
}

static uint32_t make_screen(X86Ctx *c, int screen);

static void row_chosen(X86Ctx *c) { /* a row's factory (cdecl, no arguments; ecx = its holder) */
    uint32_t holder = c->ecx, s = 0;
    int r = -1;
    for (int k = g_nholders - 1; k >= 0 && k >= g_nholders - 256 && r < 0; k--)
        if (g_holders[k % 256].holder == holder) r = g_holders[k % 256].row;
    if (r >= 0 && g_rows[r].kind == R_SETTING) {
        const Setting *st = &g_settings[g_rows[r].i];
        int v = st->values[(setting_index(g_rows[r].i) + 1) % st->n];
        cfg_save(st->key, v);
        if (st->apply) st->apply(v);
    } else if (r >= 0 && g_rows[r].kind == R_KEY) input_capture(g_rows[r].menu, g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_PAD) input_pad_capture(g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_PADRESET) input_pad_reset();
    else if (r >= 0 && g_rows[r].kind == R_MOD) mods_toggle(g_rows[r].i);
    else if (r >= 0 && g_rows[r].kind == R_QUIT) ExitProcess(0); /* as closing the window does */
    else if (r >= 0 && g_rows[r].kind == R_PAGE) s = make_screen(c, g_rows[r].i); /* an achievement: nothing */
    c->eax = s;
    c->esp += 4;
}

/* a new screen of the Options class with the rows of `screen` */
static uint32_t make_screen(X86Ctx *c, int screen) {
    uint32_t size = 0x2160, s = guest_call(c, 0x59520, 1, &size); /* operator new, as 0x35AE60 does */
    if (!s) return 0;
    build_rows();
    uint32_t title = MY_ID;
    for (int r = 0; r < g_nrows; r++)
        if (g_rows[r].kind == R_PAGE && g_rows[r].i == screen) title = MY_ID + 2 + 2 * r;
    uint32_t a[6] = {0, locstr(0, title), 0x4AC840 /* ico_main_options.xpr */, 0x4AC868 /* bkgd_OP_main.xpr */,
                     locstr(1, 0), 0x4A4708 /* "UIFullScreenMenu" */};
    c->ecx = s;
    guest_call(c, 0x199250, 6, a);
    M32(s) = 0x4AC7C4, M32(s + 0x28) = 0x4AC74C, M32(s + 0xE0) = 0x4AC744, M32(s + 0xE4) = 0x4AC73C;
    M8(s + 0x2158) = 0;
    for (int r = 0; r < g_nrows; r++)
        if (g_rows[r].screen == screen) {
            /* the HUD/UI icon (5); an achievement not yet earned an empty one (0: the set has no tick) */
            uint32_t icon = g_rows[r].kind == R_ACH && !achieve_has(g_rows[r].i) ? 0 : 5;
            uint32_t h = add_item(c, s, MY_ID + 2 + 2 * r, icon, row_chosen);
            g_holders[g_nholders % 256].holder = h, g_holders[g_nholders % 256].row = r, g_nholders++;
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

void hle_ForzaMainMenu(X86Ctx *c) { /* MainMenu::MainMenu(arg) (thiscall), then our items after OPTIONS */
    o_0035B040(c);
    uint32_t screen = c->eax;
    build_rows();
    add_item(c, screen, MY_ID + 2 + 2 * ACH_ROW, 8 /* the OPTIONS icon of ico_Main.xpr */, achievements_screen);
    add_item(c, screen, MY_ID, 8, settings_screen);
    add_item(c, screen, MY_ID + 2 + 2 * QUIT_ROW, 8, quit_screen);
    c->eax = screen;
}

/* 0x98230, UIManager::Switch(old, new) (thiscall): the manager keeps the screen on top at +4. Remembered so the
 * keyboard can tell a menu (the pause menu too) from the race, whose screen is CGameWindow (vtable 0x4958E4), with
 * CCountDownWindow (0x4BCC04) over it at the start; the vtables' RTTI names them. */
static uint32_t g_ui;
void hle_ForzaScreenSwitch(X86Ctx *c) {
    g_ui = c->ecx;
    o_00098230(c);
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
    return vt == 0x4958E4 || vt == 0x4BCC04;
}

/* the race, its countdown, or its replay (CReplayOverlay over the race) while the replay's control bar is away: the
 * bar's top (+0x2A4, in 480 lines) slides up to 385 when shown and rests at 481 */
int forza_race_view(void) {
    uint32_t top = g_ui ? M32(g_ui + 4) : 0, vt = top ? M32(top) : 0;
    return vt == 0x4958E4 || vt == 0x4BCC04 || (vt == 0x4BEF3C && MF32(top + 0x2A4) >= 480);
}

/* the race, its countdown, or the pre-race screen over the track (CPreEventOverlay): pictures the game never keeps,
 * so a draw may go without a shader still compiling (render.c). Not replays, which may be photographed. */
int forza_throwaway_view(void) {
    uint32_t top = g_ui ? M32(g_ui + 4) : 0, vt = top ? M32(top) : 0;
    return vt == 0x4958E4 || vt == 0x4BCC04 || vt == 0x4BDD1C;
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
    return vt != 0x4958E4 && vt != 0x4BCC04;
}
