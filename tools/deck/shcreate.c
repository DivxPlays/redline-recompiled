/* shcreate DIR: compile every *.hlsl in DIR with D3DCompile, as the runtime does, then hand it to the D3D11 device
 * (DXVK under Proton) with CreateVertexShader / CreatePixelShader; each file is named in shcreate.txt (flushed)
 * before its create, so the one that kills the process is the last line */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef HRESULT(WINAPI *Compile)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *,
                                 UINT, UINT, ID3DBlob **, ID3DBlob **);
int main(int argc, char **argv) {
    FILE *out = fopen("shcreate.txt", "w");
    Compile c = (Compile)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    ID3D11Device *dev = NULL;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, NULL);
    if (!dev) return fprintf(out, "no device %08lX\n", hr), 1;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s/*.hlsl", argv[1]);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    int n = 0, bad = 0;
    for (BOOL ok = h != INVALID_HANDLE_VALUE; ok; ok = FindNextFileA(h, &fd)) {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s/%s", argv[1], fd.cFileName);
        FILE *s = fopen(p, "rb");
        fseek(s, 0, SEEK_END);
        long len = ftell(s);
        fseek(s, 0, SEEK_SET);
        char *src = malloc(len + 1);
        fread(src, 1, len, s), fclose(s), src[len] = 0;
        int vs = strstr(fd.cFileName, ".vs.") != NULL;
        ID3DBlob *code = NULL, *err = NULL;
        hr = c(src, len, NULL, NULL, NULL, "main", vs ? "vs_5_0" : "ps_5_0", 0, 0, &code, &err);
        fprintf(out, "%s compile %08lX", fd.cFileName, hr), fflush(out);
        if (code) {
            void *sh = NULL;
            HRESULT h2 = vs ? ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, (ID3D11VertexShader **)&sh)
                            : ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, (ID3D11PixelShader **)&sh);
            fprintf(out, " create %08lX\n", h2), fflush(out);
            Sleep(400); /* DXVK translates on its own threads: give it time to die here */
            if (FAILED(h2)) bad++;
        } else fprintf(out, " (no code)\n"), bad++;
        n++, free(src);
    }
    fprintf(out, "DONE %d shaders, %d bad\n", n, bad);
    return 0;
}
