/* A problem report: GitHub's new-issue page in the player's browser, filled in, with their name, their PC's name and
 * their folders taken out. Nothing is sent: the page is theirs to submit or not. The game's (main.c: a crash, Recomp
 * Settings > REPORT A PROBLEM) and the launcher's (a build that stopped), so C and C++. */
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "version.h"

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

/* The longest address: 4,000 characters are known to reach the browser. A player not signed in gets GitHub's sign-in
 * page first, whose own address holds this one encoded again: 6,867 characters of that work, 6,987 do not. */
#define REPORT_ADDRESS 4000
#define REPORT_SIGNIN 6500
#define REPORT_LOG 16384 /* bytes of a log to pick the end from */
#define REPORT_WIDE (3 * REPORT_LOG)

/* s, whose letters are UTF-8 (ours, zig's) or in Windows' code page (paths, Python's messages), even in one line */
static int report_widen(const char *s, wchar_t *w, int cap) {
    int n = 0, len, k;
    for (; *s && n < cap - 2; s += len, n += k) {
        for (len = 1; *s & 0x80 && (s[len] & 0xC0) == 0x80; len++) {}
        k = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len, w + n, cap - 1 - n);
        if (!k) len = IsDBCSLeadByte((BYTE)*s) && s[1] ? 2 : 1, k = MultiByteToWideChar(CP_ACP, 0, s, len, w + n, cap - 1 - n);
    }
    w[n] = 0;
    return n;
}

/* where `what` ends if s begins with it: in any case, its \ also as \\ (Python's messages) or / */
static const wchar_t *report_match(const wchar_t *s, const wchar_t *what) {
    while (*what) {
        if (*what == '\\') {
            if (*s != '\\' && *s != '/') return NULL;
            while (*s == '\\' || *s == '/') s++;
            while (*what == '\\') what++;
        } else if (CharLowerW((LPWSTR)(UINT_PTR)*s++) != CharLowerW((LPWSTR)(UINT_PTR)*what++)) return NULL;
    }
    return s;
}

/* s with every `what` as `as`; not inside a longer word, where what is left of the word would give a short name away */
static void report_hide(wchar_t *s, const wchar_t *what, const wchar_t *as) {
    static wchar_t out[REPORT_WIDE];
    size_t n = 0, len = wcslen(as);
    if (wcslen(what) < 3) return; /* nothing worth hiding, and a short one would hit ordinary words */
    for (const wchar_t *p = s; *p && n + len + 1 < REPORT_WIDE;) {
        const wchar_t *end = p > s && IsCharAlphaNumericW(p[-1]) ? NULL : report_match(p, what);
        if (end && !IsCharAlphaNumericW(*end)) wcscpy(out + n, as), n += len, p = end;
        else out[n++] = *p++;
    }
    out[n] = 0;
    wcscpy(s, out);
}

/* in, as UTF-8 and without what is the player's own. folders: {path, what the report calls it, ..., NULL} */
static void report_clean(const char *in, char *out, int cap, const char *const *folders) {
    static wchar_t s[REPORT_WIDE];
    wchar_t what[MAX_PATH], as[16], name[2][MAX_PATH];
    report_widen(in, s, REPORT_WIDE);
    for (size_t len = MAX_PATH; --len > 2;) /* the longest first: a shorter one may hold it, or be how its name begins */
        for (const char *const *f = folders; *f; f += 2)
            if (strlen(*f) == len) {
                report_widen(f[1], as, 16), report_widen(*f, what, MAX_PATH), report_hide(s, what, as);
                /* and as Windows reads it: in some code pages a name's letters pass for other ones in UTF-8 */
                if (MultiByteToWideChar(CP_ACP, 0, *f, -1, what, MAX_PATH)) report_hide(s, what, as);
            }
    /* folders first (one may be in the profile), then what is left of the names */
    DWORD got = GetEnvironmentVariableW(L"USERPROFILE", what, MAX_PATH);
    if (got && got < MAX_PATH) report_hide(s, what, L"<home>");
    for (int k = 0; k < 2; k++) {
        got = GetEnvironmentVariableW(k ? L"COMPUTERNAME" : L"USERNAME", name[k], MAX_PATH);
        if (!got || got >= MAX_PATH) name[k][0] = 0;
    }
    int pc_first = wcslen(name[1]) > wcslen(name[0]); /* the longer first: either may be a part of the other */
    for (int k = 0; k < 2; k++) report_hide(s, name[k ^ pc_first], k ^ pc_first ? L"<pc>" : L"<user>");
    /* anyone's folder in \Users\ too: TEMP often has the name cut short, C:\Users\SOMEON~1 */
    for (wchar_t *p = s; *p; p++) {
        wchar_t *at = (wchar_t *)report_match(p, L"\\Users\\");
        if (!at) continue;
        size_t len = wcscspn(at, L"\\/\"<>|:*?\r\n"); /* a name may have a ' */
        if (at[len] != '\\' && at[len] != '/') len = wcscspn(at, L" ,;)\"'<>|:*?\r\n");
        if (!len) continue;
        if (wcslen(s) + 7 > REPORT_WIDE) at[0] = 0;
        else memmove(at + 6, at + len, (wcslen(at + len) + 1) * sizeof *at), memcpy(at, L"<user>", 6 * sizeof *at);
    }
    if (!WideCharToMultiByte(CP_UTF8, 0, s, -1, out, cap, NULL, NULL)) out[0] = 0; /* no room: nothing, not a part */
}

