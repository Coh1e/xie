#include "settings.h"

#include "compat.h"
#include "sysfile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define XIE_SETTINGS_COLLAPSED_MAX 10000

/* A saved rect bigger than this is a corrupt file, not a window: clamping it
 * would produce a window larger than any monitor. */
#define XIE_SETTINGS_WINDOW_MAX 20000

/* Longest signed value the [window] keys may hold (INT_MIN/INT_MAX plus \0). */
#define XIE_SETTINGS_NUMBER_MAX 32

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
    for (size_t i = 0; i < settings->nrecent; i++) free(settings->recent[i]);
    free(settings->recent);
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

void xie_settings_clear_recent(xie_settings *settings)
{
    if (!settings) return;
    for (size_t i = 0; i < settings->nrecent; i++) free(settings->recent[i]);
    free(settings->recent);
    settings->recent = NULL;
    settings->nrecent = 0;
    settings->recent_cap = 0;
}

int xie_settings_add_recent(xie_settings *settings, const wchar_t *path)
{
    if (!settings || !path || !*path) return -1;

    for (size_t i = 0; i < settings->nrecent; i++) {
        if (_wcsicmp(settings->recent[i], path) == 0) {
            /* Already remembered: move it to the front, keeping the spelling it
             * was first stored with so the menu does not flip case on reopen. */
            wchar_t *entry = settings->recent[i];
            memmove(settings->recent + 1, settings->recent, i * sizeof(*settings->recent));
            settings->recent[0] = entry;
            return 0;
        }
    }

    if (settings->nrecent == XIE_SETTINGS_RECENT_MAX) {
        free(settings->recent[settings->nrecent - 1]);
        settings->nrecent--;
    }
    if (settings->recent_cap < XIE_SETTINGS_RECENT_MAX) {
        wchar_t **items =
            (wchar_t **)realloc(settings->recent, XIE_SETTINGS_RECENT_MAX * sizeof(*items));
        if (!items) return -1;
        settings->recent = items;
        settings->recent_cap = XIE_SETTINGS_RECENT_MAX;
    }

    wchar_t *copy = settings_copy(path);
    if (!copy) return -1;
    memmove(settings->recent + 1, settings->recent, settings->nrecent * sizeof(*settings->recent));
    settings->recent[0] = copy;
    settings->nrecent++;
    return 0;
}

int xie_settings_set_window(xie_settings *settings, int left, int top, int width, int height,
                            int maximized)
{
    if (!settings) return -1;
    settings->win_left = left;
    settings->win_top = top;
    settings->win_width = width;
    settings->win_height = height;
    settings->win_maximized = maximized ? 1 : 0;
    return 0;
}

/* Read one signed integer from `section`/`key`. The profile-int API cannot be
 * used: it is unsigned, and a save rect may have a negative left/top on a
 * second monitor. Returns 1 when the value is present and entirely numeric. */
static int read_number(const wchar_t *section, const wchar_t *key, const wchar_t *path, long *out)
{
    wchar_t buf[XIE_SETTINGS_NUMBER_MAX];
    DWORD n = GetPrivateProfileStringW(section, key, L"", buf, XIE_SETTINGS_NUMBER_MAX, path);
    if (n == 0 || n >= XIE_SETTINGS_NUMBER_MAX - 1) return 0;

    wchar_t *end = NULL;
    long v = wcstol(buf, &end, 10);
    if (end == buf) return 0;
    while (*end == L' ' || *end == L'\t') end++;
    if (*end != 0) return 0;
    *out = v;
    return 1;
}

static int write_number(const wchar_t *section, const wchar_t *key, long value, const wchar_t *path)
{
    wchar_t buf[XIE_SETTINGS_NUMBER_MAX];
    _snwprintf(buf, XIE_SETTINGS_NUMBER_MAX, L"%ld", value);
    buf[XIE_SETTINGS_NUMBER_MAX - 1] = 0;
    return WritePrivateProfileStringW(section, key, buf, path) ? 0 : -1;
}

