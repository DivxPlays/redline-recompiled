/* The player's own music (#41). Each folder in music\, beside the launcher, is a soundtrack; the songs loose in it are
 * one more, "My music". The game can list and play the soundtracks an Xbox made from CDs: it asks XAPI which there are,
 * opens a song by its number and reads it with a WMA decoder. XAPI's answers get the player's folders added, and for
 * one of their songs the game gets a decoder of ours, which Media Foundation feeds from the file. Everything else
 * (menus, order, volume, pause, next song) stays the game's. The folder is listed once, as the game starts. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "xbox.h"

#define ARG(i) M32(c->esp + 4 + 4 * (i))
static void ret(X86Ctx *c, uint32_t value, int n) {
    c->eax = value;
    c->esp += 4 + 4 * n;
}

#define MINE 0x4D000000u /* + a number: the ids of our soundtracks and songs, and a song's "file handle" */
#define IS_MINE(id) (((id) & 0xFF000000u) == MINE)
#define MAX_SETS 100   /* the Xbox's own limit */
#define MAX_SONGS 1000 /* shortcut: in one soundtrack, as the game shuffles them in n * n / 4 steps on its own thread */

typedef struct {
    wchar_t name[32];
    uint32_t key; /* of its folder's name, for the profile: top bit set */
    int first, count;
} Set;
static Set g_set[MAX_SETS];
static int g_nsets, g_nsongs;
static wchar_t **g_song;

/* A folder's name as the game's fonts can show it: Windows' western letters (code page 1252; a Polish barred L becomes
 * L), and from U+3000 up what the Japanese, Korean and Chinese menus' fonts add. The rest would be hollow boxes. */
static void game_name(const wchar_t *folder, wchar_t *out, int number) {
    int n = 0, lang = cfg_get("GAMELANG", "language", 1), east = lang == 2 || lang == 7 || lang == 8;
    wchar_t s[MAX_PATH];
    if (!FoldStringW(MAP_PRECOMPOSED, folder, -1, s, MAX_PATH)) s[0] = 0; /* letter + accent, as Macs write it: one */
    for (const wchar_t *p = s; *p && n < 31; p++) {
        wchar_t w = *p;
        char b;
        BOOL none = FALSE;
        if (!(east && w >= 0x3000 && (w < 0xD800 || w >= 0xF900) && w < 0xFFF0) &&
            (WideCharToMultiByte(1252, 0, &w, 1, &b, 1, NULL, &none) != 1 || none ||
             MultiByteToWideChar(1252, 0, &b, 1, &w, 1) != 1 || w < 0x20 || (w >= 0x7F && w < 0xA0)))
            continue;
        if (n || w != L' ') out[n++] = w;
    }
    while (n && out[n - 1] == L' ') n--;
    out[n] = 0;
    if (!n) swprintf(out, 32, L"Soundtrack %d", number);
}

static int playable(const wchar_t *name) {
    static const wchar_t *const ext[] = {L".mp3", L".m4a", L".aac", L".flac", L".wav", L".wma"};
    const wchar_t *dot = wcsrchr(name, L'.');
    for (int i = 0; dot && i < 6; i++)
        if (!_wcsicmp(dot, ext[i])) return 1;
    return 0;
}

static void add_set(const wchar_t *dir, const wchar_t *folder);

enum { SONGS_BELOW, SONGS_HERE, FOLDERS }; /* every song in dir and below it; only those right in it; each folder a set */
static void walk(const wchar_t *dir, int first, int what) {
    wchar_t p[MAX_PATH];
    WIN32_FIND_DATAW fd;
    if (wcslen(dir) + 3 > MAX_PATH) return;
    swprintf(p, MAX_PATH, L"%ls\\*", dir);
    HANDLE h = FindFirstFileW(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const wchar_t *f = fd.cFileName;
        if (!wcscmp(f, L".") || !wcscmp(f, L"..") || !wcsncmp(f, L"._", 2)) continue; /* ._x.mp3: a Mac's notes on x.mp3 */
        if (wcslen(dir) + wcslen(f) + 2 > MAX_PATH) continue; /* Media Foundation opens no longer path */
        swprintf(p, MAX_PATH, L"%ls\\%ls", dir, f);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (what == FOLDERS) add_set(p, f);
            else if (what == SONGS_BELOW) walk(p, first, what);
        } else if (what != FOLDERS && playable(f) && g_nsongs - first < MAX_SONGS) {
            if (g_nsongs % 256 == 0) g_song = realloc(g_song, (g_nsongs + 256) * sizeof *g_song);
            g_song[g_nsongs++] = _wcsdup(p);
        }
    } while ((what == FOLDERS || g_nsongs - first < MAX_SONGS) && FindNextFileW(h, &fd)); /* two looping links: no end */
    FindClose(h);
}

