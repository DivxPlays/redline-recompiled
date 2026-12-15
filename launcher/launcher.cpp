/* Redline Recompiled launcher: point it at your own copy of the game (an Xbox ISO or an extracted game folder) and it
 * builds the PC version from it, then starts it.
 *
 * The recompiled game is made on the player's PC from their files; nothing of the game ships with the port. Build runs
 * the pipeline NOTES.md describes, each step a command whose output fills the details log:
 *   first:     the build tools (g_tools: Python, capstone, zig), fetched and checked, into build\tools
 *   ISO only:  python tools\xiso_extract.py <iso> game
 *   always:    the game's Forza.xbe must match a supported edition (USA Rev 1 or World)
 *   once:      python tools\find_functions.py, tools\oovpa_pp.py, tools\find_symbols.py (analysis\<edition>\)
 *   always:    python tools\lift.py (recomp\), python tools\build.py --zig --profile <edition> (build\redline.exe,
 *              the runtime, and
 *              build\forza_recomp.dll, the game code it loads)
 * Make 4x textures (Ready page, once built) runs the same way: its tools (g_pack_tools: Real-ESRGAN, numpy, Pillow),
 * python tools\texextract.py (every texture on the disc into build\textures\dump) and tools\texpack.py (each
 * upscaled 4x into build\textures\redline4x), whose "progress: a/b" lines move its bar.
 * Either one's output is in build\build.log too, for "Report this problem" (runtime/report.h) if it stops.
 * Nothing needs installing: the tools run from build\tools. launcher.ini next to it remembers the game. Everything is
 * relative to the launcher's own folder, the root of the port.
 *
 * The window is drawn with Direct2D and DirectWrite (hence C++, written C-style): a dark page with the tachometer art,
 * one main action at a time (Build, then Play), a settings page for build\recomp.ini (the same settings as the
 * game's Recomp Settings), and links to the saves, the game's log and the game folder.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <bcrypt.h>
#include <urlmon.h>
#include <xinput.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <d2d1.h>
#include <d3d11_3.h>
#include <dwrite.h>
#include <dxgi1_6.h>
#include <math.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../runtime/report.h"
#include "../runtime/version.h"
#include "../runtime/forza_addresses.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "urlmon.lib")
#pragma comment(lib, "xinput.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dxgi.lib")

enum { GAME_PROFILE_UNKNOWN, GAME_PROFILE_USA = FORZA_PROFILE_USA, GAME_PROFILE_WORLD = FORZA_PROFILE_WORLD };

#define WM_LOG (WM_APP + 1)  /* lParam: malloc'd text to append */
#define WM_DONE (WM_APP + 2) /* wParam: 1 built */
#define WM_STEP (WM_APP + 3) /* the build moved to another step */
#define WM_UPDATE (WM_APP + 4) /* the update check found a newer release (g_update_*) */
#define WM_MODSCAN (WM_APP + 5)
#define REPO "DivxPlays/redline-recompiled"

/* The build's tools, fetched on the first Build from their makers' own downloads, checked against the SHA-256 pinned
 * here and unpacked under build\tools: nothing is installed. capstone is the one package the Python tools need (the
 * same version as the port was made with, so the lifted code is the same); zig is clang, lld and mingw-w64's headers,
 * building with Windows' own C runtime (tools/build.py --zig). */
typedef struct {
    const char *what, *url, *sha256, *dir, *check; /* check: a file the unpacked tool has */
    int mb;
} Tool;
static const Tool g_tools[] = {
    {"Python 3.12.10 (embeddable)", "https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip",
     "4acbed6dd1c744b0376e3b1cf57ce906f9dc9e95e68824584c8099a63025a3c3", "build\\tools\\python-3.12.10",
     "build\\tools\\python-3.12.10\\python.exe", 11},
    {"capstone 5.0.7",
     "https://files.pythonhosted.org/packages/70/39/2138d890a8e827636b9de9924fbc8527fe83e38b6d26605b30ac55e30ebe/"
     "capstone-5.0.7-py3-none-win_amd64.whl",
     "4ab8bcb7da8f221ff45926ca168ca33e76f7237d06fbf3c10780002faa2670e1", "build\\tools\\python-3.12.10",
     "build\\tools\\python-3.12.10\\capstone\\__init__.py", 2},
    {"zig 0.14.1 (the C compiler)", "https://ziglang.org/download/0.14.1/zig-x86_64-windows-0.14.1.zip",
     "554f5378228923ffd558eac35e21af020c73789d87afeabf4bfd16f2e6feed2c", "build\\tools\\zig-0.14.1",
     "build\\tools\\zig-0.14.1\\zig-x86_64-windows-0.14.1\\zig.exe", 82},
};
#define PYTHON "build\\tools\\python-3.12.10\\python.exe" /* run() starts commands in the root */
/* Make 4x textures' tools, fetched the same way the first time: Real-ESRGAN (ncnn, Vulkan: any recent graphics card)
 * and the two packages tools/texextract.py and texpack.py need beside the build's Python, at the versions the port's
 * own pack was made with */
static const Tool g_pack_tools[] = {
    {"Real-ESRGAN (the upscaler)",
     "https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip",
     "abc02804e17982a3be33675e4d471e91ea374e65b70167abc09e31acb412802d", "build\\realesrgan",
     "build\\realesrgan\\realesrgan-ncnn-vulkan.exe", 46},
    {"numpy 2.5.4",
     "https://files.pythonhosted.org/packages/12/33/fefe62073dc8acfd0f2b9ed7c003af2f50aa61555e113e6db02b8f79f145/"
     "numpy-2.5.4-cp312-cp312-win_amd64.whl",
     "a7b1b6353e36a7e50de2973a38d705c88ee93adcf120673cee7f45a4a3fa223a", "build\\tools\\python-3.12.10",
     "build\\tools\\python-3.12.10\\numpy\\__init__.py", 13},
    {"Pillow 12.3.0",
     "https://files.pythonhosted.org/packages/45/89/da2f7971a317f83d807fdd4065c0af40208e59e692cc43d315a71a0e96d1/"
     "pillow-12.3.0-cp312-cp312-win_amd64.whl",
     "a2b55dd6b2a4c4b7d87ffa56bdb33fdc5fdb9a462173861a7bc097f17d91cb09", "build\\tools\\python-3.12.10",
     "build\\tools\\python-3.12.10\\PIL\\__init__.py", 8},
};
#define PACK_DIR "build\\textures\\redline4x" /* tools/texpack.py's; its aliases.txt is written last, once it is whole,
                                               and its v2.txt once it follows 0.4.0's rules (dials, backgrounds, icons) */
#define PACK_GB 12                           /* the dump 1.5 GB and the pack 9.7 GB, and room to spare */

static HWND g_wnd, g_log;
static char g_root[MAX_PATH], g_ini[MAX_PATH], g_rini[MAX_PATH], g_source[MAX_PATH];
static int g_source_profile;

static const char *profile_name(int profile) {
    return profile == GAME_PROFILE_USA ? "usa" : profile == GAME_PROFILE_WORLD ? "world" : "";
}
static volatile LONG g_busy, g_cancel;
static volatile HANDLE g_child; /* the step's job (its process tree), for Cancel */
static int g_failed;            /* the last build stopped */
static char g_fail_line[256];   /* its last log line that says why */
#define BUILD_LOG "build\\build.log" /* the last build's or Make 4x textures' output */
#define REPORT_HINT "\"Report this problem\" fills in a GitHub issue in your browser, without your name or folders; " \
                    "nothing is sent until you submit it there."
static FILE *g_log_file;        /* that, while it runs; NULL in a folder Windows does not let us write */
static int g_logged;            /* it is this run's */
static volatile LONG g_step;
static const char *const g_step_names[] = {"Getting the build tools", "Extracting the disc image",
                                           "Checking the game's files", "Finding the game's code",
                                           "Translating it to C", "Compiling"};
#define STEPS 6
static int g_job; /* what is running (or ran last): 0 the build, 1 Make 4x textures */
static const char *const g_pack_step_names[] = {"Getting the texture tools", "Reading every texture on the disc",
                                                "Upscaling them 4x"};
static const int g_pack_weight[] = {2, 8, 90}; /* percent of the whole: the upscaling is nearly all of it */
#define PACK_STEPS 3
static volatile LONG g_sub_done, g_sub_total; /* the step's own progress ("progress: a/b" lines); total 0: none */
static int g_mod_merge_failed;
static char g_mod_fail_line[512];
static int g_pack_failed;                     /* the last Make 4x textures stopped (g_fail_line says why) */

/* ---------------- the build ---------------- */

static void post_log(const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    PostMessageA(g_wnd, WM_LOG, 0, (LPARAM)_strdup(buf));
}

static void set_detail(const char *s);
static void step(int n) {
    InterlockedExchange(&g_sub_total, 0);
    InterlockedExchange(&g_step, n);
    set_detail(""); /* not the last step's "900 of 902 files" */
}

/* what the step is doing now, under its name in the build card ("zig 0.14.1, 34 of 82 MB"); the build thread writes
 * it, the window reads it */
static SRWLOCK g_detail_lock = SRWLOCK_INIT;
static char g_detail[96];
static void set_detail(const char *s) {
    AcquireSRWLockExclusive(&g_detail_lock);
    snprintf(g_detail, sizeof g_detail, "%s", s);
    ReleaseSRWLockExclusive(&g_detail_lock);
    PostMessageA(g_wnd, WM_STEP, 0, 0);
}
static void get_detail(char *out, size_t n) {
    AcquireSRWLockShared(&g_detail_lock);
    snprintf(out, n, "%s", g_detail);
    ReleaseSRWLockShared(&g_detail_lock);
}

static int is_iso(const char *p) {
    const char *dot = strrchr(p, '.');
    return dot && !_stricmp(dot, ".iso");
}

/* the game folder the build and the game use: the chosen folder, or game\ for an ISO (extracted there) */
static void game_dir(char *out) { /* a drive's root gets a dot: a command line reads the quote after "F:\ as a letter */
    if (is_iso(g_source)) snprintf(out, MAX_PATH, "%s\\game", g_root);
    else snprintf(out, MAX_PATH, "%s%s", g_source, g_source[0] && g_source[strlen(g_source) - 1] == '\\' ? "." : "");
}

static int exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

/* ---------------- updates and what's new ---------------- */

/* a whole file, 0-terminated (NULL if it cannot be read); the caller frees it */
static char *read_all(const char *path, size_t limit) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(limit + 1);
    size_t n = buf ? fread(buf, 1, limit, f) : 0;
    fclose(f);
    if (buf) buf[n] = 0;
    return buf;
}

/* "v1.2.3" or "1.2.3", comparable */
static unsigned long long version_key(const char *v) {
    unsigned a = 0, b = 0, c = 0;
    if (*v == 'v' || *v == 'V') v++;
    sscanf(v, "%u.%u.%u", &a, &b, &c);
    return (unsigned long long)a << 40 | (unsigned long long)b << 20 | c;
}

/* the first string member `key` in some JSON, unescaped to UTF-8; NULL if there is none. The caller frees it. */
static char *json_string(const char *json, const char *key) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    for (p += strlen(pat); *p == ' '; p++) {}
    if (*p++ != '"') return NULL;
    char *out = (char *)malloc(strlen(p) + 1), *o = out;
    while (out && *p && *p != '"') {
        if (*p != '\\' || !p[1]) {
            *o++ = *p++;
            continue;
        }
        switch (*++p) {
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': break;
        case 'u': {
            unsigned u = 0;
            if (sscanf(p + 1, "%4x", &u) == 1) p += 4;
            if (u < 0x80) *o++ = (char)u;
            else if (u < 0x800) *o++ = (char)(0xC0 | u >> 6), *o++ = (char)(0x80 | (u & 63));
            else *o++ = (char)(0xE0 | u >> 12), *o++ = (char)(0x80 | (u >> 6 & 63)), *o++ = (char)(0x80 | (u & 63));
            break;
        }
        default: *o++ = *p; /* \" \\ \/ */
        }
        p++;
    }
    if (out) *o = 0;
    return out;
}

/* a newer release than this one, from GitHub (build\latest_release.json): shown at the top until the player updates */
static char g_update_tag[32], *g_update_notes;
static void update_from(const char *path) {
    char *json = read_all(path, 1 << 20), *tag = json ? json_string(json, "tag_name") : NULL;
    if (tag && version_key(tag) > version_key(RECOMP_VERSION) && !g_update_tag[0]) {
        g_update_notes = json_string(json, "body");
        snprintf(g_update_tag, sizeof g_update_tag, "%s", tag[0] == 'v' ? tag + 1 : tag); /* before the message */
        PostMessageA(g_wnd, WM_UPDATE, 0, 0);
    }
    free(tag), free(json);
}

/* Windows' own curl fetching url to out, for when URLDownloadToFile fails: that goes through Internet Explorer's
 * settings and cache, which can be broken while browsers work (#22); curl uses neither. No revocation check: the
 * tools' pinned SHA-256 already proves them, and the update check only reads a version. A minute without a byte is a
 * failure (see watch_silence). No --retry: it waits as long as the server's Retry-After says, an hour if need be */
static void curl_cmd(char *cmd, size_t n, const char *out, const char *url) {
    char curl[MAX_PATH];
    ExpandEnvironmentStringsA("%SystemRoot%\\System32\\curl.exe", curl, MAX_PATH);
    snprintf(cmd, n, "\"%s\" -fsSL --connect-timeout 20 --speed-limit 1 --speed-time 60 --ssl-no-revoke -o \"%s\" \"%s\"", curl, out, url);
}

static HRESULT download(const char *url, const char *out, const char *what);

/* at most once a day, in the background: ask GitHub for the latest release. Offline, or anything wrong, it says
 * nothing. Nothing is downloaded but the answer, and nothing installed: the player follows the link or not. */
static DWORD WINAPI update_thread(void *arg) {
    (void)arg;
    char path[MAX_PATH], tmp[MAX_PATH], url[160], day[16];
    snprintf(day, sizeof day, "%u", (unsigned)(time(NULL) / 86400));
    snprintf(path, sizeof path, "%s\\build\\latest_release.json", g_root);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    /* the day in the address: not yesterday's answer from Windows' download cache */
    snprintf(url, sizeof url, "https://api.github.com/repos/" REPO "/releases/latest?day=%s", day);
    CreateDirectoryA("build", NULL);
    if (FAILED(download(url, tmp, NULL))) {
        char cmd[MAX_PATH * 3];
        curl_cmd(cmd, sizeof cmd, tmp, url);
        STARTUPINFOA si = {sizeof si};
        PROCESS_INFORMATION pi;
        DWORD code = 1;
        if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 0;
        if (WaitForSingleObject(pi.hProcess, 30000) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
        if (code) return 0;
    }
    MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
    WritePrivateProfileStringA("launcher", "update_check_day", day, g_ini);
    update_from(path);
    return 0;
}

static void update_start(void) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\build\\latest_release.json", g_root);
    update_from(path); /* what the last check found */
    if (GetPrivateProfileIntA("launcher", "update_check_day", 0, g_ini) != (int)(time(NULL) / 86400))
        CloseHandle(CreateThread(NULL, 0, update_thread, NULL, 0, NULL));
}

static char *md_text(const char *md);

/* the notes, and the release's page if the player wants it */
static void update_offer(void) {
    char head[256], *plain = g_update_notes ? md_text(g_update_notes) : NULL, *notes = plain ? plain : (char *)"";
    snprintf(head, sizeof head, RECOMP_NAME " %s is out (you have " RECOMP_VERSION ").\n\n", g_update_tag);
    size_t n = strlen(notes) > 1800 ? 1800 : strlen(notes);
    char *msg = (char *)malloc(strlen(head) + n + 128);
    if (!msg) {
        free(plain);
        return;
    }
    sprintf(msg, "%s%.*s%s\n\nTo update, close this launcher, then unzip the new version over this folder. Open its download page?",
            head, (int)n, notes, n < strlen(notes) ? "\n..." : "");
    int wn = MultiByteToWideChar(CP_UTF8, 0, msg, -1, NULL, 0);
    wchar_t *w = (wchar_t *)malloc(wn * sizeof(wchar_t));
    if (w && MultiByteToWideChar(CP_UTF8, 0, msg, -1, w, wn) &&
        MessageBoxW(g_wnd, w, L"" RECOMP_NAME, MB_YESNO | MB_ICONINFORMATION) == IDYES) {
        char url[160];
        snprintf(url, sizeof url, "https://github.com/" REPO "/releases/tag/v%s", g_update_tag);
        ShellExecuteA(g_wnd, "open", url, NULL, NULL, SW_SHOWNORMAL);
    }
    free(w), free(msg), free(plain);
}

/* Markdown notes as plain lines, up to the first "## " heading after some text: "### Fixed" headings stand alone,
 * "- " items get a bullet and their wrapped lines are joined; the changelog's "For the README" part (notes for the
 * release itself) is left out. NULL if nothing is left. The caller frees it. */