/* Write one numbered key (`prefix%d`). The collapse set and the recent list
 * share this so their key format cannot drift. A NULL value deletes the key. */
static int write_indexed_key(const wchar_t *section, const wchar_t *prefix, size_t index,
                             const wchar_t *value, const wchar_t *path)
{
    wchar_t key[64];
    _snwprintf(key, 64, L"%ls%zu", prefix, index);
    key[63] = 0;
    return WritePrivateProfileStringW(section, key, value, path) ? 0 : -1;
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

    /* [window] — all four numbers or nothing: a half-written rect is not
     * something to guess at, and a zero width keeps the default window size. */
    long left = 0, top = 0, width = 0, height = 0;
    if (read_number(L"window", L"left", path, &left) &&
        read_number(L"window", L"top", path, &top) &&
        read_number(L"window", L"width", path, &width) &&
        read_number(L"window", L"height", path, &height) && width > 0 && height > 0 &&
        width <= XIE_SETTINGS_WINDOW_MAX && height <= XIE_SETTINGS_WINDOW_MAX &&
        left >= -XIE_SETTINGS_WINDOW_MAX && left <= XIE_SETTINGS_WINDOW_MAX &&
        top >= -XIE_SETTINGS_WINDOW_MAX && top <= XIE_SETTINGS_WINDOW_MAX) {
        settings->win_left = (int)left;
        settings->win_top = (int)top;
        settings->win_width = (int)width;
        settings->win_height = (int)height;
        settings->win_maximized = GetPrivateProfileIntW(L"window", L"maximized", 0, path) != 0;
    }

    /* [recent] — a broken entry is skipped, not a reason to lose the list (or
     * the vault root); the count is what bounds the section. */
    int recent = GetPrivateProfileIntW(L"recent", L"count", 0, path);
    if (recent < 0) recent = 0;
    if (recent > XIE_SETTINGS_RECENT_MAX) recent = XIE_SETTINGS_RECENT_MAX;
    /* Oldest first: add_recent inserts at the front, so walking backwards is
     * what makes file0 (the newest) end up at the front of the loaded list. */
    for (int i = recent - 1; i >= 0; i--) {
        wchar_t key[32];
        _snwprintf(key, 32, L"file%d", i);
        key[31] = 0;
        buf[0] = 0;
        n = GetPrivateProfileStringW(L"recent", key, L"", buf, XIE_PATH_MAX, path);
        if (n == 0 || n >= XIE_PATH_MAX - 1) continue;
        if (buf[0] && xie_settings_add_recent(settings, buf) != 0) return -1;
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
        if (write_indexed_key(L"tree", L"collapsed", i, settings->collapsed[i], path) != 0)
            return -1;
    }

    /* [window] only once the window has actually been placed. Reading a zero
     * width back as "no geometry" is what keeps a fresh profile on the
     * default window size. */
    if (settings->win_width > 0 && settings->win_height > 0) {
        if (write_number(L"window", L"left", settings->win_left, path) != 0 ||
            write_number(L"window", L"top", settings->win_top, path) != 0 ||
            write_number(L"window", L"width", settings->win_width, path) != 0 ||
            write_number(L"window", L"height", settings->win_height, path) != 0) {
            return -1;
        }
        if (!WritePrivateProfileStringW(L"window", L"maximized",
                                        settings->win_maximized ? L"1" : L"0", path)) {
            return -1;
        }
    }

    _snwprintf(count, 32, L"%zu", settings->nrecent);
    count[31] = 0;
    if (!WritePrivateProfileStringW(L"recent", L"count", count, path)) return -1;
    for (size_t i = 0; i < settings->nrecent; i++) {
        if (write_indexed_key(L"recent", L"file", i, settings->recent[i], path) != 0) return -1;
    }
    /* Drop keys left over from a longer list: `count` already hides them, but a
     * human reading the INI should not see files that are no longer recent. */
    for (size_t i = settings->nrecent; i < XIE_SETTINGS_RECENT_MAX; i++) {
        write_indexed_key(L"recent", L"file", i, NULL, path);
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
