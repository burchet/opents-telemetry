#include <winsock2.h>
#include <windows.h>

#include <cstdlib>

#include "telemetry.h"

// Forwards every version.dll call to Windows.
#define EXPORTS(X) \
    X(GetFileVersionInfoA) \
    X(GetFileVersionInfoByHandle) \
    X(GetFileVersionInfoExA) \
    X(GetFileVersionInfoExW) \
    X(GetFileVersionInfoSizeA) \
    X(GetFileVersionInfoSizeExA) \
    X(GetFileVersionInfoSizeExW) \
    X(GetFileVersionInfoSizeW) \
    X(GetFileVersionInfoW) \
    X(VerFindFileA) \
    X(VerFindFileW) \
    X(VerInstallFileA) \
    X(VerInstallFileW) \
    X(VerLanguageNameA) \
    X(VerLanguageNameW) \
    X(VerQueryValueA) \
    X(VerQueryValueW)

#define STUB(name)                                  \
    extern "C" { FARPROC real_##name; }             \
    asm(".globl proxy_" #name "\n"                  \
        "proxy_" #name ":\n"                        \
        "    jmp *real_" #name "(%rip)\n");
EXPORTS(STUB)

namespace {

bool load_real_dll() {
    wchar_t path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, MAX_PATH - 16);
    if (!length) return false;
    lstrcpyW(path + length, L"\\version.dll");
    HMODULE real = LoadLibraryW(path);
    if (!real) return false;
#define RESOLVE(name) real_##name = GetProcAddress(real, #name);
    EXPORTS(RESOLVE)
    return true;
}

DWORD WINAPI run_server(void *) {
    char text[16] = "";
    GetEnvironmentVariableA("OPENTS_TELEMETRY_PORT", text, sizeof text);
    int port = atoi(text);
    serve_http(port > 0 && port < 65536 ? port : 8765);
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, void *) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);
    if (!load_real_dll()) return FALSE;
    Telemetry::install_hook();
    if (HANDLE thread = CreateThread(nullptr, 0, run_server, nullptr, 0, nullptr)) CloseHandle(thread);
    return TRUE;
}
