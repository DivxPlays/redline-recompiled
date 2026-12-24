/* shbench DIR [flags-hex]: compile every *.hlsl in DIR (vs_5_0 for .vs., else ps_5_0) with d3dcompiler_47's
 * D3DCompile, as the runtime does; per-file and total times to shbench.txt (Proton swallows the console) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef HRESULT(WINAPI *Compile)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *,
                                 UINT, UINT, void **, void **);
int main(int argc, char **argv) {
    FILE *out = fopen("shbench.txt", "w");
    HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
    Compile c = m ? (Compile)GetProcAddress(m, "D3DCompile") : NULL;
    if (!c) return fprintf(out, "no D3DCompile\n"), 1;
    char path[MAX_PATH];
    GetModuleFileNameA(m, path, MAX_PATH);
    UINT flags = argc > 2 ? strtoul(argv[2], NULL, 16) : (1 << 14 | 0) /* placeholder */;
    if (argc <= 2) flags = 0; /* D3DCOMPILE_OPTIMIZATION_LEVEL1 is 0 */
    fprintf(out, "compiler %s, flags %X\n", path, flags);
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s/*.hlsl", argv[1]);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    double tot = 0, worst = 0, vs = 0, ps = 0;
    int n = 0, fails = 0, nvs = 0;
    for (BOOL ok = h != INVALID_HANDLE_VALUE; ok; ok = FindNextFileA(h, &fd)) {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s/%s", argv[1], fd.cFileName);
        FILE *s = fopen(p, "rb");
        if (!s) continue;
        fseek(s, 0, SEEK_END);
        long len = ftell(s);
        fseek(s, 0, SEEK_SET);
        char *src = malloc(len + 1);
        fread(src, 1, len, s), fclose(s), src[len] = 0;
        int isvs = strstr(fd.cFileName, ".vs.") != NULL;
        void *code = NULL, *err = NULL;
        QueryPerformanceCounter(&a);
        HRESULT hr = c(src, len, NULL, NULL, NULL, "main", isvs ? "vs_5_0" : "ps_5_0", flags, 0, &code, &err);
        QueryPerformanceCounter(&b);
        double ms = (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
        tot += ms, n++, worst = ms > worst ? ms : worst;
        if (isvs) vs += ms, nvs++; else ps += ms;
        if (FAILED(hr)) fails++;
        fprintf(out, "%s %.1f%s\n", fd.cFileName, ms, FAILED(hr) ? " FAILED" : "");
        free(src);
    }
    fprintf(out, "TOTAL %d shaders %.0f ms, avg %.1f, worst %.1f; %d vs avg %.1f, %d ps avg %.1f; %d failed\n", n, tot,
            n ? tot / n : 0, worst, nvs, nvs ? vs / nvs : 0, n - nvs, n - nvs ? ps / (n - nvs) : 0, fails);
    fclose(out);
    return 0;
}
