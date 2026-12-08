/* Preview renderer: display model -> DWrite layouts -> one D2D frame (ADR-0012).
 *
 * Layout is per display row, not per document, for the same reason the editor
 * is per line (ADR-0006): a 1 MB file has tens of thousands of rows and only
 * the viewport's are measured. Block heights are estimated from the source line
 * range until the block is on screen; after measuring, the scroll is recomputed
 * from the anchor so the top of the view does not jump. */
#include "preview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/grow.h"
#include "utf8.h"

#define PV_GAP 8.0f       /* space after every block */
#define PV_CODE_PAD 6.0f  /* code background padding, all four sides */
#define PV_TABLE_PAD 4.0f /* table padding, top and bottom */
#define PV_CELL_PAD 5.0f  /* padding inside one table cell */
#define PV_QUOTE_INDENT 16.0f
#define PV_LIST_INDENT 10.0f /* per column of list indentation */
#define PV_TASK_BOX 14.0f
#define PV_TASK_GAP 6.0f
#define PV_RULE_H 24.0f
#define PV_BLANK_H 8.0f

/* One measured display row: where its layout starts and how tall it is. The
 * three always travel together, so they are one struct. */
struct xie_pv_row {
    size_t first; /* index into the block's layout array */
    float h;
    UINT32 marker; /* UTF-16 length of a list marker prefix, 0 = none */
};

/* One block's layouts and geometry. cache[i] matches disp.blocks[i]; both are
 * invalidated by the block hash or a width change. */
struct xie_pv_block {
    IDWriteTextLayout **lays; /* rows, or row-major cells for a table */
    size_t nlays;
    size_t lays_cap;
    struct xie_pv_row *rows;
    float *col_x; /* table: ncols + 1 column boundaries */
    size_t ncols;
    float height;
    uint32_t hash;
    float width;
    size_t nrows;
    int measured;
};

static float pv_line_h(const xie_preview *p)
{
    return (p && p->ed && p->ed->line_h > 0.0f) ? p->ed->line_h : 24.0f;
}

static float pv_body_em(const xie_preview *p)
{
    IDWriteTextFormat *fmt = p->ed ? xie_ed_format(p->ed, XIE_STYLE_BODY) : NULL;
    float em = fmt ? IDWriteTextFormat_GetFontSize(fmt) : 0.0f;
    return em > 0.0f ? em : 15.0f;
}

static xie_text_style pv_heading_style(unsigned char level)
{
    if (level < 1) level = 1;
    if (level > 6) level = 6;
    return (xie_text_style)(XIE_STYLE_H1 + level - 1);
}

/* ---------------------------------------------------------------- layouts */

static int pv_lay_push(struct xie_pv_block *c, IDWriteTextLayout *lay)
{
    if (xie_grow((void **)&c->lays, &c->lays_cap, c->nlays + 1, sizeof(*c->lays)) != 0) {
        return -1;
    }
    c->lays[c->nlays++] = lay;
    return 0;
}

/* Create one layout. `text` is UTF-8, `runs` are byte ranges into it shifted by
 * `run_byte_offset` (a list marker prefix). *out_h gets the laid-out height. */