static char *md_text(const char *md) {
    char *copy = _strdup(md), *out = (char *)malloc(strlen(md) * 2 + 1), *o = out;
    int skip = 0;
    for (char *line = copy; copy && out && line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r') line[--len] = 0;
        if (!strncmp(line, "## ", 3)) {
            if (o > out) break;
        } else if (!strncmp(line, "### ", 4)) {
            skip = !strcmp(line + 4, "For the README");
            if (!skip) o += sprintf(o, "%s%s\n", o > out ? "\n" : "", line + 4);
        } else if (skip || !len) {
        } else if (!strncmp(line, "- ", 2)) {
            o += sprintf(o, "\xE2\x80\xA2  %s\n", line + 2);
        } else if (o > out && line[0] == ' ') { /* an item's wrapped line */
            while (*line == ' ') line++;
            o[-1] = ' ';
            o += sprintf(o, "%s\n", line);
        } else {
            o += sprintf(o, "%s\n", line);
        }
        line = next;
    }
    free(copy);
    if (out && o == out) free(out), out = NULL;
    else if (out) *o = 0;
    return out;
}

/* What's new: this version's part of CHANGELOG.md ("## 0.2.0 ..." to the next "## "); NULL if it has none */
static char *whats_new(void) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\CHANGELOG.md", g_root);
    char *md = read_all(path, 1 << 20), *out = NULL;
    for (char *p = md; p && (p = strstr(p, "\n## ")) != NULL; p++)
        if (!strncmp(p + 4, RECOMP_VERSION, strlen(RECOMP_VERSION)) && (unsigned char)p[4 + strlen(RECOMP_VERSION)] <= ' ') {
            char *body = strchr(p + 1, '\n'); /* past the "## 0.2.0 ..." line */
            out = body ? md_text(body) : NULL;
            break;
        }
    free(md);
    return out;
}
static char *g_news; /* shown on page 2 the first start after an update */

static int built_once(void) { /* a game build, of any version */
    char dll[MAX_PATH];
    snprintf(dll, sizeof dll, "%s\\build\\forza_recomp.dll", g_root);
    return exists(dll) && g_source[0];
}
/* the version of the files here, which a build gets. Not this launcher's own when an update was unzipped while it was
 * open (Windows does not let a running program be replaced), or in a git checkout newer than it */
static const char *files_version(void) {
    static char v[32];
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\runtime\\version.h", g_root);
    char *h = read_all(path, 4096), *p = h ? strstr(h, "RECOMP_VERSION \"") : NULL;
    if (!p || sscanf(p + 16, "%31[^\"]", v) != 1) strcpy(v, RECOMP_VERSION);
    free(h);
    return v;
}
static int built(void) { /* a game build of this version (build.py's stamp): an update changes the game too (#25) */
    char path[MAX_PATH], v[32] = "", profile[16] = "";
    snprintf(path, sizeof path, "%s\\build\\built_version.txt", g_root);
    FILE *f = built_once() ? fopen(path, "rb") : NULL;
    if (f) fgets(v, sizeof v, f), fclose(f);
    return !strcmp(v, RECOMP_VERSION) || !strcmp(v, files_version()); /* the files': an old launcher asked to Update for ever */
}

/* run cmd (through cmd.exe) in the root folder, its output to the log; returns its exit code */
static DWORD run(const char *cmd) {
    if (g_cancel) return 1;
    post_log("> %s\r\n", cmd);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    char line[4096];
    snprintf(line, sizeof line, "cmd /d /s /c \"%s\"", cmd);
    SetEnvironmentVariableA("PYTHONUNBUFFERED", "1");
    /* the step's whole process tree in a job, so Cancel ends what cmd started too (Python, tar, the compilers), not
     * just cmd, while they ran on and the pipe kept the step waiting for them */
    HANDLE job = CreateJobObjectA(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    if (!CreateProcessA(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, g_root, &si, &pi)) {
        CloseHandle(rd), CloseHandle(wr);
        if (job) CloseHandle(job);
        post_log("cannot start: error %lu\r\n", GetLastError());
        return 1;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    g_child = job;
    if (g_cancel && job) TerminateJobObject(job, 1); /* pressed since the check above, when g_child was not set yet */
    CloseHandle(wr);
    char buf[1024], out[3200], prog[64];
    DWORD n;
    size_t k = 0; /* in out: what has not gone to the log yet */
    int said = 0;
    int bol = 1, skip = 0; /* at a line's start; in a "progress: a/b unit" line, which goes to the bar, not the log */
    size_t pn = 0;
    while (ReadFile(rd, buf, sizeof buf - 1, &n, NULL) && n) { /* bare \n to \r\n for the edit control */
        for (DWORD i = 0; i < n; i++) {
            if (bol) skip = n - i >= 10 ? !memcmp(buf + i, "progress: ", 10) : 0, pn = 0;
            bol = buf[i] == '\n';
            if (skip) {
                if (!bol && pn < sizeof prog - 1) prog[pn++] = buf[i];
                if (bol) { /* a whole one: the step's progress and what it counts */
                    unsigned a, b;
                    char unit[24] = "";
                    prog[pn] = 0;
                    if (sscanf(prog, "progress: %u/%u %23s", &a, &b, unit) >= 2 && b) {
                        char d[96];
                        InterlockedExchange(&g_sub_done, (LONG)a), InterlockedExchange(&g_sub_total, (LONG)b);
                        snprintf(d, sizeof d, "%u of %u %s", a, b, unit);
                        set_detail(d);
                    }
                }
                continue;
            }
            if (buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r')) out[k++] = '\r';
            out[k++] = buf[i];
        }
        /* whole lines: Python writes "FileNotFoundError: " and the rest apart, and the last line is the headline */
        size_t whole = k;
        while (whole && out[whole - 1] != '\n') whole--;
        if (!whole && k > 1000) whole = k; /* a very long one goes as it comes */
        if (whole) {
            char rest = out[whole];
            out[whole] = 0;
            PostMessageA(g_wnd, WM_LOG, 0, (LPARAM)_strdup(out));
            out[whole] = rest;
            memmove(out, out + whole, k -= whole);
            said = 1;
        }
    }
    out[k] = 0;
    if (k) PostMessageA(g_wnd, WM_LOG, 0, (LPARAM)_strdup(out)), said = 1;
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    g_child = NULL;
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    if (job) CloseHandle(job);
    if (code && !g_cancel && (code > 255 || !said)) /* it crashed, or something ended it: the last line is no reason */
        post_log("This step's program ended without saying why (exit code %08lX).\r\n", code);
    return g_cancel ? 1 : code;
}

/* like run(), but writes the command's stdout/stderr to logfile and returns its exit code;
 * the caller can then read logfile to learn what went wrong. Blocks until done. */
static DWORD run_sync(const char *cmd, const char *logfile) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE hFile = CreateFileA(logfile, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return 1;
    STARTUPINFOA si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = si.hStdError = hFile;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    char line[4096];
    snprintf(line, sizeof line, "cmd /d /s /c \"%s\"", cmd);
    SetEnvironmentVariableA("PYTHONUNBUFFERED", "1");
    if (!CreateProcessA(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, g_root, &si, &pi)) {
        CloseHandle(hFile);
        return 1;
    }
    CloseHandle(hFile);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    return g_cancel ? 1 : code;
}

/* a file's hash in lowercase hex (alg: BCRYPT_SHA1_ALGORITHM, 20 bytes; BCRYPT_SHA256_ALGORITHM, 32) */
static int hash_file(const char *path, LPCWSTR alg_id, ULONG bytes, char *hex) {
    BCRYPT_ALG_HANDLE alg;
    BCRYPT_HASH_HANDLE h;
    UCHAR digest[32];
    FILE *f = fopen(path, "rb");
    if (!f || BCryptOpenAlgorithmProvider(&alg, alg_id, NULL, 0)) {
        if (f) fclose(f);
        return 0;
    }
    BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0);
    static UCHAR buf[1 << 20];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) BCryptHashData(h, buf, (ULONG)n, 0);
    fclose(f);
    BCryptFinishHash(h, digest, bytes, 0);
    BCryptDestroyHash(h), BCryptCloseAlgorithmProvider(alg, 0);
    for (ULONG i = 0; i < bytes; i++) sprintf(hex + 2 * i, "%02x", digest[i]);
    return 1;
}
static int sha1_file(const char *path, char hex[41]) { return hash_file(path, BCRYPT_SHA1_ALGORITHM, 20, hex); }

/* URLDownloadToFile's callback: the download's progress in the build card, and Cancel stops it */
struct DownloadProgress : IBindStatusCallback {
    const char *what; /* NULL: not the build card's */
    ULONG last_mb = ~0u;
    IBinding *volatile bind = NULL; /* for watch_silence: how to stop it, when it last said anything, still going */
    volatile ULONGLONG heard = GetTickCount64();
    volatile LONG on = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **p) {
        if (riid == IID_IUnknown || riid == IID_IBindStatusCallback) {
            *p = this;
            return S_OK;
        }
        *p = NULL;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() { return 1; } /* on fetch_tools' stack, for the call */
    ULONG STDMETHODCALLTYPE Release() { return 1; }
    HRESULT STDMETHODCALLTYPE OnProgress(ULONG done, ULONG total, ULONG, LPCWSTR) {
        if (g_cancel) return E_ABORT;
        heard = GetTickCount64();
        if (what && done >> 20 != last_mb && total) {
            char s[96];
            last_mb = done >> 20;
            snprintf(s, sizeof s, "%s, %lu of %lu MB", what, done >> 20, (total + (1 << 19)) >> 20);
            set_detail(s);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnStartBinding(DWORD, IBinding *b) {
        b->AddRef();
        bind = b;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPriority(LONG *) { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OnLowResource(DWORD) { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStopBinding(HRESULT, LPCWSTR) { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBindInfo(DWORD *, BINDINFO *) { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDataAvailable(DWORD, DWORD, FORMATETC *, STGMEDIUM *) { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnObjectAvailable(REFIID, IUnknown *) { return S_OK; }
};

/* URLDownloadToFile waits an hour for a server gone silent, and asks nobody meanwhile: this stops it on Cancel, or after
 * a minute without news (#40). Not sooner: a virus scanner may hold a big file back until it has seen all of it */
static DWORD WINAPI watch_silence(void *p) {
    DownloadProgress *d = (DownloadProgress *)p;
    for (; d->on; Sleep(200))
        if (d->bind && (g_cancel || (LONGLONG)(GetTickCount64() - d->heard) > 60000)) {
            d->bind->Abort();
            break;
        }
    return 0;
}

static HRESULT download(const char *url, const char *out, const char *what) {
    DownloadProgress progress;
    progress.what = what;
    HANDLE dog = CreateThread(NULL, 0, watch_silence, &progress, 0, NULL);
    HRESULT hr = URLDownloadToFileA(NULL, url, out, 0, &progress);
    progress.on = 0;
    if (dog) WaitForSingleObject(dog, INFINITE), CloseHandle(dog);
    if (progress.bind) progress.bind->Release();
    return hr;
}

/* curl's download so far in the build card, from its file's size (curl has no callback like URLDownloadToFile's) */
struct Watch {
    const char *what, *file;
    int mb;
    volatile LONG on;
};
static DWORD WINAPI watch_size(void *p) {
    Watch *w = (Watch *)p;
    for (; w->on; Sleep(500)) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        char s[96];
        if (!GetFileAttributesExA(w->file, GetFileExInfoStandard, &a)) continue;
        snprintf(s, sizeof s, "%s, %lu of %d MB", w->what, a.nFileSizeLow / 1000000, w->mb); /* g_tools' unit */
        set_detail(s);
    }
    return 0;
}

/* a tool the player downloaded in their browser (the failed download says how), by its own name in the Downloads
 * folder or the port's: used when its SHA-256 matches */
static char g_downloads[MAX_PATH]; /* that folder, for report_stopped to hide */
static int saved_copy(const char *url, const char *sha256, char *out) {
    const char *const dirs[] = {g_root, g_downloads};
    char hex[65];
    PWSTR w;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, NULL, &w))) {
        WideCharToMultiByte(CP_ACP, 0, w, -1, g_downloads, MAX_PATH, NULL, NULL);
        CoTaskMemFree(w);
    }
    for (int d = 0; d < 2; d++) {
        snprintf(out, MAX_PATH, "%s\\%s", dirs[d], strrchr(url, '/') + 1);
        if (dirs[d][0] && exists(out) && hash_file(out, BCRYPT_SHA256_ALGORITHM, 32, hex) && !strcmp(hex, sha256))
            return 1;
    }
    return 0;
}

/* a list of tools (g_tools, g_pack_tools), each fetched once: download, check, unpack with Windows' tar. A tool counts as there by its .ok file,
 * written only once it unpacked whole (Cancel during the unpacking leaves its files but no .ok, so the next Build
 * fetches it again) */
static int fetch(const Tool *list, size_t count) {
    char check[MAX_PATH], ok[MAX_PATH + 4], dir[MAX_PATH], zip[MAX_PATH], tar[MAX_PATH], hex[65], cmd[MAX_PATH * 3];
    ExpandEnvironmentStringsA("%SystemRoot%\\System32\\tar.exe", tar, MAX_PATH); /* not a tar from Git, which cannot unzip */
    for (size_t i = 0; i < count; i++) {
        snprintf(check, sizeof check, "%s\\%s", g_root, list[i].check);
        snprintf(ok, sizeof ok, "%s.ok", check);
        if (exists(ok) && exists(check)) continue; /* a tool whose file went is fetched again */
        if (strlen(g_root) > 120) { /* zig's deepest file is 114 characters below build\tools\zig-0.14.1 */
            post_log("This folder's path is too long for the build tools (%u characters, 120 at most). Move the port to a "
                     "shorter one, such as C:\\Games\\RedlineRecompiled, then try again.\r\n", (unsigned)strlen(g_root));
            return 0;
        }
        snprintf(dir, sizeof dir, "%s\\%s", g_root, list[i].dir);
        SHCreateDirectoryExA(NULL, dir, NULL);
        int saved = saved_copy(list[i].url, list[i].sha256, zip);
        if (saved) post_log("Using %s from %s\r\n", list[i].what, zip);
        else {
            snprintf(zip, sizeof zip, "%s\\download.zip", dir);
            post_log("Downloading %s, %d MB: %s\r\n", list[i].what, list[i].mb, list[i].url);
            set_detail(list[i].what); /* until the first byte says how far it is */
            HRESULT hr = download(list[i].url, zip, list[i].what);
            if (FAILED(hr) && !g_cancel) {
                post_log("Windows' download failed (error %08lX), so trying with curl.\r\n", hr);
                set_detail(list[i].what);
                DeleteFileA(zip);
                curl_cmd(cmd, sizeof cmd, zip, list[i].url);
                Watch watch = {list[i].what, zip, list[i].mb, 1};
                HANDLE t = CreateThread(NULL, 0, watch_size, &watch, 0, NULL);
                for (int n = 0; n < 3 && FAILED(hr) && !g_cancel; n++) {
                    Sleep(n * 1000);
                    if (run(cmd) == 0) hr = S_OK;
                }
                watch.on = 0;
                if (t) WaitForSingleObject(t, INFINITE), CloseHandle(t);
            }
            set_detail("");
            if (g_cancel) {
                DeleteFileA(zip);
                return 0;
            }
            if (FAILED(hr)) {
                DeleteFileA(zip);
                post_log("The download failed with curl too. If the internet works in your browser, download this file "
                         "there and leave it in your Downloads folder:\r\n%s\r\n", list[i].url);
                post_log("Download %s in your browser (the link is in the details), then try again.\r\n",
                         strrchr(list[i].url, '/') + 1);
                return 0;
            }
            if (!hash_file(zip, BCRYPT_SHA256_ALGORITHM, 32, hex) || strcmp(hex, list[i].sha256)) {
                DeleteFileA(zip);
                post_log("%s did not match its checksum, so it was not used (a broken download, or not the file it "
                         "should be). Try again.\r\n", list[i].what);
                return 0;
            }
        }
        snprintf(cmd, sizeof cmd, "\"%s\" -xf \"%s\" -C \"%s\"", tar, zip, dir);
        set_detail("unpacking");
        DWORD code = run(cmd);
        set_detail("");
        if (!saved) DeleteFileA(zip); /* the player's own copy stays theirs */
        if (code || !exists(check)) {
            if (!g_cancel) post_log("Unpacking %s failed.\r\n", list[i].what);
            return 0;
        }
        FILE *mark = fopen(ok, "w");
        if (mark) fclose(mark);
    }
    return 1;
}

/* Windows can keep programs out of a folder: Program Files without administrator rights, a read-only drive, Documents
 * under ransomware protection. Said as what it is: it passed for a wrong disc or a failed download. One line in the
 * smallest window, as the next one: up to about 115 letters */
#define CANT_WRITE "The port cannot write in its own folder, as in Program Files or Documents. Move it to one such as " \
                   "C:\\Games\\Redline."
/* and with letters that Windows' code page lacks (Cyrillic on an English PC), nothing in the folder is found by its path */
#define ODD_NAME "The name of the port's folder, or of one it is in, has letters it cannot use. Move it to one such as " \
                 "C:\\Games\\Redline."
static int g_odd_name;
static const char *root_fault(void) { /* why nothing can be built here, or NULL */
    if (g_odd_name) return ODD_NAME;
    CreateDirectoryA("build", NULL);
    FILE *f = fopen("build\\write.test", "w");
    if (f) fclose(f), DeleteFileA("build\\write.test");
    return f ? NULL : CANT_WRITE;
}

static int fetch_tools(void) {
    char check[MAX_PATH];
    if (const char *fault = root_fault()) {
        post_log("%s\r\n", fault);
        return 0;
    }
    if (!fetch(g_tools, sizeof g_tools / sizeof g_tools[0])) return 0;
    /* the embeddable Python finds modules only where its ._pth says: its own folder (capstone) and tools\ */
    snprintf(check, sizeof check, "%s\\build\\tools\\python-3.12.10\\python312._pth", g_root);
    FILE *f = fopen(check, "w");
    if (!f) {
        post_log("Windows does not let the port write %s. Remove the build\\tools folder, then try again.\r\n", check);
        return 0;
    }
    fputs("python312.zip\n.\n../../../tools\n", f);
    fclose(f);
    post_log("The build tools are ready (build\\tools).\r\n");
    return 1;
}

/* an XBE's title and version, from its certificate; 0 if it is not one. Not its region: the USA Rev 1 Forza.xbe is
 * marked for every region (7), so editions cannot be told apart by it */
static int xbe_title(const char *path, char title[128], unsigned *version) {
    unsigned char h[0x1000];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    unsigned cert = n >= 0x11C ? *(unsigned *)(h + 0x118) - *(unsigned *)(h + 0x104) : 0;
    if (memcmp(h, "XBEH", 4) || cert + 0xB0 > n) return 0;
    wchar_t w[41];
    memcpy(w, h + cert + 0xC, 80), w[40] = 0;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, title, 128, NULL, NULL);
    *version = *(unsigned *)(h + cert + 0xAC);
    return 1;
}

/* the folder holds the disc this port was made for (its Forza.xbe, by SHA-1): 1; else 0, with what it holds instead
 * (detail, maybe empty) and a one-line headline */
static int disc_check(const char *dir, char *detail, size_t dn, char *head, size_t hn) {
    char xbe[MAX_PATH], hex[41], title[128];
    unsigned version;
    detail[0] = 0;
    snprintf(xbe, sizeof xbe, "%s\\Forza.xbe", dir);
    if (!exists(xbe)) snprintf(xbe, sizeof xbe, "%s\\default.xbe", dir);
    if (sha1_file(xbe, hex)) {
        int profile = !strcmp(hex, FORZA_SHA1_USA) ? GAME_PROFILE_USA :
                      !strcmp(hex, FORZA_SHA1_WORLD) ? GAME_PROFILE_WORLD : GAME_PROFILE_UNKNOWN;
        if (profile) {
            g_source_profile = profile;
            snprintf(head, hn, "\xE2\x9C\x93 supported disc: Forza Motorsport (%s)", profile_name(profile));
            return 1;
        }
    }
    if (exists(xbe) && xbe_title(xbe, title, &version) && version != 70) {
        snprintf(detail, dn, "This disc's Forza.xbe is \"%s\" version %u (SHA-1 %s). The port is made for one exact disc, "
                 "Forza Motorsport USA Rev 1 or World (version 70). Other editions and releases have different code, "
                 "which this build does not support.", title, version, hex);
        snprintf(head, hn, "Unsupported Forza Motorsport release (version %u).", version);
    } else if (exists(xbe)) {
        /* editions can share a version (World's is said to be 70 too, PR #78), so this may be a perfect copy of one */
        snprintf(detail, dn, "This Forza.xbe (SHA-1 %s) is another edition's, such as World, or a changed or damaged copy. The "
                 "port is made for one exact disc, Forza Motorsport (USA) (Rev 1). If that is the disc you have, make the "
                 "image again from it, or try another copy.", hex);
        snprintf(head, hn, "This is another edition, such as World, or a changed or damaged copy: the port needs the USA disc, Rev 1.");
    } else {
        snprintf(xbe, sizeof xbe, "%s\\default.xbe", dir);
        if (xbe_title(xbe, title, &version))
            snprintf(head, hn, "This is \"%s\", not Forza Motorsport: choose USA Rev 1 or World.", title);
        else
            snprintf(head, hn, "No Forza.xbe here: choose the folder that holds the game's Forza.xbe and media folder.");
    }
    return 0;
}

/* copies the named files of a disc image's top folder (an XISO, or a full-disc dump: the volume where xiso_extract.py
 * looks for it) into dir, so the disc can be checked before anything else; 0 if it is no Xbox disc image, -1 if it ends
 * inside one of them */
static int iso_top_files(const char *iso, const char *dir, const char *const *names, int n) {
    static const long long bases[] = {0, 0x18300000, 0x0FD90000, 0x02080000};
    FILE *f = fopen(iso, "rb");
    if (!f) return 0;
    unsigned char vd[2048];
    long long base = -1;
    for (int i = 0; i < 4 && base < 0; i++)
        if (!_fseeki64(f, bases[i] + 32 * 2048, SEEK_SET) && fread(vd, 1, 2048, f) == 2048 &&
            !memcmp(vd, "MICROSOFT*XBOX*MEDIA", 20) && !memcmp(vd + 0x7EC, "MICROSOFT*XBOX*MEDIA", 20))
            base = bases[i];
    unsigned size = base < 0 ? 0 : *(unsigned *)(vd + 24);
    unsigned char *t = size && size < (1u << 24) ? (unsigned char *)malloc(size) : NULL;
    if (!t || _fseeki64(f, base + 2048LL * *(unsigned *)(vd + 20), SEEK_SET) || fread(t, 1, size, f) != size) {
        free(t), fclose(f);
        return 0;
    }
    CreateDirectoryA(dir, NULL);
    int r = 1;
    /* the entries form a binary tree: left and right (dword offsets), sector, size, attributes, name length, name */
    unsigned *stack = (unsigned *)malloc(sizeof(unsigned) * (size / 4 + 1)), sp = 0;
    unsigned char *seen = (unsigned char *)calloc(size / 4 + 1, 1);
    stack[sp++] = 0;
    while (sp) {
        unsigned off = stack[--sp];
        if (off + 14 > size || seen[off / 4]) continue;
        seen[off / 4] = 1;
        unsigned left = *(unsigned short *)(t + off), right = *(unsigned short *)(t + off + 2);
        unsigned sector = *(unsigned *)(t + off + 4), len = *(unsigned *)(t + off + 8), nlen = t[off + 13];
        if (left == 0xFFFF) continue; /* padding */
        if (left) stack[sp++] = left * 4;
        if (right) stack[sp++] = right * 4;
        if (t[off + 12] & 0x10 || off + 14 + nlen > size || len > (64u << 20)) continue;
        char name[256], path[MAX_PATH];
        memcpy(name, t + off + 14, nlen), name[nlen] = 0;
        for (int k = 0; k < n; k++) {
            if (_stricmp(name, names[k])) continue;
            unsigned char *data = (unsigned char *)malloc(len ? len : 1);
            snprintf(path, sizeof path, "%s\\%s", dir, names[k]);
            FILE *o = NULL;
            if (!data || _fseeki64(f, base + 2048LL * sector, SEEK_SET) || fread(data, 1, len, f) != len) r = -1;
            else o = fopen(path, "wb");
            if (o) fwrite(data, 1, len, o), fclose(o);
            free(data);
        }
    }
    free(stack), free(seen), free(t), fclose(f);
    return r;
}

/* the chosen ISO or folder is the disc this port was made for: as disc_check */
static int source_check(const char *src, char *detail, size_t dn, char *head, size_t hn) {
    static const char *const names[] = {"Forza.xbe", "default.xbe"};
    int ok = 0, r;
    detail[0] = 0;
    if (const char *fault = root_fault()) {
        snprintf(head, hn, "%s", fault);
        return 0;
    }
    if (!is_iso(src)) return disc_check(src, detail, dn, head, hn);
    if (!(r = iso_top_files(src, "build\\disc", names, 2)))
        snprintf(head, hn, "This .iso is not an Xbox disc image, or cannot be read.");
    else if (r < 0)
        snprintf(head, hn, "This disc image is incomplete: it ends too early. Copy it again, or make it again from the disc.");
    else if (!exists("build\\disc\\Forza.xbe") && !exists("build\\disc\\default.xbe"))
        snprintf(head, hn, "This disc image has no Forza.xbe: it is not Forza Motorsport USA Rev 1 or World.");
    else
        ok = disc_check("build\\disc", detail, dn, head, hn);
    DeleteFileA("build\\disc\\Forza.xbe"), DeleteFileA("build\\disc\\default.xbe"), RemoveDirectoryA("build\\disc");
    return ok;
}

/* the game folder already holds the right Forza.xbe (an ISO unpacked by an earlier build, or the chosen folder) */
static int unpacked(void) {
    char game[MAX_PATH], xbe[MAX_PATH], hex[41];
    game_dir(game);
    snprintf(xbe, sizeof xbe, "%s\\Forza.xbe", game);
    if (!exists(xbe)) snprintf(xbe, sizeof xbe, "%s\\default.xbe", game);
    if (!sha1_file(xbe, hex)) return 0;
    int profile = !strcmp(hex, FORZA_SHA1_USA) ? GAME_PROFILE_USA :
                  !strcmp(hex, FORZA_SHA1_WORLD) ? GAME_PROFILE_WORLD : GAME_PROFILE_UNKNOWN;
    return profile && profile == g_source_profile;
}

static void game_xbe_path(const char *game, char *xbe, size_t n) {
    snprintf(xbe, n, "%s\\Forza.xbe", game);
    if (!exists(xbe)) snprintf(xbe, n, "%s\\default.xbe", game);
}

/* on choosing (and at the start): whether it is the right disc, at once, under the chosen path */
static char g_disc_note[256];
static int g_disc_bad;
static void check_source(void) {
    char detail[1024], game[MAX_PATH];
    game_dir(game);
    g_disc_note[0] = 0, g_disc_bad = 0;
    g_failed = g_pack_failed = 0; /* another copy's */
    if (g_source[0])
        g_disc_bad = !source_check(unpacked() ? game : g_source, detail, sizeof detail, g_disc_note, sizeof g_disc_note);
}

/* the build's check: what is wrong in the log, its headline last */
static int source_ok(const char *src) {
    char detail[1024];
    g_disc_bad = !source_check(src, detail, sizeof detail, g_disc_note, sizeof g_disc_note);
    if (!g_disc_bad) return 1;
    post_log("%s%s%s\r\n", detail, detail[0] ? "\r\n" : "", g_disc_note);
    return 0;
}

/* ---------------- a new player's starting settings ---------------- */

/* nothing built, played or chosen here yet: no finished build (0.1.0's was a .lib, then the exe), no saves where the
 * game would keep them, and at most WinMain's language in recomp.ini. Everyone else keeps the settings they know. */
static int new_player(void) {
    char exe[MAX_PATH + 24], lib[MAX_PATH + 32], hdd[MAX_PATH + 8], s[256];
    snprintf(exe, sizeof exe, "%s\\build\\redline.exe", g_root);
    snprintf(lib, sizeof lib, "%s\\build\\forza_recomp.lib", g_root);
    game_dir(hdd);
    strcat(hdd, "\\..\\hdd");
    GetPrivateProfileSectionA("recomp", s, sizeof s, g_rini);
    return !built_once() && !(exists(exe) && exists(lib)) && !exists(hdd) &&
           (!*s || (!strncmp(s, "language=", 9) && !s[strlen(s) + 1]));
}

/* the memory, in MB, that the card the game will use (chosen as in render_init) has of its own; 0 if it shares the
 * processor's, or there is any doubt */
static unsigned card_memory(char *name, int n) {
    IDXGIFactory6 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    ID3D11Device *d = NULL;
    DXGI_ADAPTER_DESC1 ad = {};
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 o = {};
    const char *gpu = getenv("RENDER_GPU");
    unsigned mb = 0;
    if (GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version")) return 0; /* calls no card's memory shared */
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) &&
        SUCCEEDED(f->EnumAdapterByGpuPreference(0, gpu && !strcmp(gpu, "low") ? DXGI_GPU_PREFERENCE_MINIMUM_POWER
                                                                             : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                IID_PPV_ARGS(&a))) &&
        SUCCEEDED(a->GetDesc1(&ad)) &&
        SUCCEEDED(D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d, NULL, NULL)) &&
        SUCCEEDED(d->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o, sizeof o)) && !o.UnifiedMemoryArchitecture)
        mb = (unsigned)(ad.DedicatedVideoMemory >> 20);
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, n, NULL, NULL);
    if (d) d->Release();
    if (a) a->Release();
    if (f) f->Release();
    return mb;
}

