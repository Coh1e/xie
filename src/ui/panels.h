/* The backlink panel and the Ctrl+P quick jump (ADR-0004, ADR-0014).
 *
 * The link index itself lives in src/core/index.c and is pure C (xie_index).
 * This file owns everything that needs Windows: the background scan that reads
 * the files, the ReadDirectoryChangesW watcher that keeps it current, the rows
 * the sidebar's bottom area draws, and the palette that finds a note by name.
 * window.c only translates messages, paints what this module prepares, and
 * dispatches the click back through xie_panels_click.
 *
 * Concurrency: the index is shared between the worker (the only writer) and the
 * UI thread (reader) behind one critical section. The worker builds a whole new
 * index for a full scan and swaps it in; a single file (a save, or a watched
 * change) is re-read and replaced. The UI never touches the disk while
 * painting: the panel's rows are built on demand, in poll/set_current, and paint
 * only draws what is already there.
 *
 * The panel shows the note the editor has open, resolved inside the vault:
 *   入链 (incoming)  references to this note's key, with their context line
 *   出链 (outgoing)  this note's links that name exactly one file
 *   未解析 (unresolved) every reference that names no file or several files
 *   键冲突 (collision) two files with the same key, warned about explicitly
 * The outgoing list and the unresolved list partition this note's links so a
 * link is listed once; the collision case moves the incoming references to the
 * unresolved list, because they resolve to nothing (GLOSSARY: 未解析链接). */
#ifndef XIE_UI_PANELS_H
#define XIE_UI_PANELS_H

#include "compat.h"
#include "editor.h"

#include "../core/index.h"

#include <stddef.h>

#define XIE_WM_PANELS_READY (WM_APP + 13)

/* Longest palette query, in UTF-16 units. A note name is at most 255 units, and
 * the query only narrows; more is not useful and would only cost redraws. */
#define XIE_QUICK_MAX 64

typedef struct xie_panels xie_panels;

/* One row of the panel, in reading order. `text` is owned by the panel and
 * valid until the next rebuild; `rel` is the file the row opens (relative to
 * the vault root) and `offset` the caret position in it, both NULL/0 for rows
 * that open nothing. */
typedef enum {
    XIE_PANEL_MESSAGE = 0, /* no root / outside the root / nothing open */
    XIE_PANEL_HEAD,        /* section header, e.g. 入链 (3) */
    XIE_PANEL_WARN,        /* key collision */
    XIE_PANEL_BACKLINK,    /* a file that references this note */
    XIE_PANEL_CONTEXT,     /* the line that reference sits on */
    XIE_PANEL_OUT,         /* an outgoing link with one target */
    XIE_PANEL_UNRESOLVED   /* a link that names no file or several */
} xie_panel_row_kind;

typedef struct {
    xie_panel_row_kind kind;
    const wchar_t *text;
    const wchar_t *rel;
    size_t offset;
    int indent; /* 0 = header / message, 1 = row, 2 = context line */
} xie_panel_row;

xie_panels *xie_panels_create(HWND hwnd);
void xie_panels_destroy(xie_panels *panels);

/* Point the index at a vault root: drop the old index and start the background
 * scan. Returns 0 when the root is a directory; -1 leaves the panel in the
 * "root unavailable" state (the caller still owns that policy, like the tree). */
int xie_panels_set_root(xie_panels *panels, const wchar_t *root);

/* Scan synchronously, without a worker or watcher: --shot renders one frame
 * without a message loop. test seam: called from the harness. */
int xie_panels_load_sync(xie_panels *panels, const wchar_t *root);

/* Adopt a finished background update. Returns 1 when the panel changed and the
 * caller should repaint; 0 otherwise. */
int xie_panels_poll(xie_panels *panels);

/* The document the editor has open. Returns 1 when it is inside the vault (the
 * same rule as the tree's outside-file test), 0 when it is not. Rebuilds the
 * rows when the target changes. */