static IDWriteTextLayout *pv_layout(xie_preview *p, const char *text, size_t len,
                                    const xie_display_run *runs, size_t nruns,
                                    size_t run_byte_offset, xie_text_style style, float width,
                                    float *out_h)
{
    if (!p->dw || !p->ed || width <= 0.0f) return NULL;
    IDWriteTextFormat *fmt = xie_ed_format(p->ed, style);
    if (!fmt) return NULL;

    /* One UTF-16 unit per UTF-8 byte, plus a surrogate pair and the NUL: a
     * 4-byte sequence turns into two units, never more. */
    size_t cap = len * 2 + 2;
    WCHAR *w = (WCHAR *)malloc(cap * sizeof(WCHAR));
    if (!w) return NULL;
    size_t wn = utf8_to_utf16(text, len, w, cap);

    /* The height bound is one character per visual line, so DWrite never clips a
     * wrapped row. */
    float height = pv_line_h(p) * ((float)wn + 1.0f);
    IDWriteTextLayout *lay = NULL;
    if (FAILED(IDWriteFactory_CreateTextLayout(p->dw, w, (UINT32)wn, fmt, width, height, &lay)) ||
        !lay) {
        free(w);
        return NULL;
    }
    p->layout_builds++;

    float em = pv_body_em(p);
    for (size_t i = 0; i < nruns; i++) {
        const xie_display_run *run = &runs[i];
        if (run->len == 0) continue;
        UINT32 a = (UINT32)u16_of_byte(text, len, run_byte_offset + run->start);
        UINT32 b = (UINT32)u16_of_byte(text, len, run_byte_offset + run->start + run->len);
        if (b <= a) continue;
        DWRITE_TEXT_RANGE range;
        range.startPosition = a;
        range.length = b - a;
        if ((run->style & XIE_RUN_STRONG) != 0) {
            IDWriteTextLayout_SetFontWeight(lay, DWRITE_FONT_WEIGHT_BOLD, range);
        }
        if ((run->style & XIE_RUN_EMPH) != 0) {
            IDWriteTextLayout_SetFontStyle(lay, DWRITE_FONT_STYLE_ITALIC, range);
        }
        if ((run->style & XIE_RUN_STRIKE) != 0) {
            IDWriteTextLayout_SetStrikethrough(lay, TRUE, range);
        }
        if ((run->style & XIE_RUN_LINK) != 0) {
            IDWriteTextLayout_SetUnderline(lay, TRUE, range);
        }
        if ((run->style & XIE_RUN_CODE) != 0) {
            IDWriteTextLayout_SetFontFamilyName(lay, L"Consolas", range);
            IDWriteTextLayout_SetFontSize(lay, em * 0.9f, range);
        }
    }
    free(w);

    if (out_h) {
        DWRITE_TEXT_METRICS tm;
        *out_h = 0.0f;
        if (SUCCEEDED(IDWriteTextLayout_GetMetrics(lay, &tm))) *out_h = tm.height;
    }
    return lay;
}

/* Build "<marker>text" for a list row. Returns the malloc'd string, its byte
 * length and the marker's UTF-16 length. */
static char *pv_list_text(const xie_display_row *row, size_t *out_len, UINT32 *out_marker)
{
    char prefix[32];
    int plen;
    if (row->marker == XIE_LIST_ORDERED) {
        plen = snprintf(prefix, sizeof(prefix), "%u. ", row->number);
    } else {
        plen = snprintf(prefix, sizeof(prefix), "\xE2\x80\xA2 "); /* U+2022 BULLET */
    }
    if (plen < 0) plen = 0;
    if (plen > (int)sizeof(prefix) - 1) plen = (int)sizeof(prefix) - 1;

    size_t len = (size_t)plen + (row->text ? row->len : 0);
    char *join = (char *)malloc(len + 1);
    if (!join) return NULL;
    if (plen) memcpy(join, prefix, (size_t)plen);
    if (row->len) memcpy(join + plen, row->text, row->len);
    join[len] = 0;

    *out_len = len;
    *out_marker = (UINT32)u16_of_byte(join, len, (size_t)plen);
    return join;
}

static void pv_block_reset(struct xie_pv_block *c)
{
    if (!c) return;
    for (size_t i = 0; i < c->nlays; i++) {
        if (c->lays[i]) IDWriteTextLayout_Release(c->lays[i]);
    }
    free(c->lays);
    free(c->rows);
    free(c->col_x);
    memset(c, 0, sizeof(*c));
}

/* Allocate the per-row array a block needs. */
static int pv_block_rows(struct xie_pv_block *c, size_t nrows)
{
    c->rows = (struct xie_pv_row *)calloc(nrows ? nrows : 1, sizeof(struct xie_pv_row));
    if (!c->rows) return -1;
    c->nrows = nrows;
    return 0;
}

