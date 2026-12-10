/* Platform file I/O: dialogs, reads, and the atomic write.
 *
 * Win32 only; the text semantics (BOM, EOL style, conflict rule) live in
 * src/core/document.c and src/core/fileio.c so they can be tested headlessly.
 * See ADR-0008. */
#ifndef XIE_UI_SYSFILE_H
#define XIE_UI_SYSFILE_H

#include "compat.h"
#include "../core/document.h"

/* WCHAR and wchar_t are the same 16-bit type on Windows; the core declares its
 * path/title parameters as wchar_t so it can stay windows.h-free (ADR-0003). */
#define XIE_PATH_MAX 1024

/* "Open" dialog for .md files. Returns 1 when the user picked a file and
 * filled *path, 0 when they cancelled. */
int xie_sys_open_dialog(HWND owner, WCHAR *path, size_t cap);

/* "Save as" dialog. Returns 1 with *path, 0 on cancel. */
int xie_sys_save_dialog(HWND owner, WCHAR *path, size_t cap);

/* Folder picker for the vault root (first launch and "choose root"). Returns 1
 * with *path, 0 on cancel. */
int xie_sys_pick_folder(HWND owner, WCHAR *path, size_t cap);

/* Explorer's "open folder" / "select this file". Returns 0 on success. */
int xie_sys_show_in_explorer(const WCHAR *path, int is_dir);

/* Read a whole file. On success *bytes is malloc'd (NUL-terminated for
 * convenience, *len excludes it) and the caller frees it. Returns 0 on
 * success, -1 on failure; `*err` is the Win32 error code the message box
 * should report. */
int xie_sys_read(const WCHAR *path, char **bytes, size_t *len, DWORD *err);

/* Observe the disk without reading it into the document: existence, size and
 * content fingerprint. Used on every save to detect an external change. */
void xie_sys_observe(const WCHAR *path, xie_disk_state *state);

/* Atomic replace: write a sibling temporary file, flush it to disk, then
 * MoveFileEx(REPLACE_EXISTING | WRITE_THROUGH). A crash leaves either the old
 * file or the new one, never a half-written file. The temporary lives in the
 * same directory so the replace stays on one volume and really is atomic.
 * Returns 0 on success, -1 on failure with *err set. */
int xie_sys_write_atomic(const WCHAR *path, const char *bytes, size_t n, DWORD *err);

/* File-name part of a path, for the title bar. */
const WCHAR *xie_sys_base_name(const WCHAR *path);

/* 1 when `path`'s file name is one of xie_sys_write_atomic's scratch files.
 * They appear and disappear beside a note on every save, and a watcher must not
 * mistake them for vault changes (ADR-0014). */
int xie_sys_is_temp_name(const WCHAR *path);

#endif /* XIE_UI_SYSFILE_H */