static void add_set(const wchar_t *dir, const wchar_t *folder) { /* folder NULL: the songs loose in dir */
    if (g_nsets == MAX_SETS) return;
    Set *s = &g_set[g_nsets];
    s->first = g_nsongs;
    walk(dir, s->first, folder ? SONGS_BELOW : SONGS_HERE);
    s->count = g_nsongs - s->first;
    if (!s->count) return;
    game_name(folder ? folder : L"My music", s->name, ++g_nsets);
    s->key = 2166136261u;
    for (const wchar_t *p = folder ? folder : L""; *p; p++) s->key = (s->key ^ *p) * 16777619u;
    s->key |= 0x80000000u;
}

static int by_name(const void *a, const void *b) { return _wcsicmp(((const Set *)a)->name, ((const Set *)b)->name); }

static void list_music(void) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    for (int i = 0; i < 2 && wcsrchr(dir, L'\\'); i++) *wcsrchr(dir, L'\\') = 0; /* the exe is in build\ */
    if (wcslen(dir) + 7 > MAX_PATH) return;
    wcscat(dir, L"\\music");
    CreateDirectoryW(dir, NULL); /* there to be seen, as mods is */
    add_set(dir, NULL);
    int loose = g_nsets;
    walk(dir, 0, FOLDERS);
    qsort(g_set + loose, g_nsets - loose, sizeof *g_set, by_name);
    if (g_nsets) { /* its threads as Windows schedules sound: on a busy PC they waited their turn at every step of a
                    * song, which then came slower than it played (the readers' own MF_READWRITE_MMCSS_CLASS did not help) */
        DWORD task = 0;
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        MFRegisterPlatformWithMMCSS(L"Audio", &task, 0);
    }
    fprintf(stderr, "[music] %d soundtracks, %d songs\n", g_nsets, g_nsongs); /* no names: crash reports quote the log */
}

/* ---------------- XAPI's soundtracks ---------------- */

extern GuestFn o_00265CDF, o_00265CC0, o_00265D96, o_00265FBE, o_00411E76, o_00077450, o_000774A0; /* the originals */

static uint32_t give(uint32_t data) { /* our next one, as XSOUNDTRACK_DATA; 0: no more */
    static int given;
    if (given == g_nsets) return 0;
    const Set *s = &g_set[given];
    M32(data) = MINE + given++;
    M32(data + 4) = s->count;
    M32(data + 8) = 0; /* its length: the game never looks */
    for (int i = 0; i < 32; i++) M16(data + 0xC + 2 * i) = s->name[i];
    return 1;
}
void hle_XFindFirstSoundtrack(X86Ctx *c) { /* (data) -> handle or -1; once, as the game starts */
    uint32_t data = ARG(0);
    gil_release();
    list_music();
    gil_acquire();
    o_00265CDF(c); /* first any the player copied in from an Xbox */
    if (c->eax == 0xFFFFFFFF && give(data)) c->eax = MINE;
}
void hle_XFindNextSoundtrack(X86Ctx *c) { /* (handle, data) */
    static int ours;
    uint32_t data = ARG(1);
    if (ARG(0) == MINE) ours = 1;
    if (ours) {
        ret(c, give(data), 2);
        return;
    }
    o_00265CC0(c);
    if (!c->eax) ours = 1, c->eax = give(data);
}
void hle_XGetSoundtrackSongInfo(X86Ctx *c) { /* (soundtrack, index, *song, *ms, name, name length) */
    uint32_t set = ARG(0) - MINE, i = ARG(1);
    if (!IS_MINE(ARG(0))) {
        o_00265D96(c);
        return;
    }
    int ok = set < (uint32_t)g_nsets && i < (uint32_t)g_set[set].count;
    if (ok) {
        M32(ARG(2)) = MINE + g_set[set].first + i;
        M32(ARG(3)) = 0;
        if (ARG(4)) M16(ARG(4)) = 0; /* only a screen the game never opens shows song names */
    }
    ret(c, ok, 6);
}
void hle_XOpenSoundtrackSong(X86Ctx *c) { /* (song, async) -> a file handle */
    if (!IS_MINE(ARG(0))) o_00265FBE(c);
    else ret(c, ARG(0), 2); /* only the decoder reads it, and closing it does nothing */
}