static int pv_measure_table(xie_preview *p, struct xie_pv_block *c, const xie_display_block *db)
{
    size_t nrows = db->nrows;
    size_t ncols = nrows ? db->rows[0].ncells : 0;
    c->ncols = ncols;
    c->nrows = nrows;
    c->rows = (struct xie_pv_row *)calloc(nrows ? nrows : 1, sizeof(struct xie_pv_row));
    c->col_x = (float *)calloc(ncols + 1, sizeof(float));
    if (!c->rows || !c->col_x) return -1;
    if (ncols == 0) {
        c->height = PV_GAP;
        return 0;
    }

    float avail = p->content_w - 2.0f * PV_TABLE_PAD;
    if (avail < 40.0f) avail = 40.0f;

    /* Natural width of each column: lay every cell out unbounded and keep the
     * widest. The extra layouts are bounded by the cell count: a table with
     * more than 512 cells gets equal-width columns instead. */
    int natural_widths = nrows * ncols <= 512;
    float *natural = (float *)calloc(ncols, sizeof(float));
    if (!natural) return -1;
    if (!natural_widths) {
        float each = avail / (float)ncols;
        for (size_t col = 0; col < ncols; col++) {
            natural[col] = each > 2.0f * PV_CELL_PAD ? each - 2.0f * PV_CELL_PAD : 0.0f;
        }
    }
    for (size_t r = 0; natural_widths && r < nrows; r++) {
        const xie_display_row *row = &db->rows[r];
        for (size_t col = 0; col < ncols && col < row->ncells; col++) {
            const xie_display_cell *cell = &row->cells[col];
            float h = 0.0f;
            IDWriteTextLayout *tmp = pv_layout(p, cell->text, cell->len, cell->runs, cell->nruns, 0,
                                               XIE_STYLE_BODY, 100000.0f, &h);
            if (!tmp) continue;
            DWRITE_TEXT_METRICS tm;
            if (SUCCEEDED(IDWriteTextLayout_GetMetrics(tmp, &tm)) &&
                tm.widthIncludingTrailingWhitespace > natural[col]) {
                natural[col] = tm.widthIncludingTrailingWhitespace;
            }
            IDWriteTextLayout_Release(tmp);
        }
    }

    float total = ncols > 1 ? (float)(ncols - 1) : 0.0f;
    for (size_t col = 0; col < ncols; col++) {
        natural[col] += 2.0f * PV_CELL_PAD;
        if (natural[col] < 30.0f) natural[col] = 30.0f;
        total += natural[col];
    }
    float scale = total > avail ? avail / total : 1.0f;
    if (scale > 1.0f) scale = 1.0f;

    float x = 0.0f;
    for (size_t col = 0; col < ncols; col++) {
        c->col_x[col] = x;
        x += natural[col] * scale;
    }
    c->col_x[ncols] = x;
    free(natural);

    float y = 0.0f;
    for (size_t r = 0; r < nrows; r++) {
        const xie_display_row *row = &db->rows[r];
        c->rows[r].first = c->nlays;
        float rh = 0.0f;
        for (size_t col = 0; col < ncols; col++) {
            const xie_display_cell *cell = col < row->ncells ? &row->cells[col] : NULL;
            float w = (c->col_x[col + 1] - c->col_x[col]) - 2.0f * PV_CELL_PAD;
            if (w < 10.0f) w = 10.0f;
            if (!cell) continue;
            float h = 0.0f;
            IDWriteTextLayout *lay = pv_layout(p, cell->text, cell->len, cell->runs, cell->nruns, 0,
                                               XIE_STYLE_BODY, w, &h);
            if (!lay) continue;
            /* Alignment is applied when drawing, by shifting the layout: mingw's
             * IDWriteTextLayout_SetTextAlignment macro is missing its range
             * argument, so the per-range call cannot be used safely here. */
            if (pv_lay_push(c, lay) != 0) {
                IDWriteTextLayout_Release(lay);
                return -1;
            }
            if (h > rh) rh = h;
        }
        c->rows[r].h = rh + 2.0f * PV_CELL_PAD;
        y += c->rows[r].h;
    }

    c->height = y + 2.0f * PV_TABLE_PAD + PV_GAP;
    return 0;
}

