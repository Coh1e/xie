#include "ui/window.h"

#include <string.h>
#include <wchar.h>

typedef BOOL (WINAPI *PfnSetDpiAwarenessContext)(HANDLE);

static void enable_per_monitor_v2(void)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    FARPROC proc = GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (!proc) return;

    PfnSetDpiAwarenessContext set_ctx;
    memcpy(&set_ctx, &proc, sizeof(set_ctx));
    set_ctx((HANDLE)(LONG_PTR)-4); /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev;

    if (cmdline && wcsstr(cmdline, L"--smoke") != NULL) {
        return xie_smoke();
    }

    if (cmdline && wcsstr(cmdline, L"--bench") != NULL) {
        return xie_bench();
    }

    if (cmdline && wcsstr(cmdline, L"--shot") != NULL) {
        PWSTR p = wcsstr(cmdline, L"--shot") + 6;
        while (*p == L' ' || *p == L'\t') p++;
        char path[512];
        if (*p == 0) {
            lstrcpyA(path, "shot.png");
        } else if (WideCharToMultiByte(CP_UTF8, 0, p, -1, path, sizeof(path), NULL, NULL) <= 0) {
            lstrcpyA(path, "shot.png");
        }
        return xie_shot(path);
    }

    enable_per_monitor_v2();
    return xie_window_run(inst, show);
}