int xie_panels_set_current(xie_panels *panels, const wchar_t *abs_path);
int xie_panels_current_inside(const xie_panels *panels);

/* A successful save: the file's links changed without a slot of disk time. The
 * text is the decoded text the editor holds (UTF-8, `\n` line ends). */
void xie_panels_note_saved(xie_panels *panels, const wchar_t *abs_path, const char *text,
                           size_t len);

/* Rows (test seam: the acceptance checks read them). */
size_t xie_panels_row_count(const xie_panels *panels);
const xie_panel_row *xie_panels_row_at(const xie_panels *panels, size_t index);

/* Geometry of the sidebar's bottom area. */
void xie_panels_viewport(xie_panels *panels, float w, float h);
void xie_panels_paint(xie_panels *panels, ID2D1RenderTarget *rt, const xie_palette *pal,
                      IDWriteTextFormat *fmt, float x, float y, float w, float h);
int xie_panels_wheel(xie_panels *panels, float dy);

/* A click at panel-local DIPs (0,0 = the panel's top-left). Fills the absolute
 * path and caret offset of the row under the cursor and returns 1; 0 when no
 * row is there. The header and the empty space swallow the click. */
int xie_panels_click(xie_panels *panels, float x, float y, wchar_t *abs, size_t abs_cap,
                     size_t *offset);

/* ---------------------------------------------------------- quick jump */

/* Ctrl+P. Returns 1 when the palette is open afterwards (the caller then routes
 * keys and characters here instead of to the editor); 0 when there is no vault
 * to search. */
int xie_panels_quick_open(xie_panels *panels);
int xie_panels_quick_active(const xie_panels *panels);
void xie_panels_quick_close(xie_panels *panels);

/* What a key did: nothing, close, or open the highlighted match. */
typedef enum { XIE_QUICK_NONE = 0, XIE_QUICK_CLOSED, XIE_QUICK_ACCEPT } xie_quick_result;

/* Esc / Enter / Up / Down / Backspace while the palette is open. Any other key
 * is the palette's to swallow (the caller must not pass it to the editor). */
xie_quick_result xie_panels_quick_key(xie_panels *panels, UINT vk);

/* A WM_CHAR character: appended to the query and matched again. */
void xie_panels_quick_char(xie_panels *panels, WCHAR ch);

/* IME composition inside the palette: the composition is drawn after the query
 * (underlined) and the committed result is appended to it. Without this the
 * palette could not find a note by a Chinese name. */
void xie_panels_quick_ime_start(xie_panels *panels);
void xie_panels_quick_ime_compose(xie_panels *panels, const WCHAR *s, UINT32 n);
void xie_panels_quick_ime_result(xie_panels *panels, const WCHAR *s, UINT32 n);
int xie_panels_quick_composing(const xie_panels *panels);

/* Where the query's caret sits in content-area DIPs (0,0 = the painted content
 * origin), so the candidate window can follow it. Recorded by the last paint. */
void xie_panels_quick_caret(const xie_panels *panels, float *x, float *y, float *height);

/* The highlighted match, as an absolute path. Returns 0 when nothing matches. */
int xie_panels_quick_choice(const xie_panels *panels, wchar_t *abs, size_t cap);

/* Draw the palette over the content area. */
void xie_panels_quick_paint(xie_panels *panels, ID2D1RenderTarget *rt, const xie_palette *pal,
                            IDWriteTextFormat *fmt, IDWriteFactory *dw, float x, float y, float w,
                            float h);

/* Headless checks for the index, the panel and the palette. Returns 0 on
 * success; the value names the failed check. test seam: called from --smoke. */
int xie_panels_selftest(IDWriteFactory *dw, IDWriteTextFormat *fmt);

/* Full-index scan of a 10k-file root, appended to bench.txt and held to the
 * M4 budget (SPEC 3 s). Returns 0 when within budget. test seam: --bench. */
int xie_panels_index_bench(const wchar_t *root);

#endif /* XIE_UI_PANELS_H */