static int pv_measure_block(xie_preview *p, size_t bi)
{
    if (bi >= p->disp.count) return -1;
    struct xie_pv_block *c = &p->cache[bi];
    const xie_display_block *db = &p->disp.blocks[bi];
    if (c->measured && c->hash == db->hash && c->width == p->content_w) return 0;

    pv_block_reset(c);
    c->hash = db->hash;
    c->width = p->content_w;

    const xie_display_block *rd = xie_display_ready(&p->disp, bi);
    if (!rd) {
        pv_block_reset(c);
        return -1;
    }

    if (rd->kind == XIE_BLOCK_TABLE) {
        if (pv_measure_table(p, c, rd) != 0) {
            pv_block_reset(c);
            return -1;
        }
        c->measured = 1;
        return 0;
    }

    if (pv_block_rows(c, rd->nrows) != 0) {
        pv_block_reset(c);
        return -1;
    }

    float y = 0.0f;
    for (size_t r = 0; r < rd->nrows; r++) {
        const xie_display_row *row = &rd->rows[r];
        c->rows[r].first = c->nlays;
        float h = 0.0f;

        if (row->kind == XIE_ROW_RULE) {
            h = PV_RULE_H;
        } else if (row->kind == XIE_ROW_BLANK) {
            h = PV_BLANK_H;
        } else {
            xie_text_style style = XIE_STYLE_BODY;
            float width = p->content_w;
            const char *text = row->text ? row->text : "";
            size_t len = row->len;
            size_t run_off = 0;
            UINT32 marker = 0;
            char *joined = NULL;

            if (row->kind == XIE_ROW_HEADING) {
                style = pv_heading_style(row->level);
            } else if (row->kind == XIE_ROW_QUOTE) {
                width -= PV_QUOTE_INDENT;
            } else if (row->kind == XIE_ROW_CODE) {
                style = XIE_STYLE_CODE;
                width -= 2.0f * PV_CODE_PAD;
            } else if (row->kind == XIE_ROW_LIST) {
                width -= (float)row->indent * PV_LIST_INDENT;
                joined = pv_list_text(row, &len, &marker);
                if (!joined) {
                    pv_block_reset(c);
                    return -1;
                }
                text = joined;
                run_off = len - (row->text ? row->len : 0);
            } else if (row->kind == XIE_ROW_TASK) {
                width -= (float)row->indent * PV_LIST_INDENT + PV_TASK_BOX + PV_TASK_GAP;
            }
            if (width < 20.0f) width = 20.0f;

            IDWriteTextLayout *lay =
                pv_layout(p, text, len, row->runs, row->nruns, run_off, style, width, &h);
            free(joined);
            if (lay) {
                if (pv_lay_push(c, lay) != 0) {
                    IDWriteTextLayout_Release(lay);
                    pv_block_reset(c);
                    return -1;
                }
                c->rows[r].marker = marker;
            }
            if (h <= 0.0f) h = pv_line_h(p);
        }

        c->rows[r].h = h;
        y += h;
    }

    float pad = 0.0f;
    if (rd->kind == XIE_BLOCK_CODE) pad = 2.0f * PV_CODE_PAD;
    c->height = y + pad + PV_GAP;
    if (rd->kind == XIE_BLOCK_BLANK) c->height = PV_BLANK_H;

    c->measured = 1;
    return 0;
}

/* ------------------------------------------------------------ model / tops */

static float pv_estimate(const xie_preview *p, size_t bi)
{
    const xie_display_block *db = &p->disp.blocks[bi];
    float lh = pv_line_h(p);
    size_t lines = db->last_line >= db->first_line ? db->last_line - db->first_line + 1 : 1;
    if (lines == 0) lines = 1;

    switch (db->kind) {
    case XIE_BLOCK_BLANK:
        return PV_BLANK_H;
    case XIE_BLOCK_HR:
        return PV_RULE_H + PV_GAP;
    case XIE_BLOCK_HEADING:
        return lh + PV_GAP;
    case XIE_BLOCK_CODE:
        return (float)lines * lh + 2.0f * PV_CODE_PAD + PV_GAP;
    case XIE_BLOCK_TABLE:
        return (float)lines * (lh + 2.0f * PV_CELL_PAD) + 2.0f * PV_TABLE_PAD + PV_GAP;
    default:
        return (float)lines * lh + PV_GAP;
    }
}

static void pv_invalidate_all(xie_preview *p)
{
    for (size_t i = 0; i < p->cache_count; i++) pv_block_reset(&p->cache[i]);
}