/* the last lines of a log, whole ones only (half a path would hide half a name from report_clean), without those that
 * come by the hundred and say little; only: just the lines beginning with one of these (NULL-ended), or NULL */
static void report_log(const char *path, const char *const *only, char *out, size_t cap) {
    static const char *const noise[] = {"[bink] copy", "[render] target", "[wheel] force +", "[wheel] force -",
                                        "The build stopped;", "It stopped;", NULL};
    char line[1024];
    size_t n = 0, len;
    FILE *f = fopen(path, "rb");
    out[0] = 0;
    if (!f) return;
    for (int start = 1, keep = 0; fgets(line, sizeof line, f); start = len && line[len - 1] == '\n') {
        len = strlen(line);
        if (start) {
            keep = !only;
            for (int i = 0; only && only[i]; i++) keep |= !strncmp(line, only[i], strlen(only[i]));
            for (int i = 0; noise[i]; i++) keep &= strncmp(line, noise[i], strlen(noise[i])) != 0;
        }
        while (keep && n && n + len >= cap) { /* the older half goes */
            const char *from = strchr(out + n / 2, '\n');
            n = from ? strlen(from + 1) : 0;
            memmove(out, from ? from + 1 : "", n + 1);
            if (!n && !start) keep = 0; /* this line's beginning went too */
        }
        if (keep && n + len < cap) memcpy(out + n, line, len + 1), n += len;
    }
    fclose(f);
}

/* the version, Windows and the PC, as lines of a report */
static void report_pc(char *out, size_t cap) {
    RTL_OSVERSIONINFOW os = {sizeof os};
    LONG(WINAPI * rtl_version)(RTL_OSVERSIONINFOW *) =
        (LONG(WINAPI *)(RTL_OSVERSIONINFOW *))GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (rtl_version) rtl_version(&os);
    MEMORYSTATUSEX mem = {sizeof mem};
    GlobalMemoryStatusEx(&mem);
    char cards[300] = "";
    DISPLAY_DEVICEA d;
    for (DWORD i = 0; d.cb = sizeof d, EnumDisplayDevicesA(NULL, i, &d, 0); i++) /* one per output, so each card once */
        if (!strstr(cards, d.DeviceString) && strlen(cards) + strlen(d.DeviceString) + 3 < sizeof cards)
            strcat(strcat(cards, *cards ? ", " : ""), d.DeviceString);
    snprintf(out, cap, "**Version:** " RECOMP_NAME " " RECOMP_VERSION "\n**Windows:** %lu.%lu.%lu\n**PC:** %s; %.1f GB of memory, %.1f free\n",
             os.dwMajorVersion, os.dwMinorVersion, os.dwBuildNumber, *cards ? cards : "graphics card unknown",
             mem.ullTotalPhys / 1073741824.0, mem.ullAvailPhys / 1073741824.0);
}

/* s percent-encoded at u */
static char *report_put(char *u, const char *end, const char *s) {
    for (; *s && u < end - 4; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 128 && (isalnum(c) || strchr("-_.~", c))) *u++ = (char)c;
        else if (c == ' ') *u++ = '+';
        else if (c > 31 || c == '\n') *u++ = '%', *u++ = "0123456789ABCDEF"[c >> 4], *u++ = "0123456789ABCDEF"[c & 15];
    }
    *u = 0;
    return u;
}

/* opens the page. body is Markdown and ends with the log's heading if there is one; as many of the log's last lines
 * follow as fit. CRASHREPORT_FILE=<path> writes the address there instead (tests). */
static void report_open(const char *title, const char *body, const char *log, const char *const *folders) {
    static char s[REPORT_WIDE], url[REPORT_WIDE];
    const char *end = url + sizeof url;
    char *u = url + sprintf(url, "https://github.com/DivxPlays/redline-recompiled/issues/new?labels=bug&title=");
    report_clean(title, s, sizeof s, folders);
    if (strlen(s) > 90) {
        int n = 87;
        while ((s[n] & 0xC0) == 0x80) n--; /* not inside a letter */
        strcpy(s + n, "...");
    }
    u = report_put(u, end, s);
    u += sprintf(u, "&body=");
    report_clean(body, s, sizeof s, folders);
    u = report_put(u, end, s);
    report_clean(log, s, sizeof s, folders);
    for (const char *from = s; *from;) {
        size_t signin = 0;
        report_put(report_put(report_put(u, end, "```\n"), end, from), end, "\n```\n");
        for (const char *c = url; *c; c++) signin += isalnum((unsigned char)*c) || strchr("-_.~", *c) ? 1 : 3;
        if (strlen(url) <= REPORT_ADDRESS && signin <= REPORT_SIGNIN) break;
        *u = 0;
        const char *next = strchr(from, '\n');
        if (next && next[1]) from = next + 1;
        else /* one line longer than there is room for: its end */
            for (int k = 0; *from && (k++ < 100 || (*from & 0xC0) == 0x80); from++) {}
    }
    const char *file = getenv("CRASHREPORT_FILE");
    FILE *f = file ? fopen(file, "w") : NULL;
    if (f) fputs(url, f), fclose(f);
    if (!file) ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
}
