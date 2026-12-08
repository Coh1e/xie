/* One open file: its text, its path, its EOL style, and whether it is dirty.
 *
 * Pure C, no Windows dependency (ADR-0003). The platform layer (src/ui/sysfile.c)
 * reads and writes bytes; this module only decides what a save *means*:
 * whether the disk changed under us, and what to do about it. See ADR-0008.
 *
 * The document does not own window text or message boxes, so every decision
 * here is a plain return value and every test can drive it headlessly. */
#ifndef XIE_CORE_DOCUMENT_H
#define XIE_CORE_DOCUMENT_H

#include <stddef.h>

#include "buffer.h"
#include "fileio.h"

/* File paths and titles are UTF-16 on Windows, but the core must not include
 * windows.h (ADR-0003). <wchar.h> supplies wchar_t, which on Windows is the
 * same 16-bit type as WCHAR. */
#include <wchar.h>

/* What the platform layer observed on disk. `exists == 0` means the file is
 * gone (deleted or never created). */
typedef struct {
    int exists;
    size_t len;
    unsigned int fingerprint; /* xie_doc_fingerprint over the raw file bytes */
} xie_disk_state;

typedef enum {
    XIE_CONFLICT_CANCEL = 0, /* do nothing; the document stays dirty */
    XIE_CONFLICT_OVERWRITE,  /* the editor wins */
    XIE_CONFLICT_RELOAD      /* the disk wins */
} xie_conflict_choice;

typedef enum {
    XIE_SAVE_WRITTEN = 0, /* no conflict; write the bytes */
    XIE_SAVE_OVERWROTE,   /* there was a conflict and the user chose overwrite */
    XIE_SAVE_CONFLICT     /* the disk changed; ask the user, write nothing */
} xie_save_result;

typedef struct {
    xie_buffer buf;
    wchar_t *path;     /* full path of the open file, NULL when untitled */
    wchar_t *name;     /* file name only, for the title bar */
    xie_eol eol;     /* style to write back in */
    unsigned int disk_fp; /* fingerprint of the disk bytes at the last load/save */
    size_t disk_len;
    int disk_exists;
    int saved_fp_valid;
    int bom;  /* the file had a BOM when we read it (diagnostic) */
    int dirty;
} xie_document;

void xie_doc_init(xie_document *d);
void xie_doc_free(xie_document *d);

/* Content fingerprint (FNV-1a over the raw bytes). Time stamps are not used to
 * detect external changes: they move for reasons unrelated to content, in both
 * directions (ADR-0008). */
unsigned int xie_doc_fingerprint(const void *bytes, size_t n);

/* Install the result of opening a file. `text` is already decoded (BOM off,
 * \r gone) and `img_eol` is the style to write back in. `state` is what the
 * platform layer saw on disk at read time. */
void xie_doc_opened(xie_document *d, const wchar_t *name, const wchar_t *path,
                    const char *text, size_t len, xie_eol eol,
                    xie_disk_state state);

/* Set or clear the dirty mark. The host does not decide this from "an edit
 * happened": it passes whether the undo history is away from its save point,
 * so undoing back to the save point clears the mark (GLOSSARY: 保存点). */
void xie_doc_set_dirty(xie_document *d, int dirty);

int xie_doc_dirty(const xie_document *d);
const char *xie_doc_text(const xie_document *d, size_t *len);

/* Decide what a save should do, given what the disk looks like right now.
 * Returns XIE_SAVE_WRITTEN when the disk still holds what we recorded.
 * Otherwise it is a conflict; passing XIE_CONFLICT_OVERWRITE turns that into
 * XIE_SAVE_OVERWROTE and the caller does the write. Passing CANCEL or RELOAD
 * leaves it a conflict and the caller writes nothing. The message box belongs
 * to the caller. */
xie_save_result xie_doc_save_decision(const xie_document *d, xie_disk_state disk,
                                      xie_conflict_choice choice);

/* Record a successful write: the disk now holds `state` (post-write). `bom` is
 * whether the bytes we wrote carried a BOM. Clears dirty. */
void xie_doc_saved(xie_document *d, xie_disk_state state, int bom);

/* Record a reload: replace the text with what was read from disk, adopt its
 * style, and go clean. Returns the new text (owned by the document). */
const char *xie_doc_reloaded(xie_document *d, const char *text, size_t len,
                             xie_eol eol, xie_disk_state state, size_t *out_len);

/* Window title: "<name> [*] 鈥?xie", or "xie" when untitled. Truncates to cap
 * including the terminator; never writes past it. */
void xie_doc_title(const xie_document *d, wchar_t *out, size_t cap);

#endif /* XIE_CORE_DOCUMENT_H */