static void pv_ensure(xie_preview *p)
{
    if (!p->ed) return;
    xie_editor *ed = p->ed;

    /* The display model only changes when the text does; a resize invalidates
     * layouts and heights, not the model. */
    if (p->built_revision == ed->revision) return;

    size_t len = 0;
    const char *text = xie_ed_text(ed, &len);
    const xie_blocks *blocks = xie_ed_blocks(ed);
    if (xie_display_build(&p->disp, text, len, blocks) != 0) return;
    p->model_builds++;

    if (p->cache_cap < p->disp.count) {
        size_t want = p->disp.count;
        struct xie_pv_block *next =
            (struct xie_pv_block *)realloc(p->cache, want * sizeof(struct xie_pv_block));
        if (!next) return;
        memset(next + p->cache_cap, 0, (want - p->cache_cap) * sizeof(struct xie_pv_block));
        p->cache = next;
        p->cache_cap = want;
    }

    for (size_t i = 0; i < p->cache_count && i < p->disp.count; i++) {
        if (p->cache[i].hash != p->disp.blocks[i].hash || p->cache[i].width != p->content_w) {
            pv_block_reset(&p->cache[i]);
        }
    }
    for (size_t i = p->disp.count; i < p->cache_count; i++) pv_block_reset(&p->cache[i]);
    p->cache_count = p->disp.count;

    if (p->top_cap < p->disp.count + 1) {
        size_t want = p->disp.count + 1;
        float *next = (float *)realloc(p->top, want * sizeof(float));
        if (!next) return;
        p->top = next;
        p->top_cap = want;
    }

    p->built_revision = ed->revision;
}

static void pv_tops(xie_preview *p)
{
    if (!p->top || p->top_cap <= p->disp.count) return;
    float y = 0.0f;
    for (size_t i = 0; i < p->disp.count; i++) {
        p->top[i] = y;
        y += p->cache[i].measured ? p->cache[i].height : pv_estimate(p, i);
    }
    p->top[p->disp.count] = y;
}

static void pv_clamp(xie_preview *p)
{
    float total = (p->top && p->top_cap > p->disp.count) ? p->top[p->disp.count] : 0.0f;
    float max_scroll = total - p->view_h;
    if (max_scroll < 0.0f) max_scroll = 0.0f;
    if (p->scroll > max_scroll) p->scroll = max_scroll;
    if (p->scroll < 0.0f) p->scroll = 0.0f;
}

/* Block anchor at the viewport top: index + fraction into that block. */
static void pv_anchor(xie_preview *p, size_t *block_index, float *frac)
{
    *block_index = 0;
    *frac = 0.0f;
    size_t n = p->disp.count;
    if (n == 0 || !p->top || p->top_cap <= n) return;

    if (p->scroll <= 0.0f) return;
    if (p->scroll >= p->top[n]) {
        *block_index = n - 1;
        *frac = 1.0f;
        return;
    }

    size_t lo = 0, hi = n - 1;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        if (p->top[mid] <= p->scroll)
            lo = mid;
        else
            hi = mid - 1;
    }
    float h = p->top[lo + 1] - p->top[lo];
    float f = h > 0.0f ? (p->scroll - p->top[lo]) / h : 0.0f;
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    *block_index = lo;
    *frac = f;
}

/* Blocks intersecting [scroll, scroll + view_h). */
static void pv_range(xie_preview *p, size_t *first, size_t *last)
{
    size_t n = p->disp.count;
    if (n == 0 || !p->top || p->top_cap <= n) {
        *first = 0;
        *last = 0;
        return;
    }
    float top = p->scroll;
    float bottom = p->scroll + p->view_h;

    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (p->top[mid + 1] <= top)
            lo = mid + 1;
        else
            hi = mid;
    }
    size_t f = lo < n ? lo : n - 1;

    lo = 0;
    hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (p->top[mid] >= bottom)
            hi = mid;
        else
            lo = mid + 1;
    }
    size_t l = lo > 0 ? lo - 1 : 0;
    if (l < f) l = f;
    if (l >= n) l = n - 1;

    *first = f;
    *last = l;
}

/* Measure what is on screen, then keep the anchor block where it was: measured
 * heights can be larger or smaller than the estimate. */
static void pv_settle(xie_preview *p)
{
    pv_tops(p);
    size_t anchor_bi = 0;
    float frac = 0.0f;
    pv_anchor(p, &anchor_bi, &frac);

    for (int iter = 0; iter < 3; iter++) {
        size_t first = 0, last = 0;
        pv_range(p, &first, &last);
        int changed = 0;
        for (size_t i = first; i <= last && i < p->disp.count; i++) {
            if (!p->cache[i].measured) {
                (void)pv_measure_block(p, i);
                changed = 1;
            }
        }
        if (!changed) break;
        pv_tops(p);
        float h = p->top[anchor_bi + 1] - p->top[anchor_bi];
        p->scroll = p->top[anchor_bi] + h * frac;
        pv_clamp(p);
    }
    pv_tops(p);
    pv_clamp(p);
}

void xie_pv_prepare(xie_preview *p)
{
    if (!p) return;
    pv_ensure(p);
    pv_settle(p);
}