/* A sharper first picture where the card is up to it: 1080i, with the frame drawn 2x from 6 GB and 1x from 4 GB (cards
 * report a little less than that). The rest start at the defaults. Measured in a race: a Ryzen's own 2-unit Radeon held
 * 60 a second at 1080i 1x, and made 40 at 2x.
 * shortcut: memory stands for speed (a GT 730 with 4 GB is slow), time a frame instead if players report slow starts */
static void starting_settings(const char *card, unsigned mb) {
    if (mb < 3500) return;
    WritePrivateProfileStringA("recomp", "videomode", "1080", g_rini);
    WritePrivateProfileStringA("recomp", "anisotropy", "16", g_rini);
    if (mb < 5500) WritePrivateProfileStringA("recomp", "renderscale", "1", g_rini);
    post_log("Starting settings for your %s: Video mode 1080i, Render scale %s, Texture filter 16x. Settings changes them.\r\n",
             card, mb < 5500 ? "1x" : "2x");
}

static DWORD WINAPI build_thread(void *arg) {
    (void)arg;
    char game[MAX_PATH], xbe[MAX_PATH], cmd[2048];
    int ok = 0;
    game_dir(game);
    step(0);
    /* the disc first: a wrong one stops in seconds, before the tools' 95 MB and the disc's 3.6 GB (an ISO unpacked
     * before is checked in game\, as the image may be gone) */
    if (!source_ok(unpacked() ? game : g_source) || !fetch_tools()) goto done;
    if (is_iso(g_source)) {
        step(1);
        /* also over an unpacked one, while the image is here: up to 0.3.0, one stopped part way (Cancel, a full drive)
         * passed for whole. The tool only adds what is missing. */
        char detail[1024], head[256];
        if (!unpacked() || source_check(g_source, detail, sizeof detail, head, sizeof head)) {
            post_log("Unpacking the disc (3.6 GB, or what is missing of it)...\r\n");
            snprintf(cmd, sizeof cmd, "%s tools\\xiso_extract.py \"%s\" game", PYTHON, g_source);
            if (run(cmd)) goto done;
        }
    }
    step(2);
    if (!source_ok(game)) goto done; /* what was unpacked */
    game_xbe_path(game, xbe, sizeof xbe);
    post_log("Forza.xbe is Forza Motorsport (%s).\r\n", profile_name(g_source_profile));
    step(3);
    char analysis[MAX_PATH];
    snprintf(analysis, sizeof analysis, "analysis\\%s", profile_name(g_source_profile));
    CreateDirectoryA("analysis", NULL), CreateDirectoryA(analysis, NULL);
    char functions[MAX_PATH], symbols[MAX_PATH], hle[MAX_PATH];
    snprintf(functions, sizeof functions, "%s\\Forza.functions.json", analysis);
    snprintf(symbols, sizeof symbols, "%s\\Forza.symbols.json", analysis);
    snprintf(hle, sizeof hle, "runtime\\profiles\\%s\\hle.txt", profile_name(g_source_profile));
    WIN32_FILE_ATTRIBUTE_DATA address_profile_time = {}, functions_time = {};
    int rescan_functions = !GetFileAttributesExA("runtime\\forza_addresses.h", GetFileExInfoStandard,
                                                  &address_profile_time) ||
                           !GetFileAttributesExA(functions, GetFileExInfoStandard, &functions_time) ||
                           CompareFileTime(&address_profile_time.ftLastWriteTime, &functions_time.ftLastWriteTime) > 0;
    if (rescan_functions) {
        snprintf(cmd, sizeof cmd, "%s tools\\find_functions.py \"%s\" \"%s\"", PYTHON, xbe, functions);
        if (run(cmd)) goto done;
    }
    if (!exists(symbols)) {
        if (run(PYTHON " tools\\oovpa_pp.py")) goto done;
        snprintf(cmd, sizeof cmd, "%s tools\\find_symbols.py \"%s\" build\\oovpa third_party\\nxdk\\xboxkrnl.exe.def "
                 "\"%s\"", PYTHON, xbe, symbols);
        if (run(cmd)) goto done;
    }
    step(4);
    snprintf(cmd, sizeof cmd, "%s tools\\lift.py \"%s\" \"%s\" recomp --hle \"%s\" --symbols \"%s\"",
             PYTHON, xbe, functions, hle, symbols);
    if (run(cmd)) goto done;
    if (new_player()) {
        char card[256] = "";
        unsigned mb = card_memory(card, sizeof card);
        starting_settings(card, mb);
    }
    step(5);
    snprintf(cmd, sizeof cmd, "%s tools\\build.py --zig --profile %s", PYTHON, profile_name(g_source_profile));
    if (run(cmd)) goto done;
    post_log("\r\nDone: press Play.\r\n");
    ok = 1;
done:
    if (!ok) post_log(g_cancel ? "\r\nCancelled.\r\n" : "\r\nThe build stopped; the log above says why. " REPORT_HINT "\r\n");
    PostMessageA(g_wnd, WM_DONE, ok, 0);
    return 0;
}

