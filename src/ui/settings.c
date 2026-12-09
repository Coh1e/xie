#include "settings.h"

#include "compat.h"
#include "sysfile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define XIE_SETTINGS_COLLAPSED_MAX 10000

static wchar_t *settings_copy(const wchar_t *s)
{
    size_t n = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!p) return NULL;
    memcpy(p, s, (n + 1) * sizeof(wchar_t));
    return p;
}

void xie_settings_init(xie_settings *settings)
{
    if (!settings) return;
    memset(settings, 0, sizeof(*settings));
}

void xie_settings_free(xie_settings *settings)
{
    if (!settings) return;
    free(settings->root);
    for (size_t i = 0; i < settings->ncollapsed; i++) free(settings->collapsed[i]);
    free(settings->collapsed);
    memset(settings, 0, sizeof(*settings));
}

int xie_settings_set_root(xie_settings *settings, const wchar_t *root)
{
    if (!settings) return -1;
    wchar_t *copy = root ? settings_copy(root) : NULL;
    if (root && !copy) return -1;
    free(settings->root);
    settings->root = copy;
    return 0;
}

int xie_settings_add_collapsed(xie_settings *settings, const wchar_t *rel)
{
    if (!settings || !rel || !*rel) return -1;
    for (size_t i = 0; i < settings->ncollapsed; i++) {
        if (_wcsicmp(settings->collapsed[i], rel) == 0) return 0;
    }
    if (settings->ncollapsed == settings->collapsed_cap) {
        size_t next = settings->collapsed_cap ? settings->collapsed_cap * 2 : 16;
        wchar_t **items = (wchar_t **)realloc(settings->collapsed, next * sizeof(*items));
        if (!items) return -1;
        settings->collapsed = items;
        settings->collapsed_cap = next;
    }
    wchar_t *copy = settings_copy(rel);
    if (!copy) return -1;
    settings->collapsed[settings->ncollapsed++] = copy;
    return 0;
}

void xie_settings_clear_collapsed(xie_settings *settings)
{
    if (!settings) return;
    for (size_t i = 0; i < settings->ncollapsed; i++) free(settings->collapsed[i]);
    free(settings->collapsed);
    settings->collapsed = NULL;
    settings->ncollapsed = 0;
    settings->collapsed_cap = 0;
}

int xie_settings_load(xie_settings *settings, const wchar_t *path)
{
    if (!settings || !path) return -1;

    xie_settings_free(settings);
    xie_settings_init(settings);

    wchar_t buf[XIE_PATH_MAX];
    DWORD n = GetPrivateProfileStringW(L"vault", L"root", L"", buf, XIE_PATH_MAX, path);
    if (n == XIE_PATH_MAX - 1) return -1; /* the value did not fit: refuse it */
    if (n > 0 && buf[0]) {
        if (xie_settings_set_root(settings, buf) != 0) return -1;
    }

    int count = GetPrivateProfileIntW(L"tree", L"collapsed_count", 0, path);
    if (count < 0) count = 0;
    if (count > XIE_SETTINGS_COLLAPSED_MAX) count = XIE_SETTINGS_COLLAPSED_MAX;

    for (int i = 0; i < count; i++) {
        wchar_t key[64];
        _snwprintf(key, 64, L"collapsed%d", i);
        key[63] = 0;
        buf[0] = 0;
        n = GetPrivateProfileStringW(L"tree", key, L"", buf, XIE_PATH_MAX, path);
        if (n == XIE_PATH_MAX - 1) return -1;
        if (n > 0 && buf[0]) {
            if (xie_settings_add_collapsed(settings, buf) != 0) return -1;
        }
    }
    return 0;
}

/* Create the one parent directory the settings file needs. The profile
 * directory itself exists; %APPDATA%\xie may not. */
static void ensure_parent(const wchar_t *path)
{
    wchar_t dir[XIE_PATH_MAX];
    wcsncpy(dir, path, XIE_PATH_MAX - 1);
    dir[XIE_PATH_MAX - 1] = 0;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash) return;
    *slash = 0;
    if (dir[0]) CreateDirectoryW(dir, NULL);
}

/* The profile API writes ANSI when it has to create the file, which silently
 * destroys non-ASCII paths on an English-locale machine (CI caught exactly
 * that). Create a UTF-16LE BOM first; the API then writes and reads Unicode.
 * An existing ANSI file is left alone: its values are already readable, and
 * silently rewriting it is worse than the missing characters. */
static int ensure_unicode_file(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;

    LARGE_INTEGER size;
    int ok = GetFileSizeEx(h, &size) != 0;
    if (ok && size.QuadPart == 0) {
        static const BYTE bom[2] = {0xFF, 0xFE}; /* UTF-16LE */
        DWORD put = 0;
        ok = WriteFile(h, bom, 2, &put, NULL) && put == 2;
    }
    CloseHandle(h);
    return ok ? 0 : -1;
}

int xie_settings_save(const xie_settings *settings, const wchar_t *path)
{
    if (!settings || !path) return -1;
    ensure_parent(path);
    if (ensure_unicode_file(path) != 0) return -1;

    if (!WritePrivateProfileStringW(L"vault", L"root", settings->root ? settings->root : L"",
                                    path)) {
        return -1;
    }

    wchar_t count[32];
    _snwprintf(count, 32, L"%zu", settings->ncollapsed);
    count[31] = 0;
    if (!WritePrivateProfileStringW(L"tree", L"collapsed_count", count, path)) return -1;

    for (size_t i = 0; i < settings->ncollapsed; i++) {
        wchar_t key[64];
        _snwprintf(key, 64, L"collapsed%zu", i);
        key[63] = 0;
        if (!WritePrivateProfileStringW(L"tree", key, settings->collapsed[i], path)) return -1;
    }
    return 0;
}

int xie_settings_default_path(wchar_t *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    /* %APPDATA% is set for every interactive logon. SHGetFolderPath would need
     * shlobj.h, whose mingw COM declarations only compile in a special include
     * order (ADR-0001); the environment variable needs no header at all. */
    WCHAR appdata[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return -1;
    int written = _snwprintf(out, cap, L"%ls\\xie\\settings.ini", appdata);
    return (written > 0 && (size_t)written < cap) ? 0 : -1;
}