/* ------------------------------------------------------------------ drawing */

static void pv_draw_line(xie_preview *p, ID2D1RenderTarget *rt, const xie_palette *pal,
                         IDWriteTextLayout *lay, float x, float y, ID2D1Brush *brush, UINT32 marker)
{
    (void)p;
    if (!lay) return;
    DWRITE_TEXT_RANGE range;
    range.startPosition = 0;
    range.length = marker;
    if (marker && pal->accent) {
        IDWriteTextLayout_SetDrawingEffect(lay, (IUnknown *)pal->accent, range);
    }
    D2D1_POINT_2F at;
    at.x = x;
    at.y = y;
    ID2D1RenderTarget_DrawTextLayout(rt, at, lay, brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
    if (marker && pal->accent) {
        IDWriteTextLayout_SetDrawingEffect(lay, NULL, range);
    }
}

static void pv_fill_rect(ID2D1RenderTarget *rt, float left, float top, float right, float bottom,
                         ID2D1Brush *brush)
{
    if (!brush) return;
    D2D1_RECT_F r;
    r.left = left;
    r.top = top;
    r.right = right;
    r.bottom = bottom;
    ID2D1RenderTarget_FillRectangle(rt, &r, brush);
}

static void pv_draw_checkbox(ID2D1RenderTarget *rt, const xie_palette *pal, float x, float y,
                             float size, int checked)
{
    if (!pal->accent) return;
    D2D1_RECT_F box;
    box.left = x;
    box.top = y;
    box.right = x + size;
    box.bottom = y + size;
    ID2D1RenderTarget_DrawRectangle(rt, &box, (ID2D1Brush *)pal->accent, 1.5f, NULL);
    if (checked) {
        pv_fill_rect(rt, x + 3.5f, y + 3.5f, x + size - 3.5f, y + size - 3.5f,
                     (ID2D1Brush *)pal->accent);
    }
}

static void pv_draw_table(xie_preview *p, ID2D1RenderTarget *rt, const xie_palette *pal,
                          const xie_display_block *db, const struct xie_pv_block *c, float top,
                          float ox)
{
    if (c->ncols == 0) return;
    float width = c->col_x[c->ncols];
    float content_h = c->height - PV_GAP;
    float bottom = top + content_h;

    pv_fill_rect(rt, ox, top, ox + width, top + 1.0f, (ID2D1Brush *)pal->rule);
    float header_bottom = top + PV_TABLE_PAD + (c->nrows ? c->rows[0].h : 0.0f);
    pv_fill_rect(rt, ox, header_bottom, ox + width, header_bottom + 1.0f, (ID2D1Brush *)pal->rule);
    pv_fill_rect(rt, ox, bottom, ox + width, bottom + 1.0f, (ID2D1Brush *)pal->rule);
    for (size_t col = 1; col < c->ncols; col++) {
        float x = ox + c->col_x[col];
        pv_fill_rect(rt, x, top, x + 1.0f, bottom, (ID2D1Brush *)pal->rule);
    }

    float y = top + PV_TABLE_PAD;
    for (size_t r = 0; r < c->nrows; r++) {
        const xie_display_row *row = &db->rows[r];
        for (size_t col = 0; col < c->ncols && col < row->ncells; col++) {
            size_t idx = c->rows[r].first + col;
            if (idx >= c->nlays) break;
            const xie_display_cell *cell = &row->cells[col];
            float cell_w = (c->col_x[col + 1] - c->col_x[col]) - 2.0f * PV_CELL_PAD;
            float dx = 0.0f;
            if (cell->align != XIE_ALIGN_LEFT) {
                DWRITE_TEXT_METRICS tm;
                if (SUCCEEDED(IDWriteTextLayout_GetMetrics(c->lays[idx], &tm)) &&
                    tm.widthIncludingTrailingWhitespace < cell_w) {
                    float slack = cell_w - tm.widthIncludingTrailingWhitespace;
                    dx = cell->align == XIE_ALIGN_CENTER ? slack * 0.5f : slack;
                }
            }
            float x = ox + c->col_x[col] + PV_CELL_PAD + dx;
            pv_draw_line(p, rt, pal, c->lays[idx], x, y + PV_CELL_PAD, (ID2D1Brush *)pal->text, 0);
        }
        y += c->rows[r].h;
    }
}

static void pv_draw_block(xie_preview *p, ID2D1RenderTarget *rt, const xie_palette *pal, size_t bi,
                          float ox, float oy)
{
    const xie_display_block *db = xie_display_ready(&p->disp, bi);
    const struct xie_pv_block *c = &p->cache[bi];
    if (!db || !c->measured) return;

    float top = oy - p->scroll + p->top[bi];
    if (top > oy + p->view_h || top + c->height < oy) return;

    if (db->kind == XIE_BLOCK_CODE) {
        pv_fill_rect(rt, ox - 4.0f, top, ox + p->content_w + 4.0f, top + c->height - PV_GAP,
                     (ID2D1Brush *)pal->code_bg);
    } else if (db->kind == XIE_BLOCK_QUOTE) {
        pv_fill_rect(rt, ox - 14.0f, top, ox - 10.0f, top + c->height - PV_GAP,
                     (ID2D1Brush *)pal->muted);
    } else if (db->kind == XIE_BLOCK_HR) {
        pv_fill_rect(rt, ox, top + PV_RULE_H * 0.5f - 1.0f, ox + p->content_w,
                     top + PV_RULE_H * 0.5f + 1.0f, (ID2D1Brush *)pal->rule);
        return;
    } else if (db->kind == XIE_BLOCK_TABLE) {
        pv_draw_table(p, rt, pal, db, c, top, ox);
        return;
    }

    float y = top;
    for (size_t r = 0; r < c->nrows; r++) {
        const xie_display_row *row = &db->rows[r];
        if (row->kind == XIE_ROW_BLANK) {
            /* no glyphs */
        } else if (row->kind == XIE_ROW_RULE) {
            pv_fill_rect(rt, ox, y + PV_RULE_H * 0.5f - 1.0f, ox + p->content_w,
                         y + PV_RULE_H * 0.5f + 1.0f, (ID2D1Brush *)pal->rule);
        } else {
            IDWriteTextLayout *lay = c->rows[r].first < c->nlays ? c->lays[c->rows[r].first] : NULL;
            float x = ox;
            if (row->kind == XIE_ROW_QUOTE) x += PV_QUOTE_INDENT;
            if (row->kind == XIE_ROW_LIST || row->kind == XIE_ROW_TASK) {
                x += (float)row->indent * PV_LIST_INDENT;
            }
            if (row->kind == XIE_ROW_TASK) x += PV_TASK_BOX + PV_TASK_GAP;

            ID2D1Brush *brush =
                row->kind == XIE_ROW_QUOTE ? (ID2D1Brush *)pal->muted : (ID2D1Brush *)pal->text;
            pv_draw_line(p, rt, pal, lay, x, y, brush, c->rows[r].marker);

            if (row->kind == XIE_ROW_TASK) {
                float bx = ox + (float)row->indent * PV_LIST_INDENT;
                float by = y + (c->rows[r].h - PV_TASK_BOX) * 0.5f;
                if (by < y) by = y;
                pv_draw_checkbox(rt, pal, bx, by, PV_TASK_BOX, row->checked);
            }
        }
        y += c->rows[r].h;
    }
}

/* ------------------------------------------------------------------ public */

void xie_pv_init(xie_preview *p, xie_editor *ed, IDWriteFactory *dw)
{
    memset(p, 0, sizeof(*p));
    p->ed = ed;
    p->dw = dw;
    p->content_w = ed && ed->layout_width > 0.0f ? ed->layout_width : 800.0f;
    p->view_h = 600.0f;
    xie_display_init(&p->disp);
}

void xie_pv_free(xie_preview *p)
{
    if (!p) return;
    pv_invalidate_all(p);
    free(p->cache);
    free(p->top);
    xie_display_free(&p->disp);
    memset(p, 0, sizeof(*p));
}

void xie_pv_viewport(xie_preview *p, float w, float h)
{
    if (!p) return;
    p->view_h = h > 0.0f ? h : 600.0f;
    float content = w > 0.0f ? w : 800.0f;
    if (content != p->content_w) {
        p->content_w = content;
        /* Width invalidates layouts and heights, not the display model: the
         * model stays unbuilt while the preview is hidden (ADR-0012). */
        pv_invalidate_all(p);
        pv_tops(p);
        pv_clamp(p);
    }
}

void xie_pv_paint(xie_preview *p, ID2D1RenderTarget *rt, const xie_palette *pal, float ox, float oy)
{
    if (!p || !rt || !pal) return;
    xie_pv_prepare(p);
    if (p->disp.count == 0 || !p->top || p->top_cap <= p->disp.count) return;

    size_t first = 0, last = 0;
    pv_range(p, &first, &last);
    for (size_t i = first; i <= last && i < p->disp.count; i++) {
        pv_draw_block(p, rt, pal, i, ox, oy);
    }
}

void xie_pv_wheel(xie_preview *p, float dy)
{
    if (!p) return;
    pv_ensure(p);
    pv_tops(p);
    p->scroll -= dy * pv_line_h(p) * 1.6f;
    pv_clamp(p);
}

void xie_pv_key(xie_preview *p, UINT vk, int ctrl, int shift)
{
    (void)ctrl;
    (void)shift;
    if (!p) return;
    pv_ensure(p);
    pv_tops(p);
    if (p->disp.count == 0 || !p->top || p->top_cap <= p->disp.count) return;
    float lh = pv_line_h(p);
    float page = p->view_h - 2.0f * lh;
    if (page < lh) page = lh;

    switch (vk) {
    case VK_UP:
        p->scroll -= lh;
        break;
    case VK_DOWN:
        p->scroll += lh;
        break;
    case VK_PRIOR: /* PageUp */
        p->scroll -= page;
        break;
    case VK_NEXT: /* PageDown */
        p->scroll += page;
        break;
    case VK_HOME:
        p->scroll = 0.0f;
        break;
    case VK_END:
        p->scroll = p->top[p->disp.count];
        break;
    default:
        return;
    }
    pv_clamp(p);
}

void xie_pv_view_anchor(xie_preview *p, size_t *block_index, float *frac)
{
    if (block_index) *block_index = 0;
    if (frac) *frac = 0.0f;
    if (!p) return;
    pv_ensure(p);
    pv_tops(p);
    pv_anchor(p, block_index, frac);
}

void xie_pv_set_view_anchor(xie_preview *p, size_t block_index, float frac)
{
    if (!p) return;
    pv_ensure(p);
    pv_tops(p);
    if (p->disp.count == 0 || !p->top || p->top_cap <= p->disp.count) return;
    if (block_index >= p->disp.count) block_index = p->disp.count - 1;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    float h = p->top[block_index + 1] - p->top[block_index];
    p->scroll = p->top[block_index] + h * frac;
    pv_clamp(p);
}

size_t xie_pv_block_count(xie_preview *p)
{
    if (!p) return 0;
    pv_ensure(p);
    return p->disp.count;
}

float xie_pv_block_top(xie_preview *p, size_t index)
{
    if (!p) return 0.0f;
    pv_ensure(p);
    if (index >= p->disp.count) return 0.0f;
    if (pv_measure_block(p, index) == 0 && p->top && p->top_cap > p->disp.count) {
        pv_tops(p);
        return p->top[index];
    }
    return 0.0f;
}

float xie_pv_block_height(xie_preview *p, size_t index)
{
    if (!p) return 0.0f;
    pv_ensure(p);
    if (index >= p->disp.count) return 0.0f;
    if (pv_measure_block(p, index) != 0) return 0.0f;
    return p->cache[index].height;
}

float xie_pv_row_font_size(xie_preview *p, size_t block, size_t row)
{
    if (!p) return 0.0f;
    pv_ensure(p);
    if (block >= p->disp.count) return 0.0f;
    if (pv_measure_block(p, block) != 0) return 0.0f;
    const struct xie_pv_block *c = &p->cache[block];
    if (row >= c->nrows) return 0.0f;
    size_t idx = c->rows[row].first;
    if (idx >= c->nlays) return 0.0f;
    float size = 0.0f;
    if (FAILED(IDWriteTextLayout_GetFontSize(c->lays[idx], 0, &size, NULL))) return 0.0f;
    return size;
}

size_t xie_pv_layout_builds(const xie_preview *p)
{
    return p ? p->layout_builds : 0;
}

void xie_pv_reset_layout_builds(xie_preview *p)
{
    if (p) p->layout_builds = 0;
}

float xie_pv_scroll(const xie_preview *p)
{
    return p ? p->scroll : 0.0f;
}

void xie_pv_set_scroll(xie_preview *p, float scroll)
{
    if (!p) return;
    pv_ensure(p);
    pv_tops(p);
    p->scroll = scroll;
    pv_clamp(p);
}
