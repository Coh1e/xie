/* Settings persistence: %APPDATA%\xie\settings.ini (ADR-0004, ADR-0015).
 *
 * The profile API is the dependency-free way to read and write an INI on
 * Windows, and it keeps the file human-editable. This module owns the vault
 * root, the tree's collapse set, the recent-file list and the window geometry.
 * Everything the window remembers across restarts lives here, in one file. */
#ifndef XIE_APP_SETTINGS_H
#define XIE_APP_SETTINGS_H

#include <stddef.h>
#include <wchar.h>

/* How many recent files the menu offers. Ten fits one screenful of a popup
 * and keeps the INI section short. */
#define XIE_SETTINGS_RECENT_MAX 10

typedef struct {
    wchar_t *root;       /* vault root, NULL when the user has not chosen one */
    wchar_t **collapsed; /* relative paths of collapsed directories */
    size_t ncollapsed;
    size_t collapsed_cap;

    /* Recent files, most recently opened first. Full paths, deduplicated. */
    wchar_t **recent;
    size_t nrecent;
    size_t recent_cap;

    /* Window geometry in screen pixels. Width and height are 0 until the
     * window has been closed once; a negative left/top is legal when the
     * window sits on a monitor left of / above the primary one. */
    int win_left;
    int win_top;
    int win_width;
    int win_height;
    int win_maximized;
} xie_settings;

void xie_settings_init(xie_settings *settings);
void xie_settings_free(xie_settings *settings);

/* Read `path`, replacing whatever the struct held. A missing file is not an
 * error: it is the first launch. Returns 0 on success. */
int xie_settings_load(xie_settings *settings, const wchar_t *path);

/* Write `path`, creating its parent directory. Returns 0 on success. */
int xie_settings_save(const xie_settings *settings, const wchar_t *path);

/* Replace the root; NULL clears it. Copies the string. Returns 0 on success. */
int xie_settings_set_root(xie_settings *settings, const wchar_t *root);

/* Add one collapsed directory, ignoring duplicates. */
int xie_settings_add_collapsed(xie_settings *settings, const wchar_t *rel);
void xie_settings_clear_collapsed(xie_settings *settings);

/* Record `path` as the most recently opened file. A path already in the list
 * moves to the front (compared ASCII case-insensitively, as Windows does); the
 * oldest entry falls off at XIE_SETTINGS_RECENT_MAX. Returns 0 on success. */
int xie_settings_add_recent(xie_settings *settings, const wchar_t *path);
void xie_settings_clear_recent(xie_settings *settings);

/* Store the window's restore rect + maximized flag. A zero width/height means
 * "never saved"; the window then keeps its default size. */
int xie_settings_set_window(xie_settings *settings, int left, int top, int width, int height,
                            int maximized);

/* %APPDATA%\xie\settings.ini. Returns 0 on success, -1 when the profile
 * directory cannot be determined. */
int xie_settings_default_path(wchar_t *out, size_t cap);

#endif /* XIE_APP_SETTINGS_H */