/* ---------------- the decoder ---------------- */

#define SECOND 176400u /* the bytes in one: the game plays every song file as 44.1 kHz, stereo, 16-bit */
#define RING (2 * SECOND)

typedef struct {
    int song;
    SRWLOCK lock;
    HANDLE wake;               /* room in the ring, or stop */
    volatile LONG users, stop; /* users: the game's object and the thread; the last to go frees it */
    int ended;                 /* nothing more comes */
    uint64_t in, out;          /* bytes, so far */
    uint8_t ring[RING];
} Song;

static void song_drop(Song *s) {
    if (InterlockedDecrement(&s->users)) return;
    CloseHandle(s->wake);
    free(s);
}

static void push(Song *s, const uint8_t *p, uint32_t n) {
    while (n && !s->stop) {
        AcquireSRWLockExclusive(&s->lock);
        uint32_t at = s->in % RING, k = RING - (uint32_t)(s->in - s->out);
        if (k > RING - at) k = RING - at;
        if (k > n) k = n;
        memcpy(s->ring + at, p, k);
        s->in += k;
        ReleaseSRWLockExclusive(&s->lock);
        p += k, n -= k;
        if (!k) WaitForSingleObject(s->wake, INFINITE);
    }
}

static DWORD WINAPI song_thread(void *arg) {
    Song *s = arg;
    const DWORD audio = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    IMFSourceReader *r = NULL;
    IMFMediaType *t = NULL;
    thread_name("music decoder");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT hr = MFCreateSourceReaderFromURL(g_song[s->song], NULL, &r);
    if (SUCCEEDED(hr)) hr = MFCreateMediaType(&t);
    if (SUCCEEDED(hr)) { /* whatever the file has, the reader turns into this */
        IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, SECOND / 4);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, 2);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, SECOND);
        IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE); /* a cover is one too */
        hr = IMFSourceReader_SetStreamSelection(r, audio, TRUE);
    }
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetCurrentMediaType(r, audio, NULL, t);
    while (SUCCEEDED(hr) && !s->stop) {
        DWORD flags = 0, n = 0;
        IMFSample *sample = NULL;
        IMFMediaBuffer *b = NULL;
        BYTE *p;
        hr = IMFSourceReader_ReadSample(r, audio, 0, NULL, &flags, NULL, &sample);
        if (sample && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &b))) {
            if (SUCCEEDED(IMFMediaBuffer_Lock(b, &p, NULL, &n))) push(s, p, n), IMFMediaBuffer_Unlock(b);
            IMFMediaBuffer_Release(b);
        }
        if (sample) IMFSample_Release(sample);
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) break;
    }
    if (FAILED(hr)) fprintf(stderr, "[music] song %d does not play (%08lX)\n", s->song + 1, hr);
    if (t) IMFMediaType_Release(t);
    if (r) IMFSourceReader_Release(r);
    AcquireSRWLockExclusive(&s->lock);
    if (!s->in) s->in = SECOND; /* a file with no sound in it is a second of silence, or a folder of them would spin */
    s->ended = 1;
    ReleaseSRWLockExclusive(&s->lock);
    song_drop(s);
    CoUninitialize();
    return 0;
}

/* The decoder the game gets, with the methods of its own (IXMediaObject, stdcall, `this` first): {vtable, references,
 * Song *}. None may fail: XACT stops a soundtrack for good on an error, where the end of a song starts the next. */
static Song *song_of(uint32_t o) { return *(Song **)(g_mem + o + 8); }

static void mo_AddRef(X86Ctx *c) { ret(c, ++M32(ARG(0) + 4), 1); }
static void mo_Release(X86Ctx *c) {
    uint32_t o = ARG(0), refs = --M32(o + 4);
    if (!refs) {
        Song *s = song_of(o);
        InterlockedExchange(&s->stop, 1);
        SetEvent(s->wake);
        song_drop(s);
        guest_free(o);
    }
    ret(c, refs, 1);
}
/* (this, *flags): 2, there is sound to take. The game asks until the first yes of a song, then takes two packets at once
 * and more as they play: a second's head start, or it would begin with a hole. */
