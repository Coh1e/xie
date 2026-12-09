/* Settings persistence: %APPDATA%\xie\settings.ini (ADR-0004).
 *
 * The profile API is the dependency-free way to read and write an INI on
 * Windows, and it keeps the file human-editable. This module owns two things
 * for now: the vault root and the tree's collapse set. M5 adds the rest
 * (recent files, window geometry) here rather than in a second file. */
#ifndef XIE_APP_SETTINGS_H
#define XIE_APP_SETTINGS_H

#include <stddef.h>
#include <wchar.h>

typedef struct {
    wchar_t *root;       /* vault root, NULL when the user has not chosen one */
    wchar_t **collapsed; /* relative paths of collapsed directories */
    size_t ncollapsed;
    size_t collapsed_cap;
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

/* %APPDATA%\xie\settings.ini. Returns 0 on success, -1 when the profile
 * directory cannot be determined. */
int xie_settings_default_path(wchar_t *out, size_t cap);

#endif /* XIE_APP_SETTINGS_H */
