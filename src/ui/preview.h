/* Preview: read-only renderer of the display model (ADR-0012).
 *
 * It shares the editor's D2D target, DWrite factory, text formats and block
 * table; it owns only its layouts, its block heights and its scroll offset.
 * Scroll is expressed as a block anchor, the same (block index, fraction) pair
 * the editor exposes, so Ctrl+E can copy one view's position to the other. */
#ifndef XIE_UI_PREVIEW_H
#define XIE_UI_PREVIEW_H

#include "compat.h"
#include "editor.h"
#include "../core/display.h"

struct xie_pv_block;

typedef struct {
    xie_editor *ed; /* text, block table and text formats are borrowed */
    IDWriteFactory *dw;

    xie_display disp;
    size_t built_revision;      /* xie_editor.revision the model was built at */
    struct xie_pv_block *cache; /* layouts + heights, one per display block */
    size_t cache_count;
    size_t cache_cap;
    float *top; /* count + 1 prefix tops, estimated for unmeasured blocks */
    size_t top_cap;

    float scroll;
    float view_w;
    float view_h;
    float content_w;

    size_t layout_builds; /* test seam: layouts created since the last reset */
    size_t model_builds;  /* test seam: display model rebuilds */
} xie_preview;

void xie_pv_init(xie_preview *p, xie_editor *ed, IDWriteFactory *dw);
void xie_pv_free(xie_preview *p);

void xie_pv_viewport(xie_preview *p, float w, float h);
void xie_pv_paint(xie_preview *p, ID2D1RenderTarget *rt, const xie_palette *pal, float ox,
                  float oy);
void xie_pv_wheel(xie_preview *p, float dy);
void xie_pv_key(xie_preview *p, UINT vk, int ctrl, int shift);

/* Viewport top as (display block = source block index, fraction). */
void xie_pv_view_anchor(xie_preview *p, size_t *block_index, float *frac);
void xie_pv_set_view_anchor(xie_preview *p, size_t block_index, float frac);

/* Everything one preview frame needs before the first glyph: rebuild the model
 * when the text changed, measure the blocks on screen, settle the scroll.
 * Test seam: --bench times it, --shot calls it before painting. */
void xie_pv_prepare(xie_preview *p); /* test seam */

/* Test seams: the smoke harness reads the geometry back to sample pixels and
 * to prove that one paint measured only the edited block. */
size_t xie_pv_block_count(xie_preview *p);
float xie_pv_block_top(xie_preview *p, size_t index);
float xie_pv_block_height(xie_preview *p, size_t index);
float xie_pv_row_font_size(xie_preview *p, size_t block, size_t row);
size_t xie_pv_layout_builds(const xie_preview *p);
void xie_pv_reset_layout_builds(xie_preview *p);
float xie_pv_scroll(const xie_preview *p);
void xie_pv_set_scroll(xie_preview *p, float scroll);

#endif /* XIE_UI_PREVIEW_H */
