/* Editor: buffer + caret + selection + IME composition + drawing.
 *
 * Layout is per line, not per document. A single IDWriteTextLayout for the
 * whole file forces DWrite to re-analyse every character on each keystroke
 * (measured: 0.3us/char, so 32ms at 100k chars). One layout per line means a
 * keystroke re-lays out one line, and painting touches only visible lines.
 *
 * Text is UTF-8 in xie_buffer; each line keeps a UTF-16 mirror for DWrite. */
#ifndef XIE_UI_EDITOR_H
#define XIE_UI_EDITOR_H

#include "compat.h"
#include "../core/blocks.h"
#include "../core/buffer.h"

#include <stdint.h>

#define XIE_COMP_MAX 256

typedef struct {
    size_t start;  /* byte offset of the line in the buffer */
    size_t len;    /* bytes, newline excluded */
    uint32_t hash; /* FNV-1a over the line bytes, to reuse layouts */
    WCHAR *w;      /* UTF-16 mirror, built on demand */
    UINT32 wlen;
    IDWriteTextLayout *lay;
} xie_line;

typedef struct {
    xie_buffer buf;

    size_t caret;   /* byte offset, always on a code point boundary */
    size_t anchor;  /* selection origin; == caret when nothing is selected */
    float pref_x;   /* preferred x for up/down movement; < 0 means unset */

    xie_line *lines;
    size_t nlines;
    size_t lines_cap;
    float line_h;

    xie_blocks blocks;   /* block table, rebuilt lazily after edits */
    int blocks_stale;
    size_t lines_rebuilt; /* how many line layouts have been built */

    uint32_t text_rev; /* bumps on every edit; layouts key off per-line hash */
    float layout_width;

    IDWriteTextFormat *fmt;
    IDWriteFactory *dw;

    float scroll;
    float view_w;
    float view_h;

    int composing;
    WCHAR comp[XIE_COMP_MAX];
    UINT32 comp_len;
    IDWriteTextLayout *comp_lay; /* caret line with the composition spliced in */
    int comp_line;

    int caret_on;
    WCHAR pending_high;
} xie_editor;

void xie_ed_init(xie_editor *e, IDWriteFactory *dw, IDWriteTextFormat *fmt);
void xie_ed_free(xie_editor *e);

/* Replace the text and reset the caret, selection and scroll: opening a file
 * or reloading it. Bumps the text revision like an edit does, so the host must
 * record the revision after loading (that is the point of xie_ed_text_rev). */
void xie_ed_set_text(xie_editor *e, const char *utf8, size_t n);

const char *xie_ed_text(const xie_editor *e, size_t *len);

/* Bumps whenever the text is reindexed: on every edit, and on a load. The host
 * records it after loading and compares later, so a load is not mistaken for
 * an edit and the document is not marked dirty by opening it. */
uint32_t xie_ed_text_rev(const xie_editor *e);

void xie_ed_viewport(xie_editor *e, float w, float h);
void xie_ed_paint(xie_editor *e, ID2D1RenderTarget *rt,
                  ID2D1SolidColorBrush *text,
                  ID2D1SolidColorBrush *sel,
                  ID2D1SolidColorBrush *accent,
                  float ox, float oy);

void xie_ed_key(xie_editor *e, UINT vk, int ctrl, int shift);
void xie_ed_char(xie_editor *e, WCHAR ch);
void xie_ed_click(xie_editor *e, float x, float y, float ox, float oy, int extend);
void xie_ed_wheel(xie_editor *e, float dy);
void xie_ed_blink(xie_editor *e);

void xie_ed_ime_start(xie_editor *e);
void xie_ed_ime_compose(xie_editor *e, const WCHAR *s, UINT32 n);
void xie_ed_ime_result(xie_editor *e, const WCHAR *s, UINT32 n);
int xie_ed_composing(const xie_editor *e);

/* Caret in layout coordinates (before origin/scroll is applied). */
void xie_ed_caret_metrics(xie_editor *e, float *x, float *y, float *height);

/* Layout position of UTF-16 unit `char_pos` within the current composition
 * string (0 = composition start). Used to answer IMR_QUERYCHARPOSITION. */
void xie_ed_composition_point(xie_editor *e, UINT32 char_pos,
                              float *x, float *y, float *height);

/* Number of selection rects drawn by the last paint (F12 diagnostics). */
int xie_ed_last_sel_rects(void);

/* Test/diagnostic accessors: line table geometry and a headless count of the
 * selection rects the current viewport would draw. */
size_t xie_ed_line_count(const xie_editor *e);                /* test seam */
void xie_ed_line_span(const xie_editor *e, size_t index, size_t *start, size_t *len); /* test seam */
int xie_ed_sel_rects_for_view(xie_editor *e);              /* test seam */

/* Block table access (built lazily; safe to call at any time). */
size_t xie_ed_block_count(xie_editor *e);
const xie_block *xie_ed_block_at(xie_editor *e, size_t index);  /* test seam */

/* Number of line layouts built since the last reset; used to prove that an
 * edit only re-lays out the block it touched. */
size_t xie_ed_lines_rebuilt(const xie_editor *e);          /* test seam */
void xie_ed_reset_lines_rebuilt(xie_editor *e);            /* test seam */

/* Build everything the next paint needs for the current viewport: the block
 * table and a text layout for each visible line. Returns how many line layouts
 * it built. Used by --bench to time "open to first frame" without a window;
 * paint does the same work lazily when the project asks. Test seam. */
size_t xie_ed_prepare_view(xie_editor *e);

/* Headless invariants check; returns 0 on success. Used by --smoke.
 * test seam: called only from the harness, which the dead-api check strips. */
int xie_ed_selftest(void);

/* Writes a per-stage performance breakdown to bench.txt (used by --bench).
 * test seam: called only from the harness, which the dead-api check strips. */
void xie_ed_bench(IDWriteFactory *dw, IDWriteTextFormat *fmt);

#endif /* XIE_UI_EDITOR_H */
