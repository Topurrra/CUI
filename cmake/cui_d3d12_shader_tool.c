/* Native build helper. Write DXBC to the build tree only. */
#include <windows.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include "../src/render/cui_d3d12_shader.h"

static void emit(FILE *out, const char *name, ID3DBlob *blob) {
    const unsigned char *bytes = blob->lpVtbl->GetBufferPointer(blob);
    size_t size = blob->lpVtbl->GetBufferSize(blob);
    fprintf(out, "static const unsigned char %s[] = {", name);
    for (size_t i = 0; i < size; ++i)
        fprintf(out, "%s0x%02x,", i % 16 ? "" : "\n    ", (unsigned)bytes[i]);
    fputs("\n};\n", out);
}

int main(void) {
    HMODULE lib = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    pD3DCompile compile = lib ? (pD3DCompile)(void *)GetProcAddress(lib, "D3DCompile") : NULL;
    ID3DBlob *vs = NULL, *ps = NULL;
    if (compile) {
        vs = cui__d3d12_compile(compile, "vs_main", "vs_5_0");
        ps = cui__d3d12_compile(compile, "ps_main", "ps_5_0");
    }
    FILE *out = (!compile || (vs && ps)) ? fopen("cui_d3d12_dxbc.h", "wb") : NULL;
    int ok = 0;
    if (out) {
        if (compile) {
            fputs("#define CUI__HAVE_DXBC 1\n", out);
            emit(out, "cui__vs", vs);
            emit(out, "cui__ps", ps);
        } else {
            fprintf(stderr, "cui: no build host compiler, using runtime shaders\n");
            fputs("/* Runtime compilation */\n", out);
        }
        ok = !ferror(out);
        if (fclose(out)) ok = 0;
    }
    if (vs) vs->lpVtbl->Release(vs);
    if (ps) ps->lpVtbl->Release(ps);
    if (lib) FreeLibrary(lib);
    if (!ok) remove("cui_d3d12_dxbc.h");
    return ok ? 0 : 1;
}