static void mo_GetStatus(X86Ctx *c) {
    Song *s = song_of(ARG(0));
    AcquireSRWLockExclusive(&s->lock);
    M32(ARG(1)) = s->in - s->out >= SECOND || s->ended ? 2 : 0;
    ReleaseSRWLockExclusive(&s->lock);
    ret(c, 0, 2);
}
static void mo_Process(X86Ctx *c) { /* (this, in, out): out = {buffer, size, *bytes done, *status} */
    Song *s = song_of(ARG(0));
    uint32_t out = ARG(2), size = M32(out + 4), n = 0;
    uint8_t *to = g_mem + M32(out);
    AcquireSRWLockExclusive(&s->lock);
    while (n < size && s->out < s->in) {
        uint32_t at = s->out % RING, k = RING - at;
        if (k > size - n) k = size - n;
        if (k > s->in - s->out) k = (uint32_t)(s->in - s->out);
        memcpy(to + n, s->ring + at, k);
        s->out += k, n += k;
    }
    int end = s->ended && !n;
    ReleaseSRWLockExclusive(&s->lock);
    SetEvent(s->wake);
    memset(to + n, 0, size - n); /* the game drops a part-filled packet, so a song's last is filled up with silence */
    if (M32(out + 8)) M32(M32(out + 8)) = end ? 0 : size;
    if (M32(out + 0xC)) M32(M32(out + 0xC)) = 0;
    ret(c, 0, 3);
}
static void mo_Seek(X86Ctx *c) { /* (this, offset, origin, *position): the game only asks where it is... */
    if (ARG(3)) M32(ARG(3)) = 0;
    ret(c, 0, 4);
}
static void mo_GetLength(X86Ctx *c) { /* ...and takes that from this: anything left goes on */
    M32(ARG(1)) = 1;
    ret(c, 0, 2);
}
static void mo_ok(X86Ctx *c) { ret(c, 0, 1); } /* Discontinuity, Flush, DoWork */

void hle_WmaCreateDecoder(X86Ctx *c) { /* ({file name, file handle, offset, look-ahead}, *decoder) */
    uint32_t song = M32(ARG(0) + 4) - MINE;
    if (song >= (uint32_t)g_nsongs) { /* the disc's songs */
        o_00411E76(c);
        return;
    }
    static uint32_t vtable;
    if (!vtable) { /* the gaps are never called */
        static void (*const fns[14])(X86Ctx *) = {
            mo_AddRef, mo_Release, NULL, mo_GetStatus, mo_Process, mo_ok, mo_ok, mo_Seek, mo_GetLength, mo_ok};
        vtable = guest_alloc(sizeof fns / sizeof fns[0] * 4, 16);
        for (int i = 0; i < 14; i++) M32(vtable + 4 * i) = fns[i] ? hle_thunk(fns[i]) : 0;
    }
    Song *s = calloc(1, sizeof *s);
    uint32_t o = guest_alloc(16, 16);
    s->song = (int)song;
    s->users = 2;
    s->wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    M32(o) = vtable, M32(o + 4) = 1;
    *(Song **)(g_mem + o + 8) = s;
    CloseHandle(CreateThread(NULL, 0, song_thread, s, 0, NULL));
    M32(ARG(1)) = o;
    ret(c, 0, 2);
}

/* ---------------- the player's choice ---------------- */

/* The profile keeps the chosen soundtrack as its place in the game's list, which would name another once a folder comes
 * or goes. One of ours is kept as its folder's key instead. (An older version takes that for a place past the end, and
 * plays the last soundtrack.) */
#define CHOSEN 0x576638u /* the place: 0 is the disc's */

static int listed(uint32_t i) { return i < (M32(0x576630) - M32(0x57662C)) / 4; }
static uint32_t place_key(uint32_t i) { /* 0: no soundtrack of ours */
    uint32_t id = listed(i) ? M32(M32(M32(0x57662C) + 4 * i) + 0x1C) : 0;
    return IS_MINE(id) ? g_set[id - MINE].key : 0;
}
void hle_ForzaAudioSave(X86Ctx *c) { /* the profile's audio settings (ecx), from the game's */
    uint32_t block = c->ecx, key = place_key(M32(CHOSEN));
    o_00077450(c);
    if (key) M32(block) = key;
}
void hle_ForzaAudioLoad(X86Ctx *c) { /* and back */
    uint32_t block = c->ecx, saved = M32(block), i = saved;
    if (saved >> 31)
        for (i = 0; listed(i) && place_key(i) != saved;) i++;
    M32(block) = listed(i) ? i : 0; /* its folder is gone: the disc's */
    o_000774A0(c);
    M32(block) = saved; /* it may be loaded again */
}
