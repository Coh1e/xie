/* Editor: buffer + caret + selection + IME composition + undo history + drawing.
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
#include "../core/undo.h"

#include <stdint.h>

#define XIE_COMP_MAX 256

/* Text style of a line: the font it is laid out in. Resolved from the block the
 * line belongs to (heading level, code block), see ADR-0011. Only the font
 * differs; every style keeps the same line box, so the visual-line model and
 * scrolling stay uniform (ADR-0010). */
typedef enum {
    XIE_STYLE_BODY = 0,
    XIE_STYLE_H1,
    XIE_STYLE_H2,
    XIE_STYLE_H3,
    XIE_STYLE_H4,
    XIE_STYLE_H5,
    XIE_STYLE_H6,
    XIE_STYLE_CODE,
    XIE_STYLE_COUNT
} xie_text_style;

typedef struct {
    size_t start;  /* byte offset of the line in the buffer */
    size_t len;    /* bytes, newline excluded */
    uint32_t hash; /* FNV-1a over the line bytes, to reuse layouts */
    WCHAR *w;      /* UTF-16 mirror, built on demand */
    UINT32 wlen;
    IDWriteTextLayout *lay;
    int nvis;             /* visual lines once measured; 0 = not measured yet */
    int nvis_est;         /* estimate used by the visual index until measured */
    xie_text_style style; /* the format this layout was built with */
} xie_line;