static void log_start(void) {
    SetWindowTextA(g_log, "");
    CreateDirectoryA("build", NULL);
    g_log_file = fopen(BUILD_LOG, "wb");
    g_logged = g_log_file != NULL;
}

static void start_build(void) {
    if (!g_source[0] || InterlockedCompareExchange(&g_busy, 1, 0)) return;
    g_cancel = 0, g_failed = g_pack_failed = 0, g_step = 0, g_job = 0; /* the log and g_fail_line are this one's now */
    log_start();
    if (strcmp(files_version(), RECOMP_VERSION))
        post_log("This launcher is " RECOMP_VERSION ", the files here are %s.\r\n", files_version());
    CloseHandle(CreateThread(NULL, 0, build_thread, NULL, 0, NULL));
}

/* Make 4x textures: every texture on the disc (tools/texextract.py, into build\textures\dump), each upscaled 4x
 * (tools/texpack.py with Real-ESRGAN, into PACK_DIR), which the game loads with Texture pack on. Both skip what they
 * did before, so after Cancel it picks up where it stopped. */
static int pack_made(void) { return exists(PACK_DIR "\\aliases.txt"); }
static int pack_old(void) { return pack_made() && !exists(PACK_DIR "\\v2.txt"); }

static DWORD WINAPI pack_thread(void *arg) {
    (void)arg;
    char game[MAX_PATH], cmd[2048];
    int ok = 0;
    ULARGE_INTEGER free_bytes;
    game_dir(game);
    step(0);
    int need = exists(PACK_DIR) ? 2 : PACK_GB; /* picking up where it stopped: much of the room is taken already */
    if (GetDiskFreeSpaceExA(g_root, &free_bytes, NULL, NULL) && free_bytes.QuadPart < (ULONGLONG)need << 30) {
        post_log("This drive has %llu GB free; the 4x textures need about %d GB. Make room, then try again.\r\n",
                 free_bytes.QuadPart >> 30, need);
        goto done;
    }
    if (!fetch_tools() || !fetch(g_pack_tools, sizeof g_pack_tools / sizeof g_pack_tools[0])) goto done;
    step(1);
    snprintf(cmd, sizeof cmd, "%s tools\\texextract.py \"%s\" build\\textures\\dump", PYTHON, game);
    if (run(cmd)) goto done;
    step(2);
    if (run(PYTHON " tools\\texpack.py --out " PACK_DIR)) goto done;
    post_log("\r\nDone: the 4x textures are in " PACK_DIR ". Texture pack in Settings turns them on and off.\r\n");
    ok = 1;
done:
    if (!ok) post_log(g_cancel ? "\r\nCancelled: Make 4x textures picks up where it stopped.\r\n"
                               : "\r\nIt stopped; the log above says why. " REPORT_HINT "\r\n");
    PostMessageA(g_wnd, WM_DONE, ok, 1);
    return 0;
}

static void start_pack(void) {
    if (!g_source[0] || InterlockedCompareExchange(&g_busy, 1, 0)) return;
    g_cancel = 0, g_pack_failed = 0, g_step = 0, g_job = 1;
    log_start();
    CloseHandle(CreateThread(NULL, 0, pack_thread, NULL, 0, NULL));
}

static void cancel_build(void) {
    InterlockedExchange(&g_cancel, 1);
    HANDLE h = g_child;
    if (h) TerminateJobObject(h, 1);
}

/* "Report this problem", when either of them stopped */
static void report_stopped(void) {
    static char body[4000], log[REPORT_LOG];
    char title[300], game[MAX_PATH], disc[MAX_PATH], pc[700];
    const char *const folders[] = {g_root, "<port>", game, "<game>", disc, "<disc>", g_downloads, "<downloads>", NULL};
    ULARGE_INTEGER room = {};
    int english = 1;
    game_dir(game);
    snprintf(disc, sizeof disc, "%s", g_source);
    if (is_iso(disc) && strrchr(disc, '\\')) *strrchr(disc, '\\') = 0; /* the folder it is in */
    for (const char *c = g_root; *c; c++) english &= *c > 0;
    GetDiskFreeSpaceExA(g_root, &room, NULL, NULL);
    report_pc(pc, sizeof pc);
    log[0] = 0;
    if (g_logged) report_log(BUILD_LOG, NULL, log, sizeof log);
    snprintf(title, sizeof title, "%s: %s", g_job ? "4x textures" : g_disc_bad && !root_fault() ? "Disc" : "Build", g_fail_line);
    snprintf(body, sizeof body,
             "**Anything to add?** (what you have tried already, for example)\n\n\n**What stopped:** %s, step %d of %d (%s)\n"
             "**The error:** `%s`\n\n%s**The port's folder:** a path of %d letters%s, %.1f GB free on its drive\n"
             "**The game:** %s\n\n%s",
             g_job ? "Make 4x textures" : "the build", (int)g_step + 1, g_job ? PACK_STEPS : STEPS,
             g_job ? g_pack_step_names[g_step] : g_step_names[g_step], g_fail_line, pc, (int)strlen(g_root),
             english ? "" : ", not all of them English", room.QuadPart / 1073741824.0, is_iso(g_source) ? "a disc image" : "a game folder",
             *log ? "**The end of the log** (build\\build.log):\n" : "");
    report_open(title, body, log, folders);
}

/* a dropped or chosen ISO or folder; returns 0 (and says why) when it is neither */
static int set_source(const char *path) {
    char xbe[MAX_PATH];
    game_xbe_path(path, xbe, sizeof xbe);
    if (!is_iso(path) && !exists(xbe)) {
        MessageBoxA(g_wnd, "That is neither a disc image (.iso) nor a folder holding the game's Forza.xbe.", RECOMP_NAME,
                    MB_ICONWARNING);
        return 0;
    }
    snprintf(g_source, sizeof g_source, "%s", path);
    WritePrivateProfileStringA("launcher", "game", g_source, g_ini);
    check_source();
    return 1;
}

static void choose(int iso) {
    char path[MAX_PATH] = "";
    if (iso) {
        OPENFILENAMEA ofn = {sizeof ofn};
        ofn.hwndOwner = g_wnd;
        ofn.lpstrFilter = "Xbox disc image (*.iso)\0*.iso\0All files\0*.*\0";
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        /* NOCHANGEDIR: the dialog would make the ISO's folder our current one, and the build's analysis\ went there
         * while its steps run in the root (GitHub #5, #9) */
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetOpenFileNameA(&ofn)) return;
    } else {
        BROWSEINFOA bi = {g_wnd};
        bi.lpszTitle = "The game folder: the one holding Forza.xbe and media";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        LPITEMIDLIST id = SHBrowseForFolderA(&bi);
        if (!id || !SHGetPathFromIDListA(id, path)) return;
        CoTaskMemFree(id);
    }
    set_source(path);
}

/* The order slots and enabled keys are shared with runtime/file.c. */
#define MANAGER_MODS 24
static char g_mgr_names[MANAGER_MODS][64];
static int g_mgr_on[MANAGER_MODS], g_mgr_count, g_mgr_page, g_report_page;
static char g_report[512][768], g_scan_cmd[MANAGER_MODS * (MAX_PATH + 4) + 1024];
static int g_report_count, g_report_stale = 1, g_report_failed;
static volatile LONG g_scan_busy;

static void manager_paths(char *game, char *mods) {
    game_dir(game);
    if (!game[0]) snprintf(game, MAX_PATH, "%s\\game", g_root);
    snprintf(mods, MAX_PATH, "%s\\..\\mods", game);
}

static void manager_key(const char *name, char *key) {
    snprintf(key, 80, "mod_%s", name);
    for (char *p = key + 4; *p; ++p) if (!isalnum((unsigned char)*p)) *p = '_';
}

static int manager_name_cmp(const void *a, const void *b) {
    return _stricmp((const char *)a, (const char *)b);
}

static void manager_load(void) {
    char game[MAX_PATH], mods[MAX_PATH], pattern[MAX_PATH];
    manager_paths(game, mods);
    snprintf(pattern, sizeof pattern, "%s\\*", mods);
    char names[MANAGER_MODS][64];
    int count = 0, used[MANAGER_MODS] = {0};
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.' &&
                count < MANAGER_MODS && strlen(fd.cFileName) < sizeof names[0])
                strcpy(names[count++], fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(names, count, sizeof names[0], manager_name_cmp);
    g_mgr_count = 0;
    for (int slot = 0; slot < MANAGER_MODS; slot++) {
        char key[40], name[64];
        snprintf(key, sizeof key, "mod_order_%02d", slot);
        GetPrivateProfileStringA("recomp", key, "", name, sizeof name, g_rini);
        for (int i = 0; i < count; i++) if (!used[i] && !_stricmp(name, names[i])) {
            strcpy(g_mgr_names[g_mgr_count++], names[i]);
            used[i] = 1;
            break;
        }
    }
    for (int i = 0; i < count; i++) if (!used[i]) strcpy(g_mgr_names[g_mgr_count++], names[i]);
    for (int i = 0; i < g_mgr_count; i++) {
        char key[80];
        manager_key(g_mgr_names[i], key);
        g_mgr_on[i] = GetPrivateProfileIntA("recomp", key, 1, g_rini) != 0;
    }
    g_mgr_page = g_report_page = g_report_count = 0;
    g_report_stale = 1;
}

static void manager_save(void) {
    for (int i = 0; i < MANAGER_MODS; i++) {
        char key[40];
        snprintf(key, sizeof key, "mod_order_%02d", i);
        WritePrivateProfileStringA("recomp", key, i < g_mgr_count ? g_mgr_names[i] : "", g_rini);
    }
    g_report_stale = 1;
}

static DWORD WINAPI manager_scan_thread(void *) {
    char log[MAX_PATH];
    snprintf(log, sizeof log, "%s\\build\\modscan.log", g_root);
    DWORD code = run_sync(g_scan_cmd, log);
    PostMessageA(g_wnd, WM_MODSCAN, code, 0);
    return 0;
}

static void manager_scan(void) {
    if (InterlockedCompareExchange(&g_scan_busy, 1, 0)) return;
    char game[MAX_PATH], mods[MAX_PATH], output[MAX_PATH];
    manager_paths(game, mods);
    snprintf(output, sizeof output, "%s\\build\\modconflicts.txt", g_root);
    DeleteFileA(output); /* do not display a previous scan if the process cannot start */
    int n = snprintf(g_scan_cmd, sizeof g_scan_cmd, "%s tools\\inspect_mod_conflicts.py --game \"%s\" --output \"%s\"",
                     PYTHON, game, output);
    for (int i = 0; i < g_mgr_count && n > 0 && n < sizeof g_scan_cmd; i++) if (g_mgr_on[i])
        n += snprintf(g_scan_cmd + n, sizeof g_scan_cmd - n, " \"%s\\%s\"", mods, g_mgr_names[i]);
    if (n <= 0 || n >= sizeof g_scan_cmd) {
        InterlockedExchange(&g_scan_busy, 0);
        g_report_stale = 1;
        MessageBoxA(g_wnd, "Mod paths are too long to scan.", "Mods", MB_ICONWARNING);
        return;
    }
    HANDLE t = CreateThread(NULL, 0, manager_scan_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else InterlockedExchange(&g_scan_busy, 0);
}

static void manager_scan_done(DWORD code) {
    InterlockedExchange(&g_scan_busy, 0);
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\build\\modconflicts.txt", g_root);
    FILE *f = fopen(path, "rb");
    g_report_count = g_report_page = 0;
    if (f) {
        while (g_report_count < 512 && fgets(g_report[g_report_count], sizeof g_report[0], f)) {
            char *line = g_report[g_report_count++];
            line[strcspn(line, "\r\n")] = 0;
        }
        fclose(f);
    }
    if (!g_report_count) snprintf(g_report[g_report_count++], sizeof g_report[0], "Scan failed. See build/modscan.log.");
    g_report_failed = code != 0;
    g_report_stale = 0;
    InvalidateRect(g_wnd, NULL, FALSE);
}

/* collects enabled mod subdirectories, quoted and space-separated;
 * returns how many were found */
static int mod_dirs(char *out, size_t out_n) {
    char mods_dir[MAX_PATH], game[MAX_PATH];
    game_dir(game);
    if (g_source[0]) snprintf(mods_dir, sizeof mods_dir, "%s\\..\\mods", game);
    else snprintf(mods_dir, sizeof mods_dir, "%s\\mods", g_root);

    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", mods_dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { out[0] = 0; return 0; }

    int n = 0;
    out[0] = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == '.') continue;
        /* Match runtime/file.c's saved mod key and default enabled state. */
        char key[80];
        snprintf(key, sizeof key, "mod_%s", fd.cFileName);
        for (char *p = key + 4; *p; ++p)
            if (!isalnum((unsigned char)*p)) *p = '_';
        if (!GetPrivateProfileIntA("recomp", key, 1, g_rini)) continue;
        char p[MAX_PATH];
        if (snprintf(p, sizeof p, "%s\\%s", mods_dir, fd.cFileName) >= sizeof p) {
            FindClose(h);
            return -1;
        }
        size_t len = strlen(out);
        if (len + strlen(p) + 3 < out_n) {
            if (len) out[len++] = ' ';
            snprintf(out + len, out_n - len, "\"%s\"", p);
            n++;
        } else {
            FindClose(h);
            return -1;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

/* runs verify_mod.py on every mod in mods\ before the game starts.
 * Returns 0 when all enabled mods are valid; otherwise g_mod_fail_line
 * holds the last problem line and g_mod_merge_failed is set. */
static int check_mods(void) {
    char dirs[MAX_PATH * 4];
    int n = mod_dirs(dirs, sizeof dirs);
    if (n < 0) {
        snprintf(g_mod_fail_line, sizeof g_mod_fail_line, "Too many mod paths to check. Shorten the installation path.");
        g_mod_merge_failed = 1;
        return 1;
    }
    if (n == 0) { g_mod_fail_line[0] = 0; g_mod_merge_failed = 0; return 0; }

    char logf[MAX_PATH];
    snprintf(logf, sizeof logf, "build\\modcheck.log");
    char game[MAX_PATH], cmd[sizeof dirs + MAX_PATH + 128];
    game_dir(game);
    snprintf(cmd, sizeof cmd, "%s tools\\verify_mod.py --game \"%s\" %s", PYTHON, game, dirs);

    int code = (int)run_sync(cmd, logf);
    g_mod_merge_failed = code != 0;

    FILE *f = fopen(logf, "r");
    if (f) {
        g_mod_fail_line[0] = 0;
        char line[512];
        while (fgets(line, sizeof line, f)) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
            snprintf(g_mod_fail_line, sizeof g_mod_fail_line, "%s", line);
        }
        fclose(f);
    }
    return code;
}

/* the game, its errors and progress in build\redline.log (the Logs link) */
static void play(void) {
    char game[MAX_PATH], exe[MAX_PATH], line[MAX_PATH * 2 + 8], dir[MAX_PATH], logp[MAX_PATH];
    game_dir(game);
    snprintf(exe, sizeof exe, "%s\\build\\redline.exe", g_root);
    snprintf(dir, sizeof dir, "%s\\build", g_root);
    snprintf(logp, sizeof logp, "%s\\build\\redline.log", g_root);
    snprintf(line, sizeof line, "\"%s\" \"%s\"", exe, game);

    /* pre-flight: verify every mod before the game starts, so a bad merge is
     * visible here instead of only in the game's log */
    if (check_mods() != 0) {
        MessageBoxA(g_wnd, g_mod_fail_line[0] ? g_mod_fail_line
                                                : "A mod could not be loaded. See build\\modcheck.log.",
                    "Mods", MB_ICONWARNING | MB_OK);
        return;
    }

    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE log = CreateFileA(logp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, NULL);
    STARTUPINFOA si = {sizeof si};
    if (log != INVALID_HANDLE_VALUE) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = si.hStdError = log;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    }
    PROCESS_INFORMATION pi;
    if (CreateProcessA(exe, line, NULL, NULL, log != INVALID_HANDLE_VALUE, 0, NULL, dir, &si, &pi))
        CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    else MessageBoxA(g_wnd, "The game could not be started.", RECOMP_NAME, MB_ICONERROR);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
}

static void open_path(const char *rel_or_abs, int select_file) {
    char p[MAX_PATH * 2];
    if (rel_or_abs[1] == ':') snprintf(p, sizeof p, "%s", rel_or_abs);
    else snprintf(p, sizeof p, "%s\\%s", g_root, rel_or_abs);
    if (!exists(p)) {
        MessageBoxA(g_wnd, select_file ? "Nothing there yet: it appears once the game has run." : "That folder does not exist yet.",
                    RECOMP_NAME, MB_ICONINFORMATION);
        return;
    }
    ShellExecuteA(g_wnd, "open", p, NULL, NULL, SW_SHOWNORMAL);
}

/* ---------------- settings (build\recomp.ini, as the game's Recomp Settings) ---------------- */

