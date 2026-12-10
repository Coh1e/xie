#include "ui/window.h"

#include <string.h>
#include <wchar.h>

typedef BOOL(WINAPI *PfnSetDpiAwarenessContext)(HANDLE);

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

/* Read the next command-line token as UTF-8. The shot options carry text as
 * UTF-8 so a non-ASCII --text/--type/--compose survives. */
static void take_value(PWSTR *pp, char *dst, size_t cap)
{
    PWSTR p = *pp;
    while (*p == L' ' || *p == L'\t') p++;
    PWSTR start = p;
    while (*p && *p != L' ' && *p != L'\t') p++;

    int n = WideCharToMultiByte(CP_UTF8, 0, start, (int)(p - start), dst, (int)cap - 1, NULL, NULL);
    dst[n > 0 ? n : 0] = 0;
    *pp = p;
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

    if (cmdline && wcsstr(cmdline, L"--ime-soak") != NULL) {
        double seconds = 600.0;
        PWSTR p = wcsstr(cmdline, L"--ime-soak") + 10;
        double value = 0.0;
        if (swscanf(p, L" %lf", &value) == 1 && value > 0.0) seconds = value;
        return xie_ime_soak(seconds);
    }

    if (cmdline && wcsstr(cmdline, L"--startup-probe") != NULL) {
        return xie_startup_probe();
    }

    if (cmdline && wcsstr(cmdline, L"--shot") != NULL) {
        PWSTR p = wcsstr(cmdline, L"--shot") + 6;
        while (*p == L' ' || *p == L'\t') p++;

        WCHAR wpath[512];
        UINT32 k = 0;
        while (p[k] && p[k] != L' ' && p[k] != L'\t' && k + 1 < 512) {
            wpath[k] = p[k];
            k++;
        }
        wpath[k] = 0;
        if (k == 0) wcscpy(wpath, L"shot.png");

        char path[512];
        if (WideCharToMultiByte(CP_UTF8, 0, wpath, -1, path, sizeof(path), NULL, NULL) <= 0) {
            lstrcpyA(path, "shot.png");
        }

        /* Optional state: --file <path> --text <utf8> --type <utf8>
         *                 --compose <utf8> --select <a>,<b> --scroll <dips>
         *                 --preview --quick <utf8>
         * --file wins over --text: a document wins over literal text. */
        static char text[2048];
        static char typed[512];
        static char compose[256];
        static char quick[256];
        static char file[512];
        static char vault[512];
        static xie_shot_ops ops;
        ops.sel_a = -1;
        ops.sel_b = -1;
        ops.scroll = -1.0f;
        ops.preview = 0;
        ops.file = NULL;
        ops.text = NULL;
        ops.type = NULL;
        ops.compose = NULL;
        ops.vault = NULL;
        ops.quick = NULL;

        while (*p) {
            while (*p == L' ' || *p == L'\t') p++;
            if (!*p) break;

            if (wcsncmp(p, L"--file", 6) == 0) {
                p += 6;
                take_value(&p, file, sizeof(file));
                ops.file = file;
            } else if (wcsncmp(p, L"--vault", 7) == 0) {
                p += 7;
                take_value(&p, vault, sizeof(vault));
                ops.vault = vault;
            } else if (wcsncmp(p, L"--text", 6) == 0) {
                p += 6;
                take_value(&p, text, sizeof(text));
                ops.text = text;
            } else if (wcsncmp(p, L"--type", 6) == 0) {
                p += 6;
                take_value(&p, typed, sizeof(typed));
                ops.type = typed;
            } else if (wcsncmp(p, L"--compose", 9) == 0) {
                p += 9;
                take_value(&p, compose, sizeof(compose));
                ops.compose = compose;
            } else if (wcsncmp(p, L"--select", 8) == 0) {
                long a = -1, b = -1;
                if (swscanf(p + 8, L" %ld,%ld", &a, &b) == 2) {
                    ops.sel_a = a;
                    ops.sel_b = b;
                }
                while (*p && *p != L' ') p++;
            } else if (wcsncmp(p, L"--scroll", 8) == 0) {
                float s = -1.0f;
                if (swscanf(p + 8, L" %f", &s) == 1) ops.scroll = s;
                while (*p && *p != L' ') p++;
            } else if (wcsncmp(p, L"--preview", 9) == 0) {
                ops.preview = 1;
                p += 9;
            } else if (wcsncmp(p, L"--quick", 7) == 0) {
                p += 7;
                take_value(&p, quick, sizeof(quick));
                ops.quick = quick;
            } else {
                while (*p && *p != L' ') p++;
            }
        }

        return xie_shot(path, &ops);
    }

    enable_per_monitor_v2();
    return xie_window_run(inst, show);
}