typedef struct {
    xie_buffer buf;

    size_t caret;  /* byte offset, always on a code point boundary */
    size_t anchor; /* selection origin; == caret when nothing is selected */
    float pref_x;  /* preferred x for up/down movement; < 0 means unset */

    xie_line *lines;
    size_t nlines;
    size_t lines_cap;
    float line_h;

    xie_blocks blocks; /* block table, rebuilt lazily after edits */
    int blocks_stale;
    size_t lines_rebuilt; /* how many line layouts have been built */
    size_t revision;      /* bumped by every text change; preview tracks it */

    xie_undo undo; /* reverse-patch history; the save point lives here */
    float layout_width;

    IDWriteTextFormat *fmt;
    IDWriteTextFormat *fmt_style[XIE_STYLE_COUNT]; /* wrap-enabled format per style */
    float style_em[XIE_STYLE_COUNT];               /* that format's font size, in DIPs */
    IDWriteFactory *dw;

    int *vis_tree;  /* Fenwick tree of per-line visual counts (ADR-0010) */
    size_t vis_cap; /* elements in vis_tree, including the 0 slot */
    int vis_stale;  /* rebuild vis_tree on the next query */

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
 * or reloading it. The undo history starts over with it: another text has
 * another history, and a freshly loaded document is clean. */
void xie_ed_set_text(xie_editor *e, const char *utf8, size_t n);

const char *xie_ed_text(const xie_editor *e, size_t *len);

/* Undo / redo one action. The caret lands on the change boundary, never at the
 * document start. Returns 1 when the history moved, 0 when there was nothing
 * to undo (or a composition is in progress: IME owns the caret then). */
int xie_ed_undo(xie_editor *e);
int xie_ed_redo(xie_editor *e);

/* 1 when the text equals the save point, i.e. the last successful write or
 * load. Undoing back to the save point makes the document clean again even
 * though nothing was written, so the host derives the dirty flag from this. */
int xie_ed_clean(const xie_editor *e);

/* Mark the current position as the save point (a successful write). */
void xie_ed_mark_saved(xie_editor *e);

/* Force the next edit into a new action: focus loss (a file switch resets the
 * whole history, see xie_ed_set_text). */
void xie_ed_break_undo(xie_editor *e);

/* Actions behind and ahead of the cursor (F12 overlay). */
void xie_ed_undo_depth(const xie_editor *e, size_t *undoable, size_t *redoable);

void xie_ed_viewport(xie_editor *e, float w, float h);

/* The viewport top as a block anchor: block index + fraction into that block's
 * height. The preview implements the same pair, so toggling views (and syncing
 * their scroll) is just copying it across (ADR-0012). */
void xie_ed_view_anchor(xie_editor *e, size_t *block_index, float *frac);
void xie_ed_set_view_anchor(xie_editor *e, size_t block_index, float frac);

/* The DWrite format a text style is laid out in; the preview reuses these
 * instead of building a second set (ADR-0012). */
IDWriteTextFormat *xie_ed_format(const xie_editor *e, xie_text_style style);

/* The brushes structural styling draws with. The host owns them: D2D brushes
 * belong to one render target and die with it. */
typedef struct {
    ID2D1SolidColorBrush *text;    /* body and heading glyphs */
    ID2D1SolidColorBrush *muted;   /* quote text, quote bar, thematic break */
    ID2D1SolidColorBrush *sel;     /* selection */
    ID2D1SolidColorBrush *accent;  /* caret and list markers */
    ID2D1SolidColorBrush *code_bg; /* code block background */
    ID2D1SolidColorBrush *rule;    /* thematic break line */
} xie_palette;

void xie_ed_paint(xie_editor *e, ID2D1RenderTarget *rt, const xie_palette *pal, float ox, float oy);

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

/* Put the caret (and the selection anchor) at a byte offset and scroll the view
 * so it is visible. Used when a backlink row opens a note at the line that
 * references it. */
void xie_ed_caret_to(xie_editor *e, size_t offset);

/* Layout position of UTF-16 unit `char_pos` within the current composition
 * string (0 = composition start). Used to answer IMR_QUERYCHARPOSITION. */
void xie_ed_composition_point(xie_editor *e, UINT32 char_pos, float *x, float *y, float *height);

/* Number of selection rects drawn by the last paint (F12 diagnostics). */
int xie_ed_last_sel_rects(void);

/* Test/diagnostic accessors: line table geometry and a headless count of the
 * selection rects the current viewport would draw. */
size_t xie_ed_line_count(const xie_editor *e); /* test seam */
void xie_ed_line_span(const xie_editor *e, size_t index, size_t *start,
                      size_t *len);           /* test seam */
int xie_ed_sel_rects_for_view(xie_editor *e); /* test seam */

/* Block table access (built lazily; safe to call at any time). */
size_t xie_ed_block_count(xie_editor *e);
const xie_block *xie_ed_block_at(xie_editor *e, size_t index); /* test seam */
const xie_blocks *xie_ed_blocks(xie_editor *e);

/* The text style a line is laid out in, resolved from the block it belongs to.
 * Test seam: paint resolves the same way across the visible range. */
xie_text_style xie_ed_line_style(xie_editor *e, size_t index); /* test seam */

/* Font size DWrite reports for the line's cached layout, 0 when it has none.
 * Test seam: proves the layout was built with the block's style, not just that
 * the style field says so. */
float xie_ed_line_font_size(xie_editor *e, size_t index); /* test seam */

/* Number of line layouts built since the last reset; used to prove that an
 * edit only re-lays out the block it touched. */
size_t xie_ed_lines_rebuilt(const xie_editor *e); /* test seam */
void xie_ed_reset_lines_rebuilt(xie_editor *e);   /* test seam */

/* Wrap model seams (ADR-0010 slice 1): measure one line's visual-line count,
 * how many visual lines precede a logical line, and which logical line owns a
 * visual line. */
int xie_ed_visual_measure(xie_editor *e, size_t index); /* test seam */
int xie_ed_visual_before(xie_editor *e, size_t index);  /* test seam */
size_t xie_ed_visual_line_of(xie_editor *e, int vline); /* test seam */

/* Build everything the next paint needs for the current viewport: the block
 * table and a text layout for each visible line. Returns how many line layouts
 * it built. Used by --bench to time "open to first frame" without a window;
 * paint does the same work lazily when the project asks. Test seam. */
size_t xie_ed_prepare_view(xie_editor *e);

/* Headless invariants check; returns 0 on success. Used by --smoke.
 * test seam: called only from the harness, which the dead-api check strips. */
int xie_ed_selftest(void);

/* Writes a per-stage performance breakdown to bench.txt (used by --bench) and
 * returns nonzero when the keystroke budget (SPEC §3) is exceeded. Used only by
 * the bench harness, which reads the exit code. */
int xie_ed_bench(IDWriteFactory *dw, IDWriteTextFormat *fmt); /* test seam */

/* Headless IME/composition soak (SPEC §3): drives the composition pipeline for
 * `seconds` on the given DWrite factory and checks that the buffer is untouched
 * until commit, that the per-character candidate anchor advances, and that
 * private memory and handles stay flat. Called by xie_ime_soak, which owns the
 * device stack; the editor half lives here next to the other editor harness. */
int xie_ed_ime_soak(double seconds, IDWriteFactory *dw, IDWriteTextFormat *fmt);

#endif /* XIE_UI_EDITOR_H */