typedef struct {
    const char *key, *label, *desc;
    int def, n, values[8];
    const char *names[8];
    int tab; /* of g_tab_names */
} Setting;
#define NTABS 3
static const char *const g_tab_names[NTABS] = {"Display", "Graphics", "Game & sound"};
static const Setting g_settings[] = { /* every row of the game's Recomp Settings, in tabs of at most 13 */
    {"language", "Language", "The language of the game's menus and text.", 1, 8, {1, 3, 4, 5, 6, 2, 7, 8},
     {"English", "Deutsch", "Fran\xC3\xA7" "ais", "Espa\xC3\xB1ol", "Italiano", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
      "\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4", "\xE4\xB8\xAD\xE6\x96\x87"}, 2},
    {"prompts", "Button prompts", "The buttons the game shows; Auto follows what you used last.", 0, 6, {0, 1, 2, 3, 5, 4},
     {"Auto", "Keyboard", "Xbox", "PlayStation", "Steam Deck", "Original"}, 2},
    {"shoulders", "Shift on shoulders", "In a race, a controller's RB shifts up and LB down.", 0, 2, {0, 1},
     {"Off", "On"}, 2},
    {"rumble", "Rumble strength", "How hard controllers rumble; the game's Controller Options turn it off.", 100, 4,
     {100, 75, 50, 25}, {"100%", "75%", "50%", "25%"}, 2},
    {"mouselook", "Mouse look", "Look around with the mouse in a race; its middle button looks ahead again.", 0, 3,
     {0, 1, 2}, {"Off", "Swings back", "Stays"}, 2},
    {"mousespeed", "Mouse speed", "Mouse look: how far the view turns as the mouse moves.", 100, 7,
     {25, 50, 75, 100, 150, 200, 300}, {"25%", "50%", "75%", "100%", "150%", "200%", "300%"}, 2},
    {"mouseinvert", "Invert mouse", "Mouse look: pushing the mouse away looks down, not up.", 0, 2, {0, 1},
     {"Off", "On"}, 2},
    {"achsound", "Achievement sound", "The game's fanfare when an achievement pops up.", 1, 2, {1, 0}, {"On", "Off"}, 2},
    {"renderscale", "Render scale", "Each frame drawn this many times larger: sharper, slower.", 2, 4, {1, 2, 3, 4},
     {"1x", "2x", "3x", "4x"}},
    {"fsr", "Upscaling", "NVIDIA DLSS (RTX) and AMD FSR 3 rebuild the picture from several frames.", 1, 4, {1, 2, 3, 0},
     {"FSR 1", "DLSS", "FSR 3", "Bilinear"}},
    {"framerate", "Frame rate", "Auto: your screen's refresh rate, so frames come evenly. 30 as on the Xbox.", 0, 5,
     {0, 60, 120, 144, 30}, {"Auto", "60", "120", "144", "30"}},
    {"fov", "Field of view", "A wider view while driving, from every camera.", 100, 5, {100, 110, 120, 130, 140},
     {"Original", "10% wider", "20% wider", "30% wider", "40% wider"}, 1},
    {"cardetail", "Car detail", "High: other cars keep badges, mirrors and exhausts further away.", 0, 2, {0, 1},
     {"Original", "High"}, 1},
    {"shadows", "Shadow quality", "High: a smooth edge on your car's shadow (render scale 2x or more).", 0, 2, {0, 1},
     {"Original", "High"}, 1},
    {"anisotropy", "Texture filter", "Keeps the road and other textures sharp at a distance.", 8, 5, {1, 2, 4, 8, 16},
     {"Off", "2x", "4x", "8x", "16x"}, 1},
    {"fullscreen", "Borderless fullscreen", "Fill the whole screen, with no title bar or frame (Alt+Enter in the game).",
     0, 2, {0, 1}, {"Off", "On"}},
    {"widescreen", "Widescreen", "Native 16:9 picture instead of 4:3; 720p and 1080i are always 16:9.", 1, 2, {1, 0}, {"On", "Off"}},
    {"ultrawide", "Ultrawide", "A wider view on an ultrawide screen; the HUD at its edges, menus 16:9.", 0, 2, {0, 1},
     {"Off", "On"}},
    {"menusides", "Menu sides", "With Ultrawide: the menus' sides filled from their picture, blurred, or black.", 1, 2,
     {1, 0}, {"Filled", "Black"}},
    {"videomode", "Video mode", "The game's own resolution; 720p and 1080i are HD: sharper, slower.", 480, 3, {480, 720, 1080},
     {"480p", "720p", "1080i"}},
    {"hdr", "HDR (experimental)", "Glints and lights brighter than white, on a screen with HDR on in Windows.", 0, 2, {0, 1},
     {"Off", "On"}},
    {"hdrwhite", "HDR brightness", "How bright white text and the picture are; lower leaves the lights more room.", 0, 8,
     {0, 100, 150, 200, 250, 300, 400, 500},
     {"Auto", "100 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits", "500 nits"}},
    {"hdrpeak", "HDR peak", "The brightest your screen can show; Auto: what it tells Windows.", 0, 8,
     {0, 400, 600, 800, 1000, 1500, 2000, 4000},
     {"Auto", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits", "4000 nits"}},
    {"texpack", "Texture pack", "Replacement textures, such as the 4x upscaled pack.", 1, 2, {1, 0}, {"On", "Off"}, 1},
    {"videos", "Upscaled videos", "The cutscenes upscaled 4x in place of the originals.", 1, 2, {1, 0}, {"On", "Off"}, 1},
    {"texdump", "Texture dump", "Saves every new texture to textures\\dump, to make a pack from.", 0, 2, {0, 1},
     {"Off", "On"}, 1},
    {"enhaudio", "Enhanced audio", "Clearer sound, reverb, fuller bass and wider stereo.", 1, 2, {1, 0}, {"On", "Off"}, 2},
    {"speakers", "Speakers", "Auto plays the game's 5.1 mix on 5.1 and 7.1 speakers.", 0, 2, {0, 1}, {"Auto", "Stereo"},
     2},
};
static int g_tab; /* the settings tab shown */
#define NSETTINGS (int)(sizeof g_settings / sizeof g_settings[0])

/* the game's language number (as the Language setting) for Windows' display language; English if the game lacks it.
 * The same in the runtime (kernel.c) */
static int windows_language(void) {
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_JAPANESE: return 2;
    case LANG_GERMAN: return 3;
    case LANG_FRENCH: return 4;
    case LANG_SPANISH: return 5;
    case LANG_ITALIAN: return 6;
    case LANG_KOREAN: return 7;
    case LANG_CHINESE: return 8;
    default: return 1;
    }
}

static int setting_index(int i) { /* of the saved value; the default's if it is none of them */
    const Setting *s = &g_settings[i];
    int v = GetPrivateProfileIntA("recomp", s->key, s->def, g_rini);
    for (int k = 0; k < s->n; k++)
        if (s->values[k] == v) return k;
    for (int k = 0; k < s->n; k++)
        if (s->values[k] == s->def) return k;
    return 0;
}

static void setting_cycle(int i, int dir) {
    const Setting *s = &g_settings[i];
    int k = (setting_index(i) + dir + s->n) % s->n;
    char v[16];
    snprintf(v, sizeof v, "%d", s->values[k]);
    CreateDirectoryA("build", NULL);
    WritePrivateProfileStringA("recomp", s->key, v, g_rini);
}

/* ---------------- drawing ---------------- */

static ID2D1Factory *g_d2d;
static IDWriteFactory *g_dw;
static ID2D1HwndRenderTarget *g_rt;
static IDWriteTextFormat *g_f_head, *g_f_sub, *g_f_body, *g_f_btn, *g_f_btn_big, *g_f_small, *g_f_logo, *g_f_logo2,
    *g_f_pct, *g_f_label, *g_f_line;
static float g_dpi = 96;
static int g_page;      /* 0 main, 1 settings, 2 what's new, 3 Make 4x textures */
static int g_details;   /* the build's log shown */
static int g_hover = -1, g_press = -1;
static int g_focus = -1, g_pad_mode; /* the gamepad's or keyboard's item, and whether its ring shows (pad_poll) */
static ULONGLONG g_anim; /* GetTickCount64 at start, for the progress shimmer */

/* clickable things: ids; the rectangles of this frame (DIPs) */
enum {
    B_ISO = 1, B_FOLDER, B_BUILD, B_PLAY, B_SETTINGS, B_DETAILS, B_CANCEL, B_DONE, B_SAVES, B_LOGS, B_GAME, B_REBUILD,
    B_CHANGE, B_UPDATE, B_CHANGELOG, B_TAB0, B_TAB1, B_TAB2, B_MODS, B_MUSIC, B_PHOTOS, B_PACK, B_PACK_GO, B_REPORT, B_SET0 = 100,
    B_MGR_TOGGLE = 300, B_MGR_UP = 330, B_MGR_DOWN = 360,
    B_MGR_PREV = 390, B_MGR_NEXT, B_MGR_SCAN, B_MGR_REPORT, B_MGR_FOLDER, B_MGR_BACK
};
typedef struct {
    int id;
    D2D1_RECT_F r;
} Hit;
static Hit g_hits[64];
static int g_nhits;

static D2D1_COLOR_F rgb(unsigned c, float a = 1) {
    return D2D1::ColorF(((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, a);
}
#define C_TEXT 0xF3EEEE
#define C_MUTED 0xAE9FA1
#define C_FAINT 0x75696A
#define C_RED 0xE3262E
#define C_RED_HI 0xF4434A
#define C_RED_LO 0xB71E25
#define C_AMBER 0xF2A33A

static ID2D1SolidColorBrush *g_brush; /* the target's one brush, recoloured for each use */
static ID2D1SolidColorBrush *brush(D2D1_COLOR_F c) {
    g_brush->SetColor(c);
    return g_brush;
}

static IDWriteTextFormat *font(const wchar_t *family, float size, DWRITE_FONT_WEIGHT w) {
    IDWriteTextFormat *f = NULL;
    g_dw->CreateTextFormat(family, NULL, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    return f;
}

static void text(const char *s, IDWriteTextFormat *f, D2D1_RECT_F r, unsigned color, float alpha = 1,
                 DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    wchar_t w[1024];
    int n = report_widen(s, w, 1024);
    f->SetTextAlignment(align);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_rt->DrawText(w, n, f, r, brush(rgb(color, alpha)));
}

static float text_width(const char *s, IDWriteTextFormat *f) {
    wchar_t w[512];
    int n = report_widen(s, w, 512);
    IDWriteTextLayout *l;
    float width = 0;
    if (SUCCEEDED(g_dw->CreateTextLayout(w, n, f, 4000, 200, &l))) {
        DWRITE_TEXT_METRICS m;
        l->GetMetrics(&m);
        width = m.widthIncludingTrailingWhitespace;
        l->Release();
    }
    return width;
}

static void hit(int id, D2D1_RECT_F r) {
    if (g_nhits < 64) g_hits[g_nhits].id = id, g_hits[g_nhits++].r = r;
}

static void rounded(D2D1_RECT_F r, float radius, D2D1_COLOR_F fill, D2D1_COLOR_F line, float width = 1) {
    D2D1_ROUNDED_RECT rr = {r, radius, radius};
    if (fill.a > 0) g_rt->FillRoundedRectangle(rr, brush(fill));
    if (line.a > 0) g_rt->DrawRoundedRectangle(rr, brush(line), width);
}

/* styles: 0 primary (red), 1 quiet (outlined), 2 link (text) */
static void button(int id, const char *label, D2D1_RECT_F r, int style, int enabled = 1, IDWriteTextFormat *f = NULL) {
    int hover = enabled && g_hover == id, press = enabled && g_press == id;
    if (style == 0) {
        unsigned c = !enabled ? 0x4A3335 : press ? C_RED_LO : hover ? C_RED_HI : C_RED;
        rounded(r, 10, rgb(c), rgb(0, 0));
        text(label, f ? f : g_f_btn, r, enabled ? 0xFFFFFF : C_FAINT, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (style == 1) {
        rounded(r, 10, rgb(0xFFFFFF, press ? 0.12f : hover ? 0.08f : 0.04f), rgb(0xFFFFFF, enabled ? 0.16f : 0.06f));
        text(label, f ? f : g_f_btn, r, enabled ? C_TEXT : C_FAINT, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        text(label, f ? f : g_f_small, r, hover ? 0xFFFFFF : C_MUTED, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (hover) g_rt->DrawLine(D2D1::Point2F(r.left + 2, r.bottom - 6), D2D1::Point2F(r.right - 2, r.bottom - 6),
                                  brush(rgb(0xFFFFFF, 0.6f)), 1);
    }
    if (enabled) hit(id, r);
}

/* an arc of the circle (cx, cy, r) from angle a to b (radians, clockwise on screen), stroked */
static void arc(float cx, float cy, float r, float a, float b, D2D1_COLOR_F c, float width) {
    ID2D1PathGeometry *path = NULL;
    ID2D1GeometrySink *sink = NULL;
    g_d2d->CreatePathGeometry(&path);
    path->Open(&sink);
    sink->BeginFigure(D2D1::Point2F(cx + cosf(a) * r, cy + sinf(a) * r), D2D1_FIGURE_BEGIN_HOLLOW);
    for (int i = 1; i <= 96; i++) {
        float t = a + (b - a) * i / 96;
        sink->AddLine(D2D1::Point2F(cx + cosf(t) * r, cy + sinf(t) * r));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    g_rt->DrawGeometry(path, brush(c), width);
    sink->Release(), path->Release();
}

/* The Redline Recompiled emblem, as tools/make_icon.py draws it for the icons: a gauge's dial (135 to 405 degrees)
 * whose last fifth is the redline, ticks, a needle from behind a bold italic R into the redline (small: a red hub
 * instead of the R). (cx, cy) the dial's middle, r its radius, a the opacity. */
static void emblem(float cx, float cy, float r, float a, int letter) {
    const float pi = 3.14159265f, a0 = pi * 0.75f, sweep = pi * 1.5f, split = a0 + sweep * 0.8f;
    float rim = r * 0.139f, red = r * 0.278f;
    arc(cx, cy, r, a0, split, rgb(C_TEXT, a), rim);
    arc(cx, cy, r + (red - rim) / 2, split, a0 + sweep, rgb(C_RED, a), red);
    for (int i = 1; letter && i <= 6; i++) {
        float t = a0 + sweep * i / 8;
        g_rt->DrawLine(D2D1::Point2F(cx + cosf(t) * r * 0.78f, cy + sinf(t) * r * 0.78f),
                       D2D1::Point2F(cx + cosf(t) * r * 0.88f, cy + sinf(t) * r * 0.88f), brush(rgb(C_TEXT, a)), r * 0.067f);
    }
    float an = a0 + sweep * 0.86f, nx = -sinf(an), ny = cosf(an), half = r * 0.067f, from = letter ? r * 0.3f : 0;
    D2D1_POINT_2F p[3] = {{cx + cosf(an) * from + nx * half, cy + sinf(an) * from + ny * half},
                          {cx + cosf(an) * r * 1.02f, cy + sinf(an) * r * 1.02f},
                          {cx + cosf(an) * from - nx * half, cy + sinf(an) * from - ny * half}};
    ID2D1PathGeometry *path = NULL;
    ID2D1GeometrySink *sink = NULL;
    g_d2d->CreatePathGeometry(&path);
    path->Open(&sink);
    sink->BeginFigure(p[0], D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(p + 1, 2);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    g_rt->FillGeometry(path, brush(rgb(C_RED, a)));
    sink->Release(), path->Release();
    if (!letter) {
        g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.19f, r * 0.19f), brush(rgb(C_RED, a)));
        return;
    }
    static IDWriteTextFormat *f;
    static float f_size;
    if (!f || f_size != r * 1.39f) {
        if (f) f->Release();
        f_size = r * 1.39f;
        g_dw->CreateTextFormat(L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_BLACK, DWRITE_FONT_STYLE_ITALIC,
                               DWRITE_FONT_STRETCH_NORMAL, f_size, L"en-us", &f);
    }
    if (f) text("R", f, D2D1::RectF(cx - r, cy - r + r * 0.02f, cx + r, cy + r + r * 0.02f), 0xFFFFFF, a,
                DWRITE_TEXT_ALIGNMENT_CENTER);
}

/* the backdrop: a dark warm gradient, the emblem large and faint on the right, speed streaks low left */
static void backdrop(float w, float h) {
    ID2D1LinearGradientBrush *g = NULL;
    ID2D1GradientStopCollection *stops = NULL;
    D2D1_GRADIENT_STOP s[3] = {{0, rgb(0x1A0B0D)}, {0.55f, rgb(0x0D0809)}, {1, rgb(0x060506)}};
    g_rt->CreateGradientStopCollection(s, 3, &stops);
    g_rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(w, h)), stops, &g);
    g_rt->FillRectangle(D2D1::RectF(0, 0, w, h), g);
    g->Release(), stops->Release();

    emblem(w * 0.72f, h * 0.55f, h * 0.36f, 0.09f, 1);
    for (int i = 0; i < 7; i++) { /* speed streaks */
        float y = h - 70 - i * 14.0f, x0 = -40.0f + i * 30, len = 260.0f + (i * 97 % 5) * 60;
        g_rt->DrawLine(D2D1::Point2F(x0, y), D2D1::Point2F(x0 + len, y), brush(rgb(i == 2 ? C_RED : 0xFFFFFF, i == 2 ? 0.20f : 0.035f)), 3);
    }
}

static void logo(float x, float y) {
    emblem(x + 12, y + 12, 10, 1, 0);
    text("REDLINE", g_f_logo, D2D1::RectF(x + 32, y - 4, x + 140, y + 26), C_TEXT);
    text("RECOMPILED", g_f_logo2, D2D1::RectF(x + 32 + text_width("REDLINE", g_f_logo) + 6, y - 4, x + 400, y + 26), C_MUTED);
}

/* the name of a setting's value, by the setting's key (rows move as settings are added) */
static const char *setting_name(const char *key) {
    for (int i = 0; i < NSETTINGS; i++)
        if (!strcmp(g_settings[i].key, key)) return g_settings[i].names[setting_index(i)];
    return "?";
}

static void settings_summary(char *out, size_t n) {
    snprintf(out, n, "%s  \xC2\xB7  Render %s  \xC2\xB7  %s  \xC2\xB7  %s fps  \xC2\xB7  Textures %s  \xC2\xB7  Audio %s",
             setting_name("videomode"), setting_name("renderscale"), setting_name("fsr"), setting_name("framerate"), setting_name("texpack"),
             strcmp(setting_name("enhaudio"), "On") ? "original" : "enhanced");
}

/* where the pages begin: higher in a low window, so that the tallest (Build, 380 units) still ends above the footer */
static float page_top(float h) {
    float top = h * 0.24f < 150 ? 150 : h * 0.24f;
    return top <= h - 440 ? top : h - 440 < 64 ? 64 : h - 440;
}

static void draw_main(float w, float h, float x0, float top) {
    float cw = w - x0 * 2 > 620 ? 620 : w - x0 * 2;
    if (g_busy) {
        int pack = g_job == 1, s = g_step, steps = pack ? PACK_STEPS : STEPS;
        text(pack ? "Making the 4x textures\xE2\x80\xA6" : "Building\xE2\x80\xA6", g_f_head, D2D1::RectF(x0, top, x0 + 900, top + 64), C_TEXT);
        text(pack ? pack_old() ? "A few minutes on a fast graphics card. Cancel stops it; it picks up where it stopped next time."
                               : "An hour or more on a fast graphics card. Cancel stops it; it picks up where it stopped next time."
                  : "The first build takes about ten minutes; later ones only redo what changed.",
             g_f_sub, D2D1::RectF(x0, top + 66, x0 + 1000, top + 96), C_MUTED);
        D2D1_RECT_F card = D2D1::RectF(x0, top + 124, x0 + cw, top + 124 + 150);
        rounded(card, 14, rgb(0xFFFFFF, 0.045f), rgb(0xFFFFFF, 0.08f));
        char pct[16], what[256], detail[96];
        float frac; /* of the whole */
        if (pack) { /* weighted, with the step's own progress */
            float in = g_sub_total ? (float)g_sub_done / g_sub_total : 0;
            int before = 0;
            for (int i = 0; i < s; i++) before += g_pack_weight[i];
            frac = (before + g_pack_weight[s] * in) / 100;
            snprintf(pct, sizeof pct, "%d%%", (int)(frac * 100));
        } else frac = (s + 0.5f) / STEPS, snprintf(pct, sizeof pct, "%d%%", s * 100 / STEPS);
        get_detail(detail, sizeof detail);
        snprintf(what, sizeof what, "%s%s%s  (step %d of %d)", pack ? g_pack_step_names[s] : g_step_names[s],
                 detail[0] ? ": " : "", detail, s + 1, steps);
        text(pct, g_f_pct, D2D1::RectF(card.left + 24, card.top + 16, card.left + 200, card.top + 66), C_TEXT);
        text(what, g_f_body, D2D1::RectF(card.left + 24, card.top + 68, card.right - 24, card.top + 92), C_MUTED);
        D2D1_RECT_F bar = D2D1::RectF(card.left + 24, card.top + 104, card.right - 24, card.top + 110);
        rounded(bar, 3, rgb(0xFFFFFF, 0.08f), rgb(0, 0));
        float done = (bar.right - bar.left) * frac;
        rounded(D2D1::RectF(bar.left, bar.top, bar.left + done, bar.bottom), 3, rgb(C_RED), rgb(0, 0));
        float phase = (float)((GetTickCount64() - g_anim) % 1600) / 1600; /* a light running along the done part */
        float sx = bar.left + (done + 120) * phase - 120;
        rounded(D2D1::RectF(sx < bar.left ? bar.left : sx, bar.top, sx + 120 > bar.left + done ? bar.left + done : sx + 120, bar.bottom), 3,
                rgb(0xFFFFFF, 0.35f), rgb(0, 0));
        button(B_DETAILS, g_details ? "Hide details" : "Show details", D2D1::RectF(card.left + 16, card.bottom - 34, card.left + 130, card.bottom - 6), 2);
        button(B_CANCEL, "Cancel", D2D1::RectF(card.right - 120, card.bottom - 36, card.right - 20, card.bottom - 8), 2);
        return;
    }
    if (built() && !g_failed) {
        text("Ready to race", g_f_head, D2D1::RectF(x0, top, x0 + 900, top + 64), C_TEXT);
        char sum[256];
        settings_summary(sum, sizeof sum);
        text(sum, g_f_sub, D2D1::RectF(x0, top + 66, x0 + 900, top + 96), C_MUTED);
        D2D1_RECT_F play_r = D2D1::RectF(x0, top + 132, x0 + 250, top + 196);
        button(B_PLAY, "      Play", play_r, 0, 1, g_f_btn_big);
        { /* the play triangle */
            float tx = play_r.left + 84, ty = (play_r.top + play_r.bottom) / 2;
            ID2D1PathGeometry *path = NULL;
            ID2D1GeometrySink *sink = NULL;
            g_d2d->CreatePathGeometry(&path);
            path->Open(&sink);
            D2D1_POINT_2F p[3] = {{tx, ty - 11}, {tx + 18, ty}, {tx, ty + 11}};
            sink->BeginFigure(p[0], D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLines(p + 1, 2);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            g_rt->FillGeometry(path, brush(rgb(0xFFFFFF)));
            sink->Release(), path->Release();
        }
        button(B_SETTINGS, "Settings", D2D1::RectF(x0 + 266, top + 132, x0 + 406, top + 196), 1);
        if (!pack_made() || pack_old())
            button(B_PACK, g_pack_failed ? "4x textures: try again" : pack_old() ? "Update 4x textures" : "Make 4x textures",
                   D2D1::RectF(x0 + 422, top + 132, x0 + 642, top + 196), 1);
        if (g_pack_failed) { /* why the last Make 4x textures stopped, over the game's path; the log under it */
            text(g_fail_line, g_f_small, D2D1::RectF(x0, top + 100, w - x0, top + 124), C_AMBER);
            button(B_DETAILS, g_details ? "Hide details" : "Show details", D2D1::RectF(x0 + 658, top + 134, x0 + 818, top + 162), 2);
            button(B_REPORT, "Report this problem", D2D1::RectF(x0 + 658, top + 166, x0 + 818, top + 194), 2);
        }
        char src[MAX_PATH + 32];
        snprintf(src, sizeof src, "Game: %s", g_source);
        text(src, g_f_small, D2D1::RectF(x0, top + 214, x0 + 700, top + 236), C_FAINT);
        button(B_CHANGE, "Change", D2D1::RectF(x0 + 8 + text_width(src, g_f_small), top + 212, x0 + 70 + text_width(src, g_f_small), top + 238), 2);
        return;
    }
    if (g_failed) { /* what went wrong, the way on, and the log under it (place_log) */
        text("The build stopped", g_f_head, D2D1::RectF(x0, top, x0 + 900, top + 64), C_TEXT);
        text(g_fail_line, g_f_sub, D2D1::RectF(x0, top + 66, w - x0, top + 96), C_AMBER);
        button(B_BUILD, "Try again", D2D1::RectF(x0, top + 120, x0 + 200, top + 170), 0, 1, g_f_btn_big);
        button(B_DETAILS, g_details ? "Hide details" : "Show details", D2D1::RectF(x0 + 216, top + 132, x0 + 336, top + 160), 2);
        button(B_CHANGE, "Choose another copy", D2D1::RectF(x0 + 346, top + 132, x0 + 506, top + 160), 2);
        button(B_REPORT, "Report this problem", D2D1::RectF(x0 + 516, top + 132, x0 + 676, top + 160), 2);
        return;
    }
    int update = built_once(); /* built by an earlier version */
    text(update ? "Update your build" : "Build your copy", g_f_head, D2D1::RectF(x0, top, x0 + 900, top + 64), C_TEXT);
    text(g_failed ? g_fail_line : g_disc_bad ? g_disc_note
         : update ? "This version changes the game too, so it is built again from your disc. Saves and settings stay."
                  : "Forza Motorsport is recompiled on this PC from your own disc. Nothing is uploaded.",
         g_f_sub, D2D1::RectF(x0, top + 66, w - x0, top + 96), g_failed || g_disc_bad ? C_AMBER : C_MUTED);
    D2D1_RECT_F card = D2D1::RectF(x0, top + 124, x0 + cw, top + 124 + 176);
    rounded(card, 14, rgb(0xFFFFFF, 0.045f), rgb(0xFFFFFF, 0.08f));
    D2D1_RECT_F drop = D2D1::RectF(card.left + 16, card.top + 16, card.right - 16, card.top + 88);
    ID2D1StrokeStyle *dash = NULL;
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties();
    sp.dashStyle = D2D1_DASH_STYLE_DASH;
    g_d2d->CreateStrokeStyle(sp, NULL, 0, &dash);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(drop, 10, 10), brush(rgb(0xFFFFFF, 0.18f)), 1.5f, dash);
    if (dash) dash->Release();
    text("Drop your disc image (.iso) or extracted game folder here", g_f_body, D2D1::RectF(drop.left, drop.top, drop.right, drop.bottom),
         C_MUTED, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
    button(B_ISO, "Choose disc image", D2D1::RectF(card.left + 16, card.top + 104, card.left + 196, card.top + 144), 1);
    button(B_FOLDER, "Choose game folder", D2D1::RectF(card.left + 206, card.top + 104, card.left + 396, card.top + 144), 1);
    char note[300] = ""; /* after the path: it is the right disc (wrong: the line above says why) */
    if (!g_disc_bad && g_disc_note[0]) snprintf(note, sizeof note, "  \xC2\xB7  %s", g_disc_note);
    float left = card.left + 18, end = card.right - 16 - text_width(note, g_f_small);
    text(g_source[0] ? g_source : "Forza Motorsport (Xbox, USA). Nothing chosen yet.", g_f_line,
         D2D1::RectF(left, card.top + 148, end, card.top + 172), g_source[0] ? C_TEXT : C_FAINT);
    text(note, g_f_small, D2D1::RectF(min(left + text_width(g_source, g_f_small), end), card.top + 148, card.right, card.top + 172), C_TEXT);
    button(B_BUILD, g_failed ? "Try again" : update ? "Update" : "Build", D2D1::RectF(x0, card.bottom + 24, x0 + 220, card.bottom + 80), 0,
           g_source[0] != 0, g_f_btn_big);
    if (g_failed) button(B_DETAILS, g_details ? "Hide details" : "Show details", D2D1::RectF(x0 + 236, card.bottom + 38, x0 + 360, card.bottom + 66), 2);
    else text(update ? "It takes a few minutes, like the first build." : "Nothing to install. The first build downloads its tools (about 95 MB) and the upscalers.",
              g_f_small, D2D1::RectF(x0 + 240, card.bottom + 24, x0 + 900, card.bottom + 80), C_FAINT);
}

/* page 3: what Make 4x textures does, before it starts */
static void draw_pack(float w, float h, float x0, float top) {
    float cw = w - x0 * 2 > 760 ? 760 : w - x0 * 2;
    text("4x textures", g_f_head, D2D1::RectF(x0, top, x0 + 900, top + 64), C_TEXT);
    text("Every texture on your disc, made four times as detailed with Real-ESRGAN on your graphics card: sharper roads, "
         "cars, signs and scenery. Like the build, it is made on this PC from your own disc.",
         g_f_body, D2D1::RectF(x0, top + 70, x0 + cw, top + 130), C_TEXT);
    text(pack_old() ? "Yours are from an earlier version. The update takes a few minutes on a fast graphics card: the speedometer gets its clear digits "
         "back, the menus' backgrounds lose their thin dark lines, and the car, event and maker icons are no longer smaller "
         "than the game's own. Everything else stays as it is; what it replaces goes to build\\replaced_textures."
         : "It takes about an hour and a half on a fast graphics card, and several hours on others. Cancel stops it at "
         "any time, and the next time it picks up where it stopped. It needs about 12 GB of free space and a "
         "dedicated graphics card (any from the last ten years). The first time, it downloads its tools: Real-ESRGAN and two "
         "Python packages, about 67 MB.",
         g_f_body, D2D1::RectF(x0, top + 134, x0 + cw, top + 230), C_MUTED);
    button(B_PACK_GO, pack_old() ? "Update them" : exists(PACK_DIR) ? "Carry on" : "Make them", D2D1::RectF(x0, top + 246, x0 + 220, top + 302), 0, 1, g_f_btn_big);
    button(B_DONE, "Back", D2D1::RectF(x0 + 236, top + 256, x0 + 336, top + 292), 2);
    (void)h;
}

static void draw_manager(float w, float h, float x0) {
    float cw = w - 2 * x0 > 850 ? 850 : w - 2 * x0;
    float top = 96, y = 192, rowh = 52;
    int busy = g_scan_busy != 0;
    text("Mod Manager", g_f_head, D2D1::RectF(x0, top, x0 + 500, top + 64), C_TEXT);
    text("Load order runs top to bottom. Later mods win conflicting changes.", g_f_sub,
         D2D1::RectF(x0, top + 62, x0 + cw, top + 90), C_MUTED);
    button(B_MGR_BACK, "Back", D2D1::RectF(x0 + cw - 110, top + 12, x0 + cw, top + 52), 1);
    if (!g_mgr_count) text("No mod folders found.", g_f_body, D2D1::RectF(x0, y, x0 + cw, y + 40), C_MUTED);
    for (int row = 0, i = g_mgr_page * 5; row < 5 && i < g_mgr_count; row++, i++) {
        float ry = y + row * rowh;
        D2D1_RECT_F r = D2D1::RectF(x0, ry, x0 + cw, ry + rowh - 4);
        rounded(r, 8, rgb(0xFFFFFF, 0.045f), rgb(0xFFFFFF, 0.08f));
        char label[100];
        snprintf(label, sizeof label, "%d. %s", i + 1, g_mgr_names[i]);
        text(label, g_f_label, D2D1::RectF(x0 + 14, ry, x0 + cw - 230, r.bottom), C_TEXT);
        button(B_MGR_TOGGLE + i, g_mgr_on[i] ? "ON" : "OFF",
               D2D1::RectF(x0 + cw - 220, ry + 5, x0 + cw - 150, r.bottom - 5), g_mgr_on[i] ? 0 : 2, !busy);
        button(B_MGR_UP + i, "Up", D2D1::RectF(x0 + cw - 140, ry + 5, x0 + cw - 78, r.bottom - 5), 2, !busy && i > 0);
        button(B_MGR_DOWN + i, "Down", D2D1::RectF(x0 + cw - 70, ry + 5, x0 + cw - 8, r.bottom - 5), 2,
               !busy && i + 1 < g_mgr_count);
    }
    float by = y + 5 * rowh + 8;
    button(B_MGR_PREV, "Previous", D2D1::RectF(x0, by, x0 + 100, by + 36), 2, g_mgr_page > 0);
    button(B_MGR_NEXT, "Next", D2D1::RectF(x0 + 110, by, x0 + 210, by + 36), 2, (g_mgr_page + 1) * 5 < g_mgr_count);
    button(B_MGR_FOLDER, "Open folder", D2D1::RectF(x0 + 220, by, x0 + 350, by + 36), 2);
    button(B_MGR_SCAN, busy ? "Scanning..." : "Scan conflicts", D2D1::RectF(x0 + 360, by, x0 + 510, by + 36), 1, !busy);
    button(B_MGR_REPORT, "View report", D2D1::RectF(x0 + 520, by, x0 + 650, by + 36), 2,
           !busy && !g_report_stale && g_report_count > 0);
    text(g_report_stale ? "Scan after changing the order or enabled mods." :
         g_report_failed ? "Scan failed. Open the report for details." : "Conflict report is up to date.",
         g_f_small, D2D1::RectF(x0, by + 42, x0 + cw, by + 66), C_MUTED);
}

static void draw_mod_report(float w, float h, float x0) {
    float cw = w - 2 * x0 > 850 ? 850 : w - 2 * x0;
    text("Mod conflicts", g_f_head, D2D1::RectF(x0, 96, x0 + 500, 160), C_TEXT);
    button(B_MGR_BACK, "Back", D2D1::RectF(x0 + cw - 110, 108, x0 + cw, 148), 1);
    text("Each line shows the affected member or file and the winning mod.", g_f_sub,
         D2D1::RectF(x0, 158, x0 + cw, 184), C_MUTED);
    for (int row = 0, i = g_report_page * 8; row < 8 && i < g_report_count; row++, i++) {
        float y = 192 + row * 42;
        text(g_report[i], g_f_small, D2D1::RectF(x0, y, x0 + cw, y + 40), C_TEXT);
    }
    button(B_MGR_PREV, "Previous", D2D1::RectF(x0, 540, x0 + 100, 578), 2, g_report_page > 0);
    button(B_MGR_NEXT, "Next", D2D1::RectF(x0 + 110, 540, x0 + 210, 578), 2, (g_report_page + 1) * 8 < g_report_count);
    text("Full report: build/modconflicts.txt", g_f_small, D2D1::RectF(x0, 584, x0 + cw, 608), C_MUTED);
}

static void draw_settings(float w, float h, float x0, float top) {
    top = min(96, max(64, h - 546)); /* a long page: from just under the logo, closer to it in a low window (11 rows: 546) */
    float cw = w - x0 * 2 > 760 ? 760 : w - x0 * 2, y = top + 96;
    text("Settings", g_f_head, D2D1::RectF(x0, top, x0 + 600, top + 64), C_TEXT);
    text("The same as Recomp Settings in the game's main menu. Click a value to change it.", g_f_sub,
         D2D1::RectF(x0, top + 62, x0 + 900, top + 88), C_MUTED);
    for (int t = 0; t < NTABS; t++) { /* the tabs, beside the title; LB / RB (Tab on the keyboard) switch them too */
        D2D1_RECT_F r = D2D1::RectF(x0 + 200 + 136 * t, top + 16, x0 + 330 + 136 * t, top + 52);
        int id = B_TAB0 + t, on = g_tab == t;
        if (on || g_hover == id) rounded(r, 10, rgb(0xFFFFFF, on ? 0.10f : 0.05f), rgb(0xFFFFFF, on ? 0.16f : 0.08f));
        if (on) g_rt->FillRectangle(D2D1::RectF(r.left + 18, r.bottom - 3, r.right - 18, r.bottom - 1), brush(rgb(C_RED)));
        text(g_tab_names[t], g_f_label, r, on ? C_TEXT : C_MUTED, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        hit(id, r);
    }
    button(B_DONE, "Done", D2D1::RectF(x0 + cw - 140, top + 12, x0 + cw, top + 56), 0);
    int rows = 0;
    for (int i = 0; i < NSETTINGS; i++) rows += g_settings[i].tab == g_tab;
    float rowh = min(34, (h - 64 - y - 12) / rows), in = (rowh - 18) / 2; /* closer in a low window: above the footer */
    D2D1_RECT_F card = D2D1::RectF(x0, y, x0 + cw, y + rowh * rows + 12);
    rounded(card, 14, rgb(0x0E0A0B, 0.92f), rgb(0xFFFFFF, 0.08f)); /* opaque enough that the dial stays behind */
    for (int i = 0, row = 0; i < NSETTINGS; i++) {
        if (g_settings[i].tab != g_tab) continue;
        float ry = y + 6 + rowh * row;
        if (row++) g_rt->DrawLine(D2D1::Point2F(card.left + 16, ry), D2D1::Point2F(card.right - 16, ry), brush(rgb(0xFFFFFF, 0.05f)), 1);
        text(g_settings[i].label, g_f_label, D2D1::RectF(card.left + 20, ry, card.left + 190, ry + rowh), C_TEXT);
        text(g_settings[i].desc, rowh < 32 ? g_f_line : g_f_small, D2D1::RectF(card.left + 190, ry, card.right - 200, ry + rowh), C_FAINT);
        D2D1_RECT_F val = D2D1::RectF(card.right - 180, ry + in, card.right - 20, ry + rowh - in);
        int id = B_SET0 + i, hov = g_hover == id || g_hover == id + 50;
        rounded(val, 8, rgb(0xFFFFFF, hov ? 0.10f : 0.05f), rgb(0xFFFFFF, 0.10f));
        text(g_settings[i].names[setting_index(i)], g_f_label, val, C_TEXT, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        text("\xE2\x80\xB9", g_f_label, D2D1::RectF(val.left + 6, val.top, val.left + 26, val.bottom), C_MUTED, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        text("\xE2\x80\xBA", g_f_label, D2D1::RectF(val.right - 26, val.top, val.right - 6, val.bottom), C_MUTED, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        hit(id, val);
        hit(id + 50, D2D1::RectF(val.left, val.top, val.left + 40, val.bottom)); /* the left arrow goes back: after val,
                                                                                    since hit_test takes the last */
    }
}

static const Hit *hit_of(int id); /* the gamepad's focus (below) */
static void focus_default(void);

/* page 2: this version's changes, once, the first start after an update (g_news). Longer than the card (0.3.0's
 * were, #29), it scrolls: the mouse wheel, or up and down on the keyboard or a controller; a bar shows where */
static float g_news_scroll, g_news_max;
static void draw_news(float w, float h, float x0) {
    float top = 96, cw = w - x0 * 2 > 760 ? 760 : w - x0 * 2;
    text("What's new in " RECOMP_VERSION, g_f_head, D2D1::RectF(x0, top, x0 + cw - 160, top + 64), C_TEXT);
    button(B_DONE, "Done", D2D1::RectF(x0 + cw - 140, top + 12, x0 + cw, top + 56), 0);
    D2D1_RECT_F card = D2D1::RectF(x0, top + 84, x0 + cw, h - 104);
    rounded(card, 14, rgb(0x0E0A0B, 0.92f), rgb(0xFFFFFF, 0.08f));
    int n = MultiByteToWideChar(CP_UTF8, 0, g_news, -1, NULL, 0);
    wchar_t *wt = (wchar_t *)malloc(n * sizeof(wchar_t));
    IDWriteTextLayout *l = NULL;
    D2D1_RECT_F view = D2D1::RectF(card.left + 24, card.top + 18, card.right - 24, card.bottom - 14);
    if (wt && MultiByteToWideChar(CP_UTF8, 0, g_news, -1, wt, n)) {
        g_f_body->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        g_f_body->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); /* text() sets it back for the rest */
        g_dw->CreateTextLayout(wt, n - 1, g_f_body, view.right - view.left, 100000, &l);
    }
    if (l) {
        DWRITE_TEXT_METRICS m;
        l->GetMetrics(&m);
        float vh = view.bottom - view.top;
        g_news_max = m.height > vh ? m.height - vh : 0;
        g_news_scroll = g_news_scroll < 0 ? 0 : g_news_scroll > g_news_max ? g_news_max : g_news_scroll;
        g_rt->PushAxisAlignedClip(view, D2D1_ANTIALIAS_MODE_ALIASED);
        g_rt->DrawTextLayout(D2D1::Point2F(view.left, view.top - g_news_scroll), l, brush(rgb(C_TEXT)));
        g_rt->PopAxisAlignedClip();
        if (g_news_max > 0) { /* the bar, in the card's right margin */
            float thumb = vh * vh / m.height < 40 ? 40 : vh * vh / m.height, y = view.top + (vh - thumb) * g_news_scroll / g_news_max;
            rounded(D2D1::RectF(card.right - 14, view.top, card.right - 10, view.bottom), 2, rgb(0xFFFFFF, 0.08f), rgb(0, 0));
            rounded(D2D1::RectF(card.right - 14, y, card.right - 10, y + thumb), 2, rgb(C_RED), rgb(0, 0));
        }
        l->Release();
    }
    free(wt);
    button(B_CHANGELOG, "Every change: CHANGELOG.md", D2D1::RectF(x0, h - 100, x0 + 230, h - 60), 2);
}

static void draw(void) {
    if (!g_rt || !g_brush) return;
    g_nhits = 0;
    g_rt->BeginDraw();
    D2D1_SIZE_F sz = g_rt->GetSize();
    float w = sz.width, h = sz.height, x0 = w > 1000 ? 72.0f : 40.0f;
    backdrop(w, h);
    logo(x0, 28);
    const char *files = files_version();
    int mixed = strcmp(files, RECOMP_VERSION) != 0; /* an update unzipped only in part: said on every page */
    if (mixed || g_update_tag[0]) { /* a newer release: the notes and its page on a click (update_offer) */
        char msg[160];
        int newer = version_key(files) > version_key(RECOMP_VERSION);
        if (mixed)
            snprintf(msg, sizeof msg, "%s still %s: close the launcher, then unzip %s here again",
                     newer ? "This launcher is" : "The files here are", newer ? RECOMP_VERSION : files, newer ? files : RECOMP_VERSION);
        else snprintf(msg, sizeof msg, "Version %s is out: see what's new", g_update_tag);
        float tw = text_width(msg, g_f_label) + 24;
        D2D1_RECT_F r = D2D1::RectF(w - x0 - tw, 22, w - x0, 54);
        rounded(r, 8, rgb(C_AMBER, g_hover == B_UPDATE ? 0.22f : 0.12f), rgb(C_AMBER, 0.5f));
        text(msg, g_f_label, r, C_AMBER, 1, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (!mixed) hit(B_UPDATE, r);
    }
    float top = page_top(h);
    if (g_page == 5) draw_manager(w, h, x0);
    else if (g_page == 6) draw_mod_report(w, h, x0);
    else if (g_page == 1) draw_settings(w, h, x0, top);
    else if (g_page == 2 && g_news) draw_news(w, h, x0);
    else if (g_page == 3 && !g_busy) draw_pack(w, h, x0, top);
    else draw_main(w, h, x0, top);
    /* the footer */
    g_rt->FillRectangle(D2D1::RectF(0, h - 48, w, h), brush(rgb(0x070506, 0.92f)));
    g_rt->DrawLine(D2D1::Point2F(0, h - 48), D2D1::Point2F(w, h - 48), brush(rgb(0xFFFFFF, 0.06f)), 1);
    static const struct {
        int id;
        const char *label;
    } links[] = {{B_REBUILD, "Rebuild"}, {B_GAME, "Game folder"}, {B_MODS, "Mods"}, {B_MUSIC, "Music"}, {B_PHOTOS, "Photos"}, {B_LOGS, "Logs"}, {B_SAVES, "Saves"}};
    float x = w - x0;
    for (int i = 0; i < (int)(sizeof links / sizeof links[0]); i++) {
        if (links[i].id == B_REBUILD && (!built() || g_busy)) continue;
        float tw = text_width(links[i].label, g_f_small) + 20;
        button(links[i].id, links[i].label, D2D1::RectF(x - tw, h - 46, x, h - 2), 2);
        x -= tw + 8;
    }
#define ABOUT RECOMP_NAME " " RECOMP_VERSION "  \xC2\xB7  Made with the help of AI"
    static const char *const about[] = {ABOUT "  \xC2\xB7  Not affiliated with Microsoft or Turn 10 Studios",
                                        ABOUT "  \xC2\xB7  Not by Microsoft or Turn 10 Studios", ABOUT};
    int a = 0; /* the longest that fits before the links */
    while (a < 2 && text_width(about[a], g_f_small) > x - 8 - x0) a++;
    text(about[a], g_f_small, D2D1::RectF(x0, h - 48, x - 8, h), C_FAINT);
    if (g_pad_mode) { /* the gamepad's or keyboard's item: a ring round it (a page change moves it to the main action) */
        if (!hit_of(g_focus)) focus_default();
        const Hit *f = hit_of(g_focus);
        if (f) rounded(D2D1::RectF(f->r.left - 4, f->r.top - 4, f->r.right + 4, f->r.bottom + 4), 12, rgb(0, 0),
                       rgb(0xFFFFFF, 0.92f), 2.5f);
    }
    if (g_rt->EndDraw() == (HRESULT)D2DERR_RECREATE_TARGET) g_brush->Release(), g_rt->Release(), g_brush = NULL, g_rt = NULL;
}

/* the build log, a native edit control (selectable, copyable) under the progress card */
static void place_log(void) {
    RECT cr;
    GetClientRect(g_wnd, &cr);
    float s = g_dpi / 96, w = cr.right / s, h = cr.bottom / s, x0 = w > 1000 ? 72.0f : 40.0f;
    float top = page_top(h) + (g_busy ? 124 + 150 + 16 : g_pack_failed && !g_failed ? 250 : 190);
    int show = g_details && g_page == 0 && (g_busy || g_failed || g_pack_failed) && h - 64 - top > 60;
    SetWindowPos(g_log, NULL, (int)(x0 * s), (int)(top * s), (int)((w - 2 * x0) * s), (int)((h - 64 - top) * s),
                 SWP_NOZORDER | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
}

static void create_target(void) {
    if (g_rt) return;
    RECT cr;
    GetClientRect(g_wnd, &cr);
    D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties();
    p.dpiX = p.dpiY = g_dpi;
    g_d2d->CreateHwndRenderTarget(p, D2D1::HwndRenderTargetProperties(g_wnd, D2D1::SizeU(cr.right, cr.bottom)), &g_rt);
    if (g_rt) g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &g_brush);
}

static void click(int id) {
    if ((g_page == 5 || g_page == 6) && id >= B_MGR_TOGGLE) {
        if (id == B_MGR_BACK) g_page = g_page == 6 ? 5 : 0;
        else if (id == B_MGR_PREV) {
            if (g_page == 5 && g_mgr_page > 0) --g_mgr_page;
            if (g_page == 6 && g_report_page > 0) --g_report_page;
        } else if (id == B_MGR_NEXT) {
            if (g_page == 5 && (g_mgr_page + 1) * 5 < g_mgr_count) ++g_mgr_page;
            if (g_page == 6 && (g_report_page + 1) * 8 < g_report_count) ++g_report_page;
        } else if (id == B_MGR_SCAN && !g_scan_busy) manager_scan();
        else if (id == B_MGR_REPORT && !g_report_stale && g_report_count) g_page = 6;
        else if (id == B_MGR_FOLDER) {
            char game[MAX_PATH], mods[MAX_PATH];
            manager_paths(game, mods);
            CreateDirectoryA(mods, NULL);
            open_path(mods, 0);
        } else if (!g_scan_busy && g_page == 5) {
            if (id >= B_MGR_TOGGLE && id < B_MGR_TOGGLE + g_mgr_count) {
                int i = id - B_MGR_TOGGLE;
                char key[80];
                manager_key(g_mgr_names[i], key);
                if (WritePrivateProfileStringA("recomp", key, g_mgr_on[i] ? "0" : "1", g_rini)) {
                    g_mgr_on[i] ^= 1;
                    g_report_stale = 1;
                }
            } else {
                int i = id >= B_MGR_DOWN ? id - B_MGR_DOWN : id - B_MGR_UP;
                int j = id >= B_MGR_DOWN ? i + 1 : i - 1;
                if (id >= B_MGR_UP && id < B_MGR_DOWN + g_mgr_count &&
                    i >= 0 && i < g_mgr_count && j >= 0 && j < g_mgr_count) {
                    char name[64];
                    strcpy(name, g_mgr_names[i]); strcpy(g_mgr_names[i], g_mgr_names[j]); strcpy(g_mgr_names[j], name);
                    int on = g_mgr_on[i]; g_mgr_on[i] = g_mgr_on[j]; g_mgr_on[j] = on;
                    g_mgr_page = j / 5;
                    manager_save();
                }
            }
        }
        InvalidateRect(g_wnd, NULL, FALSE);
        return;
    }
    switch (id) {
    case B_ISO: choose(1); break;
    case B_FOLDER: choose(0); break;
    case B_CHANGE: g_source[0] = 0; check_source(); break;
    case B_BUILD:
    case B_REBUILD: g_page = 0; start_build(); break;
    case B_PLAY: play(); break;
    case B_SETTINGS: g_page = 1; break;
    case B_DONE: g_page = 0; break;
    case B_PACK: g_page = 3; break;
    case B_PACK_GO: g_page = 0; start_pack(); break;
    case B_TAB0:
    case B_TAB1:
    case B_TAB2: g_tab = id - B_TAB0; break;
    case B_DETAILS: g_details ^= 1; break;
    case B_CANCEL: cancel_build(); break;
    case B_REPORT: report_stopped(); break;
    case B_UPDATE: update_offer(); break;
    case B_CHANGELOG: {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s\\CHANGELOG.md", g_root);
        ShellExecuteA(g_wnd, "open", p, NULL, NULL, SW_SHOWNORMAL);
        break;
    }
    case B_SAVES: {
        char game[MAX_PATH], p[MAX_PATH * 2];
        game_dir(game);
        snprintf(p, sizeof p, "%s\\..\\hdd\\Partition1\\UDATA", game);
        open_path(g_source[0] ? p : "hdd", 0);
        break;
    }
    case B_LOGS: open_path("build\\redline.log", 1); break;
    case B_MODS:
        if (!g_scan_busy) manager_load();
        g_page = 5;
        break;
    case B_MGR_FOLDER: {
        char game[MAX_PATH], p[MAX_PATH * 2];
        game_dir(game);
        if (g_source[0]) snprintf(p, sizeof p, "%s\\..\\mods", game);
        else snprintf(p, sizeof p, "%s\\mods", g_root);
        char full[MAX_PATH];
        if (GetFullPathNameA(p, MAX_PATH, full, NULL)) snprintf(p, sizeof p, "%s", full); /* no "..": Explorer shows it */
        CreateDirectoryA(p, NULL);
        open_path(p, 0);
        break;
    }
    case B_MUSIC: /* beside this launcher, wherever the game folder is (runtime/music.c) */
        CreateDirectoryA("music", NULL);
        open_path("music", 0);
        break;
    case B_PHOTOS: { /* where the game saves its pictures (runtime/photo.c) */
        PWSTR w = NULL;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_CREATE, NULL, &w))) {
            wchar_t dir[MAX_PATH];
            swprintf(dir, MAX_PATH, L"%ls\\Redline Recompiled", w);
            CreateDirectoryW(dir, NULL);
            ShellExecuteW(g_wnd, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
        }
        CoTaskMemFree(w);
        break;
    }
    case B_GAME: {
        char game[MAX_PATH];
        game_dir(game);
        open_path(g_source[0] ? game : "game", 0);
        break;
    }
    default:
        if (id >= B_SET0 + 50) setting_cycle(id - B_SET0 - 50, -1);
        else if (id >= B_SET0) setting_cycle(id - B_SET0, 1);
    }
    place_log();
    InvalidateRect(g_wnd, NULL, FALSE);
}

static int hit_test(LPARAM lp) {
    float s = g_dpi / 96, x = GET_X_LPARAM(lp) / s, y = GET_Y_LPARAM(lp) / s;
    for (int i = g_nhits - 1; i >= 0; i--)
        if (x >= g_hits[i].r.left && x < g_hits[i].r.right && y >= g_hits[i].r.top && y < g_hits[i].r.bottom) return g_hits[i].id;
    return -1;
}

/* ---------------- a gamepad or the keyboard (#13: the launcher with a controller alone) ----------------
 * A focus ring moves over what can be clicked (the d-pad, the left stick, the arrow keys); A or Enter clicks it,
 * B or Esc goes back. On a setting, left and right step its value. The mouse hides the ring. */
static const Hit *hit_of(int id) {
    for (int i = g_nhits - 1; i >= 0; i--)
        if (g_hits[i].id == id) return &g_hits[i];
    return NULL;
}
static int navigable(int id) { return id < B_SET0 + 50 || id >= B_MGR_TOGGLE; }

static void focus_default(void) { /* the page's main action, else its first item */
    static const int first[] = {B_PACK_GO, B_PLAY, B_BUILD, B_DONE};
    for (int i = 0; i < 4; i++)
        if (hit_of(first[i])) {
            g_focus = first[i];
            return;
        }
    for (int i = 0; i < g_nhits; i++)
        if (navigable(g_hits[i].id)) {
            g_focus = g_hits[i].id;
            return;
        }
}

/* to the nearest item whose middle lies that way from the focused one's, sideways distance counting double */
static void focus_move(int dx, int dy) {
    const Hit *f = hit_of(g_focus);
    if (!f) {
        focus_default();
        return;
    }
    float fx = (f->r.left + f->r.right) / 2, fy = (f->r.top + f->r.bottom) / 2, best_score = 1e30f;
    int best = -1;
    for (int i = 0; i < g_nhits; i++) {
        const Hit *c = &g_hits[i];
        if (c->id == g_focus || !navigable(c->id)) continue;
        float ox = (c->r.left + c->r.right) / 2 - fx, oy = (c->r.top + c->r.bottom) / 2 - fy;
        float along = ox * dx + oy * dy, side = fabsf(ox * dy) + fabsf(oy * dx);
        if (along > 1 && along + 2 * side < best_score) best_score = along + 2 * side, best = c->id;
    }
    if (best >= 0) g_focus = best;
}

static void pad_nav(int dx, int dy) {
    int shown = g_pad_mode && hit_of(g_focus);
    g_pad_mode = 1;
    if (!shown) focus_default(); /* the first press shows where the ring is */
    else if (dx && g_page == 1 && g_focus >= B_SET0 && g_focus < B_SET0 + 50) setting_cycle(g_focus - B_SET0, dx);
    else if (dy && g_page == 2 && g_news_max > 0) g_news_scroll += dy * 90.0f; /* What's new: up and down scroll it */
    else focus_move(dx, dy);
    InvalidateRect(g_wnd, NULL, FALSE);
}
static void pad_choose(void) {
    int shown = g_pad_mode && hit_of(g_focus);
    g_pad_mode = 1;
    if (!shown) focus_default();
    else click(g_focus);
    InvalidateRect(g_wnd, NULL, FALSE);
}
static void pad_tab(int step) { /* LB / RB, Tab: the settings tab before or after, the ring on its name */
    if (g_page != 1) return;
    g_tab = (g_tab + step + NTABS) % NTABS;
    if (g_pad_mode) g_focus = B_TAB0 + g_tab;
    InvalidateRect(g_wnd, NULL, FALSE);
}
static void pad_back(void) { /* never Cancel: a build stops only on purpose */
    g_pad_mode = 1;
    if (g_page == 6) g_page = 5;
    else if (g_page) g_page = 0;
    else if (g_details && !g_busy) g_details = 0, place_log();
    InvalidateRect(g_wnd, NULL, FALSE);
}

/* the first connected pad, each timer tick: presses, and a held direction repeating after 0.4 s every 0.12 s */
static void pad_poll(void) {
    static DWORD slot, next_scan;
    static WORD last;
    static ULONGLONG repeat_at;
    XINPUT_STATE st;
    WORD b = 0;
    if (XInputGetState(slot, &st) != ERROR_SUCCESS) {
        if (GetTickCount() < next_scan) return; /* an empty slot is slow to ask: look for a pad twice a second */
        next_scan = GetTickCount() + 500;
        for (slot = 0; slot < 4 && XInputGetState(slot, &st) != ERROR_SUCCESS; slot++) {}
        if (slot == 4) {
            slot = 0, last = 0;
            return;
        }
    }
    b = st.Gamepad.wButtons;
    const SHORT dead = 16000; /* the stick as a d-pad */
    if (st.Gamepad.sThumbLX < -dead) b |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX > dead) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (st.Gamepad.sThumbLY > dead) b |= XINPUT_GAMEPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -dead) b |= XINPUT_GAMEPAD_DPAD_DOWN;
    const WORD dirs = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT;
    WORD down = b & ~last;
    ULONGLONG now = GetTickCount64();
    if (down & dirs) repeat_at = now + 400;
    else if ((b & dirs) && (b & dirs) == (last & dirs) && now >= repeat_at) down |= b & dirs, repeat_at = now + 120;
    last = b;
    if (down & XINPUT_GAMEPAD_DPAD_UP) pad_nav(0, -1);
    if (down & XINPUT_GAMEPAD_DPAD_DOWN) pad_nav(0, 1);
    if (down & XINPUT_GAMEPAD_DPAD_LEFT) pad_nav(-1, 0);
    if (down & XINPUT_GAMEPAD_DPAD_RIGHT) pad_nav(1, 0);
    if (down & XINPUT_GAMEPAD_A) pad_choose();
    if (down & XINPUT_GAMEPAD_B) pad_back();
    if (down & XINPUT_GAMEPAD_LEFT_SHOULDER) pad_tab(-1);
    if (down & XINPUT_GAMEPAD_RIGHT_SHOULDER) pad_tab(1);
}

static HBRUSH g_log_brush;

/* the screen's room for the window: a 1080p screen at 150% has 672 units above the taskbar, fewer than the window's 740 */
static RECT work_area(HWND h) {
    MONITORINFO m = {sizeof m};
    GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &m);
    return m.rcWork;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        create_target();
        draw();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_ACTIVATE: InvalidateRect(h, NULL, FALSE); break; /* back from unzipping an update: draw() looks for one */
    case WM_SIZE:
        if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        place_log();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_DPICHANGED: {
        g_dpi = (float)HIWORD(wp);
        if (g_rt) g_rt->SetDpi(g_dpi, g_dpi);
        RECT *r = (RECT *)lp, a = work_area(h); /* the size Windows suggests can be larger than the screen the window came to */
        SetWindowPos(h, NULL, r->left, r->top, min(r->right - r->left, a.right - a.left), min(r->bottom - r->top, a.bottom - a.top),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO *)lp;
        RECT a = work_area(h);
        m->ptMinTrackSize.x = min((LONG)(940 * g_dpi / 96), a.right - a.left);
        m->ptMinTrackSize.y = min((LONG)(700 * g_dpi / 96), a.bottom - a.top);
        return 0;
    }
    case WM_MOUSEWHEEL: /* What's new scrolls (the details log scrolls by itself) */
        if (g_page == 2 && g_news_max > 0) {
            g_news_scroll -= GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA * 60;
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        break;
    case WM_MOUSEMOVE: {
        static LPARAM last_pos = -1;
        if (lp != last_pos && last_pos != -1 && g_pad_mode) g_pad_mode = 0, InvalidateRect(h, NULL, FALSE); /* the mouse again */
        last_pos = lp;
        int id = hit_test(lp);
        if (id != g_hover) g_hover = id, InvalidateRect(h, NULL, FALSE);
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hover >= 0) g_hover = -1, InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursor(NULL, g_hover >= 0 ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        g_press = hit_test(lp);
        SetCapture(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        int id = hit_test(lp), was = g_press;
        g_press = -1;
        ReleaseCapture();
        if (id >= 0 && id == was) click(id);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_DROPFILES: {
        char path[MAX_PATH];
        if (!g_busy && DragQueryFileA((HDROP)wp, 0, path, MAX_PATH)) set_source(path);
        DragFinish((HDROP)wp);
        place_log();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (g_busy) InvalidateRect(h, NULL, FALSE);
        if (GetForegroundWindow() == h) pad_poll(); /* not a pad meant for the game or another window */
        return 0;
    case WM_KEYDOWN: /* the keyboard moves the same focus */
        switch (wp) {
        case VK_UP: pad_nav(0, -1); return 0;
        case VK_DOWN: pad_nav(0, 1); return 0;
        case VK_LEFT: pad_nav(-1, 0); return 0;
        case VK_RIGHT: pad_nav(1, 0); return 0;
        case VK_RETURN:
        case VK_SPACE: pad_choose(); return 0;
        case VK_ESCAPE:
        case VK_BACK: pad_back(); return 0;
        case VK_TAB: pad_tab(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0;
        }
        break;
    case WM_LOG: {
        char *t = (char *)lp;
        int len = GetWindowTextLengthA(g_log);
        if (len > 400000) SendMessageA(g_log, EM_SETSEL, 0, 100000), SendMessageA(g_log, EM_REPLACESEL, 0, (LPARAM)""), len = GetWindowTextLengthA(g_log);
        SendMessageA(g_log, EM_SETSEL, len, len);
        SendMessageA(g_log, EM_REPLACESEL, 0, (LPARAM)t);
        if (g_log_file) fputs(t, g_log_file), fflush(g_log_file); /* so far, should the PC itself stop */
        for (char *line = strtok(t, "\r\n"); line; line = strtok(NULL, "\r\n")) /* the last real line, for a failure */
            if (strlen(line) > 3 && line[0] != '>' && strncmp(line, "The build stopped", 17) && strncmp(line, "Cancelled", 9) &&
                strncmp(line, "It stopped", 10))
                snprintf(g_fail_line, sizeof g_fail_line, "%s", line);
        free(t);
        return 0;
    }
    case WM_STEP:
    case WM_MODSCAN: manager_scan_done((DWORD)wp); return 0;
    case WM_UPDATE: InvalidateRect(h, NULL, FALSE); return 0;
    case WM_DONE: /* lParam 1: Make 4x textures, which stays on the Ready page either way */
        InterlockedExchange(&g_busy, 0);
        if (g_log_file) fclose(g_log_file), g_log_file = NULL;
        if (lp) g_pack_failed = !wp && !g_cancel, g_details = g_pack_failed;
        else g_failed = !wp && !g_cancel;
        if (g_failed) g_details = 1;
        if (wp) FlashWindow(h, TRUE);
        place_log();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, RGB(0xC9, 0xBC, 0xBD));
        SetBkColor((HDC)wp, RGB(0x10, 0x0C, 0x0D));
        return (LRESULT)g_log_brush;
    case WM_CLOSE:
        if (g_busy && MessageBoxA(h, g_job ? "The 4x textures are being made (it picks up where it stopped next time). Close anyway?"
                                           : "A build is running. Close anyway?", RECOMP_NAME, MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
        cancel_build();
        break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    (void)prev, (void)cmdline;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    GetModuleFileNameA(NULL, g_root, MAX_PATH);
    *strrchr(g_root, '\\') = 0;
    SetCurrentDirectoryA(g_root);
    wchar_t real[MAX_PATH], as_read[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, real, MAX_PATH);
    *wcsrchr(real, '\\') = 0;
    MultiByteToWideChar(CP_ACP, 0, g_root, -1, as_read, MAX_PATH);
    g_odd_name = wcscmp(real, as_read) != 0; /* also a letter that became the nearest one: another folder's name */
    snprintf(g_ini, sizeof g_ini, "%s\\launcher.ini", g_root);
    snprintf(g_rini, sizeof g_rini, "%s\\build\\recomp.ini", g_root);
    if (!GetPrivateProfileIntA("recomp", "language", 0, g_rini)) { /* until chosen, Windows' display language */
        char v[4];
        snprintf(v, sizeof v, "%d", windows_language());
        CreateDirectoryA("build", NULL);
        WritePrivateProfileStringA("recomp", "language", v, g_rini);
    }
    GetPrivateProfileStringA("launcher", "game", "", g_source, MAX_PATH, g_ini);
    if (!g_source[0] && exists("game\\Forza.xbe")) GetFullPathNameA("game", MAX_PATH, g_source, NULL);
    check_source();
    { /* the first start of this version: what's new, if it came over an older one (launcher.ini there already) */
        char seen[32];
        GetPrivateProfileStringA("launcher", "seen_version", "", seen, sizeof seen, g_ini);
        if (strcmp(seen, RECOMP_VERSION)) {
            if (exists(g_ini) && (g_news = whats_new())) g_page = 2;
            WritePrivateProfileStringA("launcher", "seen_version", RECOMP_VERSION, g_ini);
        }
    }

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&g_dw);
    const wchar_t *ui = L"Segoe UI Variable Display", *ui_text = L"Segoe UI";
    g_f_head = font(ui, 46, DWRITE_FONT_WEIGHT_BOLD);
    g_f_sub = font(ui_text, 16, DWRITE_FONT_WEIGHT_NORMAL);
    g_f_body = font(ui_text, 15, DWRITE_FONT_WEIGHT_NORMAL);
    g_f_btn = font(ui_text, 15, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_f_btn_big = font(ui_text, 20, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_f_small = font(ui_text, 13, DWRITE_FONT_WEIGHT_NORMAL);
    g_f_line = font(ui_text, 13, DWRITE_FONT_WEIGHT_NORMAL); /* g_f_small kept to one line: a long path loses its middle */
    g_f_line->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING cut = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, '\\', 1};
    IDWriteInlineObject *dots = NULL;
    g_dw->CreateEllipsisTrimmingSign(g_f_line, &dots);
    g_f_line->SetTrimming(&cut, dots);
    g_f_label = font(ui_text, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_f_logo = font(ui_text, 17, DWRITE_FONT_WEIGHT_BLACK);
    g_f_logo2 = font(ui_text, 17, DWRITE_FONT_WEIGHT_LIGHT);
    g_f_pct = font(ui, 40, DWRITE_FONT_WEIGHT_BOLD);
    g_anim = GetTickCount64();

    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(wc.hInstance ? wc.hInstance : GetModuleHandle(NULL), MAKEINTRESOURCE(1)); /* redline.rc */
    wc.lpszClassName = "RedlineLauncher";
    RegisterClassA(&wc);
    g_dpi = (float)GetDpiForSystem();
    int ww = (int)(1180 * g_dpi / 96), wh = (int)(740 * g_dpi / 96);
    g_wnd = CreateWindowExA(WS_EX_ACCEPTFILES, "RedlineLauncher", RECOMP_NAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                            CW_USEDEFAULT, ww, wh, NULL, NULL, inst, NULL);
    g_dpi = (float)GetDpiForWindow(g_wnd);
    RECT a = work_area(g_wnd), r;
    GetWindowRect(g_wnd, &r);
    ww = min(r.right - r.left, a.right - a.left), wh = min(r.bottom - r.top, a.bottom - a.top);
    SetWindowPos(g_wnd, NULL, max(a.left, min(r.left, a.right - ww)), max(a.top, min(r.top, a.bottom - wh)), ww, wh,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    BOOL dark = TRUE; /* a dark title bar, coloured like the page (Windows 11 takes the caption colour) */
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    COLORREF cap = RGB(0x14, 0x0A, 0x0C);
    DwmSetWindowAttribute(g_wnd, 35 /* DWMWA_CAPTION_COLOR */, &cap, sizeof cap);
    g_log_brush = CreateSolidBrush(RGB(0x10, 0x0C, 0x0D));
    g_log = CreateWindowExA(0, "EDIT", "", WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, 0, 10, 10,
                            g_wnd, NULL, inst, NULL);
    SendMessageA(g_log, WM_SETFONT,
                 (WPARAM)CreateFontA(-(int)(13 * g_dpi / 96), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                     CLEARTYPE_QUALITY, 0, "Cascadia Mono"),
                 TRUE);
    SendMessageA(g_log, EM_SETLIMITTEXT, 0, 0);
    SetWindowTheme(g_log, L"DarkMode_Explorer", NULL); /* its scroll bar dark too */
    SetTimer(g_wnd, 1, 33, NULL);
    place_log();
    ShowWindow(g_wnd, show);
    update_start();
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}
