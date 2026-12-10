#include "editor.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <psapi.h>

#include "../core/grow.h"
#include "utf8.h"

/* ------------------------------------------------------------------- lines */

static uint32_t fnv1a(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static void line_free(xie_line *l)
{
    if (l->lay) {
        IDWriteTextLayout_Release(l->lay);
        l->lay = NULL;
    }
    free(l->w);
    l->w = NULL;
    l->wlen = 0;
    l->nvis = 0;
    l->nvis_est = 0;
}

static int lines_reserve(xie_editor *e, size_t need)
{
    if (need <= e->lines_cap) return 0;

    size_t old_cap = e->lines_cap;
    if (xie_grow((void **)&e->lines, &e->lines_cap, need, sizeof(xie_line)) != 0) {
        return -1;
    }
    memset(e->lines + old_cap, 0, (e->lines_cap - old_cap) * sizeof(xie_line));
    return 0;
}

/* Re-split the buffer into lines. Lines whose bytes are unchanged keep their
 * layout, so a keystroke only rebuilds the line it touched. */
static void ed_reindex(xie_editor *e)
{
    const char *data = e->buf.data ? e->buf.data : "";
    size_t pos = 0;
    size_t idx = 0;

    for (;;) {
        size_t end = pos;
        while (end < e->buf.len && data[end] != '\n') end++;
        size_t len = end - pos;
        uint32_t h = fnv1a(data + pos, len);

        if (lines_reserve(e, idx + 1) != 0) return;

        xie_line *l = &e->lines[idx];
        if (l->hash != h || l->len != len || (l->lay == NULL && l->w == NULL)) {
            line_free(l);
            l->hash = h;
            l->len = len;
        } else {
            l->len = len;
        }
        l->start = pos;

        idx++;
        if (end >= e->buf.len) break;
        pos = end + 1;
    }

    for (size_t k = idx; k < e->nlines; k++) line_free(&e->lines[k]);
    e->nlines = idx;
    e->blocks_stale = 1;
    e->vis_stale = 1;
    e->revision++;
}

static size_t ed_line_of(const xie_editor *e, size_t byte)
{
    size_t lo = 0, hi = e->nlines ? e->nlines - 1 : 0;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        if (e->lines[mid].start <= byte)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

static const WCHAR *line_text(xie_editor *e, size_t i, UINT32 *out_len)
{
    xie_line *l = &e->lines[i];
    if (!l->w) {
        size_t cap = l->len * 2 + 2;
        l->w = (WCHAR *)malloc(cap * sizeof(WCHAR));
        if (!l->w) {
            *out_len = 0;
            return NULL;
        }
        l->wlen = (UINT32)utf8_to_utf16(e->buf.data + l->start, l->len, l->w, cap);
    }
    *out_len = l->wlen;
    return l->w;
}

/* ------------------------------------------------------------ visual lines */

/* Font size of a text style, in DIPs. Every conservative width bound is a
 * multiple of it, so a heading wraps where a heading would, not where a body
 * line would. The fallback covers a factory with no formats (tests): the body
 * size is 15 of the 24 DIP line box. */
static float ed_style_em(const xie_editor *e, xie_text_style style)
{
    if (style < 0 || style >= XIE_STYLE_COUNT) style = XIE_STYLE_BODY;
    float em = e->style_em[style];
    return em > 0.0f ? em : e->line_h * 0.625f;
}

static IDWriteTextFormat *ed_style_format(const xie_editor *e, xie_text_style style)
{
    if (style < 0 || style >= XIE_STYLE_COUNT || !e->fmt_style[style]) {
        style = XIE_STYLE_BODY;
    }
    return e->fmt_style[style];
}

/* Maximum advance per UTF-16 unit assumed without measuring. 1.25 em is a
 * conservative bound for the style's font; a line under it cannot wrap. */
static float ed_max_advance(const xie_editor *e, xie_text_style style)
{
    return ed_style_em(e, style) * 1.25f;
}

static size_t ed_u16_len(const xie_editor *e, const xie_line *l)
{
    return u16_of_byte(e->buf.data + l->start, l->len, l->len);
}

static int ed_fits_one_line(const xie_editor *e, const xie_line *l)
{
    return (float)ed_u16_len(e, l) * ed_max_advance(e, l->style) <= e->layout_width;
}

/* Estimate for the visual index before a long line is measured. It only drives
 * scroll height, never hit testing, so a rough class width is enough. The
 * widths are body-size constants, scaled by the style's size. */
static int ed_estimate_wraps(const xie_editor *e, const xie_line *l)
{
    float k = ed_style_em(e, l->style) / ed_style_em(e, XIE_STYLE_BODY);
    float width = 0.0f;
    const unsigned char *p = (const unsigned char *)e->buf.data + l->start;
    for (size_t i = 0; i < l->len;) {
        if (p[i] < 0x80) {
            width += 7.0f * k;
            i += 1;
        } else {
            width += 15.0f * k;
            i += (p[i] & 0xE0) == 0xC0 ? 2 : (p[i] & 0xF0) == 0xE0 ? 3 : 4;
        }
    }
    if (e->layout_width <= 0.0f) return 1;
    int n = (int)(width / e->layout_width) + 1;
    return n < 1 ? 1 : n;
}

static int ed_visual_value(xie_editor *e, size_t i)
{
    xie_line *l = &e->lines[i];
    if (l->nvis > 0) return l->nvis;
    if (l->nvis_est <= 0) l->nvis_est = ed_estimate_wraps(e, l);
    return l->nvis_est;
}

static void ed_vis_add(xie_editor *e, size_t i, int delta)
{
    for (size_t k = i + 1; k < e->vis_cap; k += k & (~k + 1)) e->vis_tree[k] += delta;
}

static int ed_vis_prefix(xie_editor *e, size_t count)
{
    int sum = 0;
    for (size_t k = count; k > 0; k -= k & (~k + 1)) sum += e->vis_tree[k];
    return sum;
}

static void ed_vis_ensure(xie_editor *e)
{
    size_t need = e->nlines + 1;
    if (!e->vis_tree || e->vis_cap < need) {
        free(e->vis_tree);
        e->vis_tree = (int *)calloc(need, sizeof(int));
        e->vis_cap = e->vis_tree ? need : 0;
        e->vis_stale = 1;
    }
    if (!e->vis_tree) return;

    if (e->vis_stale) {
        memset(e->vis_tree, 0, e->vis_cap * sizeof(int));
        for (size_t i = 0; i < e->nlines; i++) ed_vis_add(e, i, ed_visual_value(e, i));
        e->vis_stale = 0;
    }
}

static void ed_vis_set(xie_editor *e, size_t i, int nvis)
{
    int old = ed_visual_value(e, i);
    e->lines[i].nvis = nvis;
    e->lines[i].nvis_est = nvis;
    if (e->vis_tree && !e->vis_stale) ed_vis_add(e, i, nvis - old);
}

/* Drop a line's measured visual count after its format changed: the old count
 * belongs to the old font. The estimate for the new style replaces it until
 * the line is measured again. */
static void ed_vis_forget(xie_editor *e, size_t i)
{
    xie_line *l = &e->lines[i];
    int old = ed_visual_value(e, i);
    l->nvis = 0;
    l->nvis_est = 0;
    int now = ed_visual_value(e, i);
    if (e->vis_tree && !e->vis_stale) ed_vis_add(e, i, now - old);
}

/* The block that owns a line. Blocks tile the lines in order, so the core
 * table answers it (xie_block_at_line). */
static xie_text_style ed_style_of_block(const xie_block *b)
{
    if (!b) return XIE_STYLE_BODY;
    if (b->kind == XIE_BLOCK_CODE) return XIE_STYLE_CODE;
    if (b->kind == XIE_BLOCK_HEADING) {
        int level = b->level < 1 ? 1 : b->level > 6 ? 6 : b->level;
        return (xie_text_style)(XIE_STYLE_H1 + level - 1);
    }
    return XIE_STYLE_BODY;
}

/* The composition overlay is a layout of its own, built from the caret line's
 * format, so restyling that line has to rebuild it (defined further down). */
static void ed_build_comp_layout(xie_editor *e);

/* Give a line its block's text style. Returns 1 when the style changed, in
 * which case the cached layout and its visual-line count are stale. */
static int ed_restyle_line(xie_editor *e, size_t i)
{
    if (i >= e->nlines) return 0;
    xie_line *l = &e->lines[i];
    xie_text_style want = ed_style_of_block(xie_block_at_line(&e->blocks, i));
    if (l->style == want) return 0;

    l->style = want;
    if (l->lay) {
        IDWriteTextLayout_Release(l->lay);
        l->lay = NULL;
    }
    ed_vis_forget(e, i);
    if (e->composing && e->comp_line == (int)i) ed_build_comp_layout(e);
    return 1;
}

/* Measure one line: the fit bound proves short lines without a layout; longer
 * lines get a wrap-enabled layout and DWrite's line count. Returns nvis, or 0
 * when nothing could be measured. */
static int ed_measure_wraps(xie_editor *e, size_t i)
{
    xie_line *l = &e->lines[i];
    if (l->nvis > 0) return l->nvis;

    if (ed_fits_one_line(e, l)) {
        ed_vis_set(e, i, 1);
        return 1;
    }
    if (!ed_style_format(e, l->style) || !e->dw) {
        ed_visual_value(e, i);
        return 0;
    }

    UINT32 n = 0;
    const WCHAR *w = line_text(e, i, &n);
    if (!w) return 0;

    float height = e->line_h * ((float)n + 1.0f);
    IDWriteTextLayout *lay = NULL;
    if (FAILED(IDWriteFactory_CreateTextLayout(e->dw, w, n, ed_style_format(e, l->style),
                                               e->layout_width, height, &lay)) ||
        !lay) {
        return 0;
    }

    UINT32 count = 0;
    IDWriteTextLayout_GetLineMetrics(lay, NULL, 0, &count);
    IDWriteTextLayout_Release(lay);
    if (count == 0) count = 1;

    ed_vis_set(e, i, (int)count);
    return (int)count;
}

int xie_ed_visual_measure(xie_editor *e, size_t index)
{
    if (index >= e->nlines) return 0;
    return ed_measure_wraps(e, index);
}

int xie_ed_visual_before(xie_editor *e, size_t index)
{
    if (index > e->nlines) index = e->nlines;
    ed_vis_ensure(e);
    if (!e->vis_tree) return 0;
    return ed_vis_prefix(e, index);
}

size_t xie_ed_visual_line_of(xie_editor *e, int vline)
{
    if (vline < 0) vline = 0;
    ed_vis_ensure(e);
    if (!e->vis_tree || e->nlines == 0) return 0;

    size_t lo = 0, hi = e->nlines;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (ed_vis_prefix(e, mid + 1) > vline)
            hi = mid;
        else
            lo = mid + 1;
    }
    return lo < e->nlines ? lo : e->nlines - 1;
}

/* Top of a logical line in content DIPs: the visual lines before it times the
 * uniform line height. Call after line_layout() so the line's own count is
 * measured, not estimated. */
static float ed_line_top(xie_editor *e, size_t li)
{
    return (float)xie_ed_visual_before(e, li) * e->line_h;
}

/* Top of a logical line in client DIPs: content offset plus the origin, minus
 * the scroll. Decorations and glyphs share it so they cannot drift apart. */
static float ed_line_screen_top(xie_editor *e, size_t li, float oy)
{
    return oy - e->scroll + ed_line_top(e, li);
}

static IDWriteTextLayout *line_layout(xie_editor *e, size_t i)
{
    xie_line *l = &e->lines[i];
    if (l->lay) return l->lay;

    UINT32 n = 0;
    const WCHAR *w = line_text(e, i, &n);
    IDWriteTextFormat *fmt = ed_style_format(e, l->style);
    if (!w || !e->dw || !fmt) return NULL;

    /* Wrap at the viewport width. The max height is the worst case (one
     * character per visual line), so DWrite never clips a wrapped line. */
    float width = e->layout_width > 0.0f ? e->layout_width : 800.0f;
    float height = e->line_h * ((float)n + 1.0f);
    if (SUCCEEDED(IDWriteFactory_CreateTextLayout(e->dw, w, n, fmt, width, height, &l->lay)) &&
        l->lay) {
        e->lines_rebuilt++;

        UINT32 count = 0;
        IDWriteTextLayout_GetLineMetrics(l->lay, NULL, 0, &count);
        ed_vis_set(e, i, count > 0 ? (int)count : 1);
    }
    return l->lay;
}

/* The composition string is spliced into the caret line only. */
static void ed_build_comp_layout(xie_editor *e)
{
    if (e->comp_lay) {
        IDWriteTextLayout_Release(e->comp_lay);
        e->comp_lay = NULL;
    }
    if (!e->composing || e->comp_len == 0 || !e->dw || !e->fmt || e->nlines == 0) return;

    size_t li = ed_line_of(e, e->caret);
    xie_line *l = &e->lines[li];
    IDWriteTextFormat *fmt = ed_style_format(e, l->style);
    if (!fmt) return;
    UINT32 n = 0;
    const WCHAR *w = line_text(e, li, &n);
    if (!w) return;

    UINT32 cu = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, e->caret - l->start);
    size_t total = (size_t)n + e->comp_len;
    WCHAR *tmp = (WCHAR *)malloc((total + 1) * sizeof(WCHAR));
    if (!tmp) return;

    memcpy(tmp, w, cu * sizeof(WCHAR));
    memcpy(tmp + cu, e->comp, e->comp_len * sizeof(WCHAR));
    memcpy(tmp + cu + e->comp_len, w + cu, (n - cu) * sizeof(WCHAR));

    e->comp_line = (int)li;
    float width = e->layout_width > 0.0f ? e->layout_width : 800.0f;
    float height = e->line_h * ((float)total + 1.0f);
    IDWriteFactory_CreateTextLayout(e->dw, tmp, (UINT32)total, fmt, width, height, &e->comp_lay);
    free(tmp);
}

static IDWriteTextLayout *paint_layout(xie_editor *e, size_t i)
{
    if (e->composing && e->comp_lay && e->comp_line == (int)i) return e->comp_lay;
    return line_layout(e, i);
}

/* Measure the line that owns a visual line, plus the line before it: an
 * unmeasured long line above the viewport is the one whose estimate can put
 * the visual line on the wrong side of a boundary. Settle and retry. */
static size_t ed_settle_line(xie_editor *e, int vline)
{
    size_t li = xie_ed_visual_line_of(e, vline);
    for (int iter = 0; iter < 4; iter++) {
        if (li > 0) line_layout(e, li - 1);
        line_layout(e, li);

        size_t again = xie_ed_visual_line_of(e, vline);
        if (again == li) break;
        li = again;
    }
    return li;
}

/* A wrap-enabled copy of a format, optionally with another family, size and
 * weight. Every style copies the body's line spacing and locale, so the line
 * box (and with it the visual-line model) is unchanged (ADR-0011). */
static IDWriteTextFormat *ed_make_style_format(IDWriteFactory *dw, IDWriteTextFormat *base,
                                               const WCHAR *family, float size,
                                               DWRITE_FONT_WEIGHT weight)
{
    if (!dw || !base) return NULL;

    WCHAR base_family[128] = L"";
    UINT32 flen = IDWriteTextFormat_GetFontFamilyNameLength(base);
    if (flen == 0 || flen >= 128 ||
        FAILED(IDWriteTextFormat_GetFontFamilyName(base, base_family, 128))) {
        return NULL;
    }

    WCHAR locale[64] = L"";
    UINT32 llen = IDWriteTextFormat_GetLocaleNameLength(base);
    if (llen == 0 || llen >= 64 || FAILED(IDWriteTextFormat_GetLocaleName(base, locale, 64))) {
        llen = 0;
    }

    IDWriteTextFormat *out = NULL;
    if (FAILED(IDWriteFactory_CreateTextFormat(
            dw, family ? family : base_family, NULL, weight, IDWriteTextFormat_GetFontStyle(base),
            IDWriteTextFormat_GetFontStretch(base), size, llen ? locale : NULL, &out))) {
        return NULL;
    }

    IDWriteTextFormat_SetWordWrapping(out, DWRITE_WORD_WRAPPING_WRAP);

    DWRITE_LINE_SPACING_METHOD method;
    float spacing = 0.0f, baseline = 0.0f;
    if (SUCCEEDED(IDWriteTextFormat_GetLineSpacing(base, &method, &spacing, &baseline))) {
        IDWriteTextFormat_SetLineSpacing(out, method, spacing, baseline);
    }
    return out;
}

/* Build the per-style formats once. Sizes are scales of the body size and stay
 * under 20 DIPs, where the tallest ascender still fits the uniform 24 DIP line
 * box. Every heading level is larger than the body, so "headings have a size"
 * holds for h5 and h6 too; a format that cannot be created falls back to the
 * body family, never to no layout. */
static void ed_build_styles(xie_editor *e)
{
    static const float k_scale[XIE_STYLE_COUNT] = {
        [XIE_STYLE_BODY] = 1.00f, [XIE_STYLE_H1] = 1.33f,   [XIE_STYLE_H2] = 1.27f,
        [XIE_STYLE_H3] = 1.20f,   [XIE_STYLE_H4] = 1.13f,   [XIE_STYLE_H5] = 1.07f,
        [XIE_STYLE_H6] = 1.03f,   [XIE_STYLE_CODE] = 0.90f,
    };
    if (!e->dw || !e->fmt) return;

    float base_size = IDWriteTextFormat_GetFontSize(e->fmt);
    if (base_size <= 0.0f) base_size = 15.0f;
    DWRITE_FONT_WEIGHT base_weight = IDWriteTextFormat_GetFontWeight(e->fmt);

    for (int s = 0; s < XIE_STYLE_COUNT; s++) {
        DWRITE_FONT_WEIGHT weight = base_weight;
        const WCHAR *family = NULL;
        if (s >= XIE_STYLE_H1 && s <= XIE_STYLE_H6) weight = DWRITE_FONT_WEIGHT_BOLD;
        if (s == XIE_STYLE_CODE) family = L"Consolas";

        float size = base_size * k_scale[s];
        e->style_em[s] = size;
        e->fmt_style[s] = ed_make_style_format(e->dw, e->fmt, family, size, weight);
        if (!e->fmt_style[s] && family) {
            e->fmt_style[s] = ed_make_style_format(e->dw, e->fmt, NULL, size, weight);
        }
    }
}

/* ------------------------------------------------------------------- setup */

void xie_ed_init(xie_editor *e, IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    ZeroMemory(e, sizeof(*e));
    xie_buf_init(&e->buf);
    xie_blocks_init(&e->blocks);
    xie_undo_init(&e->undo);
    e->dw = dw;
    e->fmt = fmt;
    e->caret_on = 1;
    e->layout_width = 800.0f;
    e->view_w = 800.0f;
    e->view_h = 600.0f;
    e->pref_x = -1.0f;

    /* One line is one visual line: wrapping is the window's business, not the
     * layout's. Also gives us a constant line height to scroll with. */
    if (fmt) IDWriteTextFormat_SetWordWrapping(fmt, DWRITE_WORD_WRAPPING_NO_WRAP);

    e->line_h = 24.0f;
    if (dw && fmt) {
        IDWriteTextLayout *probe = NULL;
        if (SUCCEEDED(
                IDWriteFactory_CreateTextLayout(dw, L"Ag", 2, fmt, 1000.0f, 100.0f, &probe))) {
            DWRITE_TEXT_METRICS tm;
            if (SUCCEEDED(IDWriteTextLayout_GetMetrics(probe, &tm)) && tm.height > 0.0f) {
                e->line_h = tm.height;
            }
            IDWriteTextLayout_Release(probe);
        }
    }

    ed_build_styles(e);
    ed_reindex(e);
}

void xie_ed_free(xie_editor *e)
{
    for (size_t i = 0; i < e->nlines; i++) line_free(&e->lines[i]);
    free(e->lines);
    e->lines = NULL;
    e->nlines = 0;
    e->lines_cap = 0;
    if (e->comp_lay) {
        IDWriteTextLayout_Release(e->comp_lay);
        e->comp_lay = NULL;
    }
    for (int s = 0; s < XIE_STYLE_COUNT; s++) {
        if (e->fmt_style[s]) {
            IDWriteTextFormat_Release(e->fmt_style[s]);
            e->fmt_style[s] = NULL;
        }
    }
    free(e->vis_tree);
    e->vis_tree = NULL;
    e->vis_cap = 0;
    xie_blocks_free(&e->blocks);
    xie_undo_free(&e->undo);
    xie_buf_free(&e->buf);
}

void xie_ed_set_text(xie_editor *e, const char *utf8, size_t n)
{
    xie_buf_set(&e->buf, utf8, n);
    e->caret = 0;
    e->anchor = 0;
    e->scroll = 0;
    e->pref_x = -1.0f;
    e->composing = 0;
    e->comp_len = 0;
    xie_undo_reset(&e->undo); /* another text, another history */
    ed_reindex(e);
}

const char *xie_ed_text(const xie_editor *e, size_t *len)
{
    if (len) *len = e->buf.len;
    return e->buf.data ? e->buf.data : "";
}

void xie_ed_viewport(xie_editor *e, float w, float h)
{
    e->view_w = w;
    e->view_h = h;

    /* The wrap width changed: every measured visual-line count is for the old
     * width. The caret stays a byte offset; only layout geometry is redone. */
    if (w > 0.0f && w != e->layout_width) {
        e->layout_width = w;
        for (size_t i = 0; i < e->nlines; i++) {
            if (e->lines[i].lay) {
                IDWriteTextLayout_Release(e->lines[i].lay);
                e->lines[i].lay = NULL;
            }
            e->lines[i].nvis = 0;
            e->lines[i].nvis_est = 0;
        }
        if (e->comp_lay) {
            IDWriteTextLayout_Release(e->comp_lay);
            e->comp_lay = NULL;
        }
        if (e->composing) ed_build_comp_layout(e);
        e->vis_stale = 1;
    }
}

/* Keep the scroll inside [0, content height - viewport height]. Three callers
 * (caret follow, wheel, block anchor) need exactly this. */
static void ed_clamp_scroll(xie_editor *e)
{
    float total = (float)xie_ed_visual_before(e, e->nlines) * e->line_h;
    float max_scroll = total - e->view_h;
    if (max_scroll < 0.0f) max_scroll = 0.0f;
    if (e->scroll > max_scroll) e->scroll = max_scroll;
    if (e->scroll < 0.0f) e->scroll = 0.0f;
}

/* The viewport top as (block index, fraction into that block's height). The
 * preview keeps the same pair, so a toggle copies one to the other (ADR-0012).
 * Unmeasured wrapped lines contribute estimates, but both views use the same
 * block boundaries, which is the alignment contract. */
void xie_ed_view_anchor(xie_editor *e, size_t *block_index, float *frac)
{
    if (block_index) *block_index = 0;
    if (frac) *frac = 0.0f;

    size_t nblocks = xie_ed_block_count(e);
    if (e->nlines == 0 || nblocks == 0) return;

    int vline = (int)(e->scroll / e->line_h);
    if (vline < 0) vline = 0;
    size_t li = ed_settle_line(e, vline);
    const xie_block *b = xie_block_at_line(&e->blocks, li);
    if (!b) return;

    size_t index = (size_t)(b - e->blocks.items);
    float top = ed_line_top(e, b->first_line);
    float bottom = ed_line_top(e, b->last_line + 1);
    float f = 0.0f;
    if (bottom > top) f = (e->scroll - top) / (bottom - top);
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;

    if (block_index) *block_index = index;
    if (frac) *frac = f;
}

void xie_ed_set_view_anchor(xie_editor *e, size_t block_index, float frac)
{
    size_t nblocks = xie_ed_block_count(e);
    if (nblocks == 0 || block_index >= nblocks) return;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;

    const xie_block *b = &e->blocks.items[block_index];
    float top = ed_line_top(e, b->first_line);
    float bottom = ed_line_top(e, b->last_line + 1);
    e->scroll = top + (bottom - top) * frac;
    ed_clamp_scroll(e);
}

IDWriteTextFormat *xie_ed_format(const xie_editor *e, xie_text_style style)
{
    if (!e) return NULL;
    return ed_style_format(e, style);
}

/* ------------------------------------------------------------------- caret */

static void sel_range(const xie_editor *e, size_t *a, size_t *b)
{
    *a = e->anchor < e->caret ? e->anchor : e->caret;
    *b = e->anchor < e->caret ? e->caret : e->anchor;
}

/* Paint draws the highlight whenever the buffer holds a selection. A live IME
 * composition is an overlay on the caret line, not a reason to hide what the
 * commit will replace. */
static int ed_has_selection(const xie_editor *e)
{
    size_t a = 0, b = 0;
    sel_range(e, &a, &b);
    return b > a;
}

void xie_ed_caret_metrics(xie_editor *e, float *x, float *y, float *height)
{
    *x = 0.0f;
    *y = 0.0f;
    *height = e->line_h;

    if (e->nlines == 0) return;

    size_t li = ed_line_of(e, e->caret);
    xie_line *l = &e->lines[li];
    IDWriteTextLayout *lay = paint_layout(e, li);

    float top = ed_line_top(e, li);
    *y = top;
    if (!lay) return;

    UINT32 cu = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, e->caret - l->start);

    DWRITE_HIT_TEST_METRICS m;
    float px = 0.0f, py = 0.0f;
    if (SUCCEEDED(IDWriteTextLayout_HitTestTextPosition(lay, cu, FALSE, &px, &py, &m))) {
        *x = px;
        *y = top + py;
        if (m.height > 0.0f) *height = m.height;
    }
}

void xie_ed_composition_point(xie_editor *e, UINT32 char_pos, float *x, float *y, float *height)
{
    *x = 0.0f;
    *y = 0.0f;
    *height = e->line_h;

    if (e->nlines == 0) return;
    size_t li = ed_line_of(e, e->caret);
    IDWriteTextLayout *lay = e->comp_lay ? e->comp_lay : line_layout(e, li);
    float top = ed_line_top(e, li);
    *y = top;
    if (!lay) return;

    xie_line *l = &e->lines[li];
    UINT32 cu = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, e->caret - l->start);
    cu += char_pos;

    DWRITE_HIT_TEST_METRICS m;
    float px = 0.0f, py = 0.0f;
    if (SUCCEEDED(IDWriteTextLayout_HitTestTextPosition(lay, cu, FALSE, &px, &py, &m))) {
        *x = px;
        *y = top + py;
        *height = m.height > 0.0f ? m.height : e->line_h;
    }
}

static void ed_sync_pref_x(xie_editor *e)
{
    float x, y, h;
    xie_ed_caret_metrics(e, &x, &y, &h);
    e->pref_x = x;
}

static void ed_ensure_caret_visible(xie_editor *e)
{
    float x, y, h;
    xie_ed_caret_metrics(e, &x, &y, &h);

    if (y < e->scroll) e->scroll = y;
    if (y + h > e->scroll + e->view_h) e->scroll = y + h - e->view_h;

    ed_clamp_scroll(e);
}

static void ed_set_caret(xie_editor *e, size_t pos, int extend)
{
    if (pos > e->buf.len) pos = e->buf.len;
    e->caret = pos;
    if (!extend) e->anchor = pos;
    ed_ensure_caret_visible(e);
}

/* ------------------------------------------------------------------ edit ops */

/* Wall clock for the undo merge window. GetTickCount64 is monotonic, so a
 * backwards jump cannot split or merge an action by accident, and it is cheap
 * enough to read once per keystroke. */
static unsigned long long ed_now_ms(void)
{
    return (unsigned long long)GetTickCount64();
}

/* Apply a text change to the buffer and the caret, without touching the
 * history. Undo and redo use this; user edits go through ed_replace_range,
 * which records first. */
static void ed_mutate(xie_editor *e, size_t a, size_t b, const char *s, size_t n)
{
    if (b > a) xie_buf_delete(&e->buf, a, b - a);
    if (n) xie_buf_insert(&e->buf, a, s, n);
    e->caret = a + n;
    e->anchor = e->caret;
    e->pref_x = -1.0f;
    ed_reindex(e);
    if (e->composing) ed_build_comp_layout(e);
    ed_ensure_caret_visible(e);
}

/* Every user edit comes through here, so every edit is in the history. Record
 * before mutating: the bytes being removed still exist in the buffer, and the
 * history copies them. */
static void ed_replace_range(xie_editor *e, size_t a, size_t b, const char *s, size_t n)
{
    if (b > e->buf.len) b = e->buf.len;
    if (a > b) a = b;
    xie_undo_record(&e->undo, a, e->buf.data ? e->buf.data + a : NULL, b - a, s, n, ed_now_ms());
    ed_mutate(e, a, b, s, n);
}

/* One history step: apply the patch to the buffer, then put the caret where the
 * change is instead of at the document start (acceptance criterion 4). */
static int ed_history_step(xie_editor *e, int redo)
{
    if (e->composing) return 0; /* the composition string owns the caret */

    size_t caret = 0;
    if (xie_undo_apply(&e->undo, &e->buf, redo, &caret) != 0) return 0;

    e->caret = caret;
    e->anchor = caret;
    e->pref_x = -1.0f;
    ed_reindex(e);
    ed_ensure_caret_visible(e);
    return 1;
}

int xie_ed_undo(xie_editor *e)
{
    return ed_history_step(e, 0);
}

int xie_ed_redo(xie_editor *e)
{
    return ed_history_step(e, 1);
}

int xie_ed_clean(const xie_editor *e)
{
    return xie_undo_clean(&e->undo);
}

void xie_ed_mark_saved(xie_editor *e)
{
    xie_undo_mark_saved(&e->undo);
}

void xie_ed_break_undo(xie_editor *e)
{
    xie_undo_break(&e->undo);
}

void xie_ed_undo_depth(const xie_editor *e, size_t *undoable, size_t *redoable)
{
    xie_undo_depth(&e->undo, undoable, redoable);
}

static void ed_replace_selection(xie_editor *e, const char *s, size_t n)
{
    size_t a, b;
    sel_range(e, &a, &b);
    ed_replace_range(e, a, b, s, n);
}

static size_t ed_prev_cp(const xie_editor *e, size_t pos)
{
    if (pos == 0) return 0;
    size_t lb = xie_buf_line_begin(&e->buf, pos);
    size_t i = lb, prev = lb;
    while (i < pos) {
        prev = i;
        i += seq_len(e->buf.data, e->buf.len, i);
    }
    return prev;
}

static size_t ed_next_cp(const xie_editor *e, size_t pos)
{
    if (pos >= e->buf.len) return e->buf.len;
    size_t i = pos + seq_len(e->buf.data, e->buf.len, pos);
    return i > e->buf.len ? e->buf.len : i;
}

static int is_space_byte(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static size_t ed_prev_word(const xie_editor *e, size_t pos)
{
    while (pos > 0) {
        size_t p = ed_prev_cp(e, pos);
        if (!is_space_byte((unsigned char)e->buf.data[p])) break;
        pos = p;
    }
    while (pos > 0) {
        size_t p = ed_prev_cp(e, pos);
        if (is_space_byte((unsigned char)e->buf.data[p])) break;
        pos = p;
    }
    return pos;
}

static size_t ed_next_word(const xie_editor *e, size_t pos)
{
    while (pos < e->buf.len && is_space_byte((unsigned char)e->buf.data[pos]))
        pos = ed_next_cp(e, pos);
    while (pos < e->buf.len && !is_space_byte((unsigned char)e->buf.data[pos]))
        pos = ed_next_cp(e, pos);
    return pos;
}

/* ---------------------------------------------------------------- clipboard */

static void ed_copy_selection(xie_editor *e, int cut)
{
    size_t a, b;
    sel_range(e, &a, &b);
    if (b <= a) return;

    size_t cap = (b - a) * 2 + 2;
    WCHAR *w = (WCHAR *)malloc(cap * sizeof(WCHAR));
    if (!w) return;
    size_t wn = utf8_to_utf16(e->buf.data + a, b - a, w, cap);

    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (wn + 1) * sizeof(WCHAR));
    if (mem && OpenClipboard(NULL)) {
        EmptyClipboard();
        WCHAR *dst = (WCHAR *)GlobalLock(mem);
        if (dst) {
            memcpy(dst, w, wn * sizeof(WCHAR));
            dst[wn] = 0;
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        }
        CloseClipboard();
    } else if (mem) {
        GlobalFree(mem);
    }
    free(w);

    if (cut) ed_replace_range(e, a, b, "", 0);
}

static void ed_paste(xie_editor *e)
{
    if (!OpenClipboard(NULL)) return;

    /* Copy the text out and close the clipboard before touching the document:
     * the buffer edit below can allocate and reindex, and nothing should hold
     * the clipboard open across that. */
    char *utf8 = NULL;
    size_t n = 0;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const WCHAR *src = (const WCHAR *)GlobalLock(h);
        if (src) {
            size_t wn = wcslen(src);
            size_t cap = wn * 4 + 4;
            utf8 = (char *)malloc(cap);
            if (utf8) n = utf16_to_utf8(src, wn, utf8, cap);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (!utf8) return;

    /* The clipboard's convention is CRLF and the buffer's is \n (ADR-0008).
     * Folding here is what keeps a paste from putting a CR into the buffer and
     * making the next save write \r\r\n. */
    xie_buffer tmp;
    xie_buf_init(&tmp);
    xie_buf_set(&tmp, utf8, n);
    xie_buf_normalize_eol(&tmp);
    /* The clipboard is one unit: undo removes the whole pasted block, and
     * typing after it is not folded into the paste. */
    xie_undo_break(&e->undo);
    ed_replace_selection(e, tmp.data ? tmp.data : "", tmp.len);
    xie_undo_break(&e->undo);
    xie_buf_free(&tmp);
    free(utf8);
}

/* --------------------------------------------------------------------- keys */

void xie_ed_key(xie_editor *e, UINT vk, int ctrl, int shift)
{
    if (e->composing) return;

    size_t a, b;
    sel_range(e, &a, &b);

    switch (vk) {
    case VK_LEFT:
        if (!shift && b > a)
            ed_set_caret(e, a, 0);
        else
            ed_set_caret(e, ctrl ? ed_prev_word(e, e->caret) : ed_prev_cp(e, e->caret), shift);
        ed_sync_pref_x(e);
        return;

    case VK_RIGHT:
        if (!shift && b > a)
            ed_set_caret(e, b, 0);
        else
            ed_set_caret(e, ctrl ? ed_next_word(e, e->caret) : ed_next_cp(e, e->caret), shift);
        ed_sync_pref_x(e);
        return;

    case VK_UP:
    case VK_DOWN: {
        if (e->nlines == 0) return;
        if (e->pref_x < 0.0f) ed_sync_pref_x(e);

        size_t li = ed_line_of(e, e->caret);
        IDWriteTextLayout *lay = line_layout(e, li);
        if (!lay) return;

        xie_line *l = &e->lines[li];
        UINT32 cu = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, e->caret - l->start);
        DWRITE_HIT_TEST_METRICS cm;
        float cx = 0.0f, cy = 0.0f;
        if (FAILED(IDWriteTextLayout_HitTestTextPosition(lay, cu, FALSE, &cx, &cy, &cm))) return;

        int local_vis = (int)(cy / e->line_h + 0.5f);
        int vline = xie_ed_visual_before(e, li) + local_vis;
        int total = xie_ed_visual_before(e, e->nlines);
        int target = vk == VK_UP ? vline - 1 : vline + 1;
        if (target < 0 || target >= total) return;

        size_t tli = ed_settle_line(e, target);
        IDWriteTextLayout *tlay = line_layout(e, tli);
        if (!tlay) return;

        float top = ed_line_top(e, tli);
        float local_y = (float)target * e->line_h - top + 0.5f;
        BOOL trail = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS m;
        if (SUCCEEDED(
                IDWriteTextLayout_HitTestPoint(tlay, e->pref_x, local_y, &trail, &inside, &m))) {
            UINT32 ncu = m.textPosition + (trail ? m.length : 0);
            xie_line *tl = &e->lines[tli];
            size_t off = byte_of_u16(e->buf.data + tl->start, tl->len, ncu);
            ed_set_caret(e, tl->start + off, shift);
        }
        return;
    }

    case VK_HOME:
        ed_set_caret(e, xie_buf_line_begin(&e->buf, e->caret), shift);
        ed_sync_pref_x(e);
        return;

    case VK_END:
        ed_set_caret(e, xie_buf_line_end(&e->buf, e->caret), shift);
        ed_sync_pref_x(e);
        return;

    case VK_BACK:
        if (b > a)
            ed_replace_range(e, a, b, "", 0);
        else
            ed_replace_range(e, ed_prev_cp(e, e->caret), e->caret, "", 0);
        return;

    case VK_DELETE:
        if (b > a)
            ed_replace_range(e, a, b, "", 0);
        else
            ed_replace_range(e, e->caret, ed_next_cp(e, e->caret), "", 0);
        return;

    case 'A':
        if (ctrl) {
            e->anchor = 0;
            e->caret = e->buf.len;
            e->pref_x = -1.0f;
            ed_ensure_caret_visible(e);
        }
        return;

    case 'C':
        if (ctrl) ed_copy_selection(e, 0);
        return;

    case 'X':
        if (ctrl) ed_copy_selection(e, 1);
        return;

    case 'V':
        if (ctrl) ed_paste(e);
        return;

    default:
        return;
    }
}

void xie_ed_char(xie_editor *e, WCHAR ch)
{
    if (e->composing) return;

    if (ch == L'\r') ch = L'\n';

    /* WM_CHAR also delivers control codes: Backspace (0x08), Ctrl+A (0x01),
     * Ctrl+C/V/X (0x03/0x16/0x18), Esc (0x1B). Those are commands, not text —
     * inserting them replaced the selection, which read as "Ctrl+A clears the
     * screen" and "Ctrl+C cuts". */
    if ((ch < 0x20 && ch != L'\n' && ch != L'\t') || ch == 0x7F) return;

    if (ch >= 0xD800 && ch <= 0xDBFF) {
        e->pending_high = ch;
        return;
    }

    WCHAR pair[2];
    UINT32 n = 1;
    pair[0] = ch;

    if (ch >= 0xDC00 && ch <= 0xDFFF) {
        if (!e->pending_high) return;
        pair[0] = e->pending_high;
        pair[1] = ch;
        n = 2;
        e->pending_high = 0;
    }

    char utf8[8];
    size_t len = utf16_to_utf8(pair, n, utf8, sizeof(utf8));
    ed_replace_selection(e, utf8, len);
}

void xie_ed_click(xie_editor *e, float x, float y, float ox, float oy, int extend)
{
    if (e->composing || e->nlines == 0) return;

    float ly = y - oy + e->scroll;
    if (ly < 0.0f) ly = 0.0f;

    int vline = (int)(ly / e->line_h);
    size_t li = ed_settle_line(e, vline);
    IDWriteTextLayout *lay = line_layout(e, li);
    if (!lay) return;

    xie_line *l = &e->lines[li];
    float top = ed_line_top(e, li);
    float local_y = ly - top;
    int nvis = l->nvis > 0 ? l->nvis : 1;
    float line_bottom = (float)nvis * e->line_h;
    if (local_y < 0.0f) local_y = 0.0f;
    if (local_y > line_bottom - 1.0f) local_y = line_bottom - 1.0f;

    e->pref_x = x - ox;
    BOOL trail = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m;
    if (FAILED(IDWriteTextLayout_HitTestPoint(lay, x - ox, local_y + 0.5f, &trail, &inside, &m))) {
        return;
    }

    UINT32 cu = m.textPosition + (trail ? m.length : 0);
    size_t off = byte_of_u16(e->buf.data + l->start, l->len, cu);
    ed_set_caret(e, l->start + off, extend);
}

void xie_ed_wheel(xie_editor *e, float dy)
{
    e->scroll -= dy * e->line_h * 1.6f;
    ed_clamp_scroll(e);
}

void xie_ed_caret_to(xie_editor *e, size_t offset)
{
    if (!e) return;
    ed_set_caret(e, offset, 0);
    ed_sync_pref_x(e);
}

void xie_ed_blink(xie_editor *e)
{
    e->caret_on = !e->caret_on;
}

/* ---------------------------------------------------------------------- IME */

void xie_ed_ime_start(xie_editor *e)
{
    e->composing = 1;
    e->comp_len = 0;
    ed_build_comp_layout(e);
}

void xie_ed_ime_compose(xie_editor *e, const WCHAR *s, UINT32 n)
{
    if (n == 0) {
        e->composing = 0;
        e->comp_len = 0;
        ed_build_comp_layout(e);
        return;
    }
    if (n > XIE_COMP_MAX) n = XIE_COMP_MAX;
    memcpy(e->comp, s, n * sizeof(WCHAR));
    e->comp_len = n;
    e->composing = 1;
    ed_build_comp_layout(e);
    ed_ensure_caret_visible(e);
}

void xie_ed_ime_result(xie_editor *e, const WCHAR *s, UINT32 n)
{
    char *utf8 = (char *)malloc((size_t)n * 4 + 4);
    if (utf8) {
        size_t bytes = utf16_to_utf8(s, n, utf8, (size_t)n * 4 + 4);
        e->composing = 0;
        e->comp_len = 0;
        /* What was committed is one action: undo takes the whole word back,
         * not half of it, and does not take the ASCII typed before it. */
        xie_undo_break(&e->undo);
        ed_replace_selection(e, utf8, bytes);
        xie_undo_break(&e->undo);
        ed_build_comp_layout(e);
        free(utf8);
    }
}

int xie_ed_composing(const xie_editor *e)
{
    return e->composing;
}

/* -------------------------------------------------------------------- paint */

static int g_paint_sel_rects;

int xie_ed_last_sel_rects(void)
{
    return g_paint_sel_rects;
}

size_t xie_ed_line_count(const xie_editor *e)
{
    return e->nlines;
}

size_t xie_ed_block_count(xie_editor *e)
{
    if (e->blocks_stale) {
        if (xie_blocks_build(&e->blocks, e->buf.data, e->buf.len) == 0) {
            e->blocks_stale = 0;
        }
        /* On failure the table stays marked stale: an empty table is never
         * reported as current. */
    }
    return e->blocks.count;
}

const xie_block *xie_ed_block_at(xie_editor *e, size_t index)
{
    if (xie_ed_block_count(e) <= index) return NULL;
    return &e->blocks.items[index];
}

const xie_blocks *xie_ed_blocks(xie_editor *e)
{
    (void)xie_ed_block_count(e);
    return &e->blocks;
}

xie_text_style xie_ed_line_style(xie_editor *e, size_t index)
{
    if (index >= e->nlines) return XIE_STYLE_BODY;

    /* A stale table cannot say which block the line is in. This accessor is the
     * same resolution paint uses, so it rebuilds the table (test seam only;
     * the keystroke path never gets here). */
    (void)xie_ed_block_count(e);
    ed_restyle_line(e, index);
    return e->lines[index].style;
}

float xie_ed_line_font_size(xie_editor *e, size_t index)
{
    if (index >= e->nlines || !e->lines[index].lay) return 0.0f;
    float size = 0.0f;
    if (FAILED(IDWriteTextLayout_GetFontSize(e->lines[index].lay, 0, &size, NULL))) return 0.0f;
    return size;
}

size_t xie_ed_lines_rebuilt(const xie_editor *e)
{
    return e->lines_rebuilt;
}

void xie_ed_reset_lines_rebuilt(xie_editor *e)
{
    e->lines_rebuilt = 0;
}

/* Line range the viewport covers, inclusive and clamped. Paint and the bench
 * seam both walk it, so "what is on screen" has exactly one definition. */
static void ed_visible_lines(xie_editor *e, int *first, int *last)
{
    int total = xie_ed_visual_before(e, e->nlines);
    if (total < 1) total = 1;

    int vf = (int)(e->scroll / e->line_h);
    if (vf < 0) vf = 0;
    if (vf > total) vf = total;

    int vl = (int)((e->scroll + e->view_h) / e->line_h) + 1;
    if (vl > total) vl = total;

    *first = (int)ed_settle_line(e, vf);
    *last = (int)ed_settle_line(e, vl);
}

/* Resolve the text style of every line the viewport touches, then settle the
 * range again: a format change can change a wrapped line's visual count.
 * Styling never walks the document — only the lines on screen (ticket #6,
 * AC3), so the block table is the only whole-document pass and paint already
 * pays for it. */
static void ed_restyle_visible(xie_editor *e, int *first, int *last)
{
    for (int iter = 0; iter < 3; iter++) {
        ed_visible_lines(e, first, last);
        int changed = 0;
        for (int li = *first; li <= *last; li++) changed |= ed_restyle_line(e, (size_t)li);
        if (!changed) break;
    }
    ed_visible_lines(e, first, last);
}

size_t xie_ed_prepare_view(xie_editor *e)
{
    size_t before = e->lines_rebuilt;

    /* The same walk paint does, so the bench cannot drift from the renderer.
     * The block table comes first: it decides each line's text style. */
    size_t nblocks = xie_ed_block_count(e);
    int first, last;
    ed_restyle_visible(e, &first, &last);

    /* Visible lines are measured here; their real counts can move the visual
     * range, so take the range once more before trusting it. */
    for (int li = first; li <= last; li++) line_layout(e, (size_t)li);
    ed_visible_lines(e, &first, &last);

    size_t bi = 0;
    while (bi < nblocks && (int)e->blocks.items[bi].last_line < first) bi++;
    for (; bi < nblocks; bi++) {
        const xie_block *blk = &e->blocks.items[bi];
        if ((int)blk->first_line > last) break;
        int hi = last < (int)blk->last_line ? last : (int)blk->last_line;
        int lo = first > (int)blk->first_line ? first : (int)blk->first_line;
        for (int li = lo; li <= hi; li++) line_layout(e, (size_t)li);
    }
    return e->lines_rebuilt - before;
}

void xie_ed_line_span(const xie_editor *e, size_t index, size_t *start, size_t *len)
{
    if (index < e->nlines) {
        *start = e->lines[index].start;
        *len = e->lines[index].len;
    } else {
        *start = 0;
        *len = 0;
    }
}

/* One selection range in layout coordinates; `rt` may be NULL to only count.
 * A wrapped line returns one rect per visual line, so the buffer is sized by
 * the caller instead of a fixed 64. */
static int ed_hit_range(IDWriteTextLayout *lay, UINT32 start, UINT32 len, float ox, float top,
                        int max_rects, ID2D1RenderTarget *rt, ID2D1SolidColorBrush *sel)
{
    if (len == 0) return 0;
    if (max_rects < 2) max_rects = 2;

    DWRITE_HIT_TEST_METRICS *rects =
        (DWRITE_HIT_TEST_METRICS *)malloc((size_t)max_rects * sizeof(*rects));
    if (!rects) return 0;

    UINT32 got = 0;
    HRESULT hr = IDWriteTextLayout_HitTestTextRange(lay, start, len, ox, top, rects,
                                                    (UINT32)max_rects, &got);
    int n = 0;
    if (SUCCEEDED(hr)) {
        n = (int)got;
        if (rt) {
            for (UINT32 k = 0; k < got; k++) {
                D2D1_RECT_F r;
                r.left = rects[k].left;
                r.top = rects[k].top;
                r.right = rects[k].left + rects[k].width;
                r.bottom = rects[k].top + rects[k].height;
                ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)sel);
            }
        }
    }
    free(rects);
    return n;
}

/* Selection rects for one line; `rt` may be NULL to only count them. */
static int ed_line_sel_rects(xie_editor *e, size_t i, size_t a, size_t b, float ox, float top,
                             ID2D1RenderTarget *rt, ID2D1SolidColorBrush *sel)
{
    xie_line *l = &e->lines[i];
    size_t line_end = l->start + l->len;
    if (line_end <= a || l->start >= b) return 0;

    size_t lo = a > l->start ? a : l->start;
    size_t hi = b < line_end ? b : line_end;
    if (hi <= lo) return 0;

    IDWriteTextLayout *lay = paint_layout(e, i);
    if (!lay) return 0;

    int max_rects = (l->nvis > 0 ? l->nvis : 1) + 16;
    UINT32 ua = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, lo - l->start);
    UINT32 ub = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, hi - l->start);

    /* A composing caret line is drawn from comp_lay, with the composition
     * spliced in at the caret. Map the base-text offsets through that splice so
     * the highlight stays on the glyphs it selects; a selection that spans the
     * caret becomes two runs with the composition between them. */
    if (e->composing && e->comp_lay && e->comp_line == (int)i && e->comp_len > 0) {
        size_t caret = e->caret;
        if (caret < l->start) caret = l->start;
        if (caret > line_end) caret = line_end;
        UINT32 cu = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, caret - l->start);

        if (ub <= cu) return ed_hit_range(lay, ua, ub - ua, ox, top, max_rects, rt, sel);
        if (ua >= cu) {
            return ed_hit_range(lay, ua + e->comp_len, ub - ua, ox, top, max_rects, rt, sel);
        }

        int total = ed_hit_range(lay, ua, cu - ua, ox, top, max_rects, rt, sel);
        total += ed_hit_range(lay, cu + e->comp_len, ub - cu, ox, top, max_rects, rt, sel);
        return total;
    }

    return ed_hit_range(lay, ua, ub - ua, ox, top, max_rects, rt, sel);
}

int xie_ed_sel_rects_for_view(xie_editor *e)
{
    if (e->nlines == 0 || !ed_has_selection(e)) return 0;

    size_t a = 0, b = 0;
    sel_range(e, &a, &b);

    int first, last;
    ed_visible_lines(e, &first, &last);
    for (int i = first; i <= last; i++) line_layout(e, (size_t)i);
    ed_visible_lines(e, &first, &last);

    int total = 0;
    for (int i = first; i <= last; i++) {
        line_layout(e, (size_t)i);
        total += ed_line_sel_rects(e, (size_t)i, a, b, 0.0f, ed_line_top(e, (size_t)i), NULL, NULL);
    }
    return total;
}

/* Width a decoration spans: the content width, which is the wrap width. */
static float ed_content_width(const xie_editor *e)
{
    return e->layout_width > 0.0f ? e->layout_width : e->view_w;
}

/* Bottom of a logical line in content DIPs: visual lines before it plus its
 * own, times the uniform line height. */
static float ed_line_bottom(xie_editor *e, size_t li)
{
    xie_line *l = &e->lines[li];
    int nvis = l->nvis > 0 ? l->nvis : 1;
    return ed_line_top(e, li) + (float)nvis * e->line_h;
}

/* Bottom edge of a line in client DIPs; see ed_line_screen_top. */
static float ed_line_screen_bottom(xie_editor *e, size_t li, float oy)
{
    return ed_line_screen_top(e, li, oy) + (ed_line_bottom(e, li) - ed_line_top(e, li));
}

/* A block-sized decoration (code background, quote bar) behind the visible
 * lines [lo, hi]. Edges outside the viewport are clipped by the target. */
static void ed_fill_block(xie_editor *e, ID2D1RenderTarget *rt, ID2D1Brush *brush, int lo, int hi,
                          float x0, float x1, float ox, float oy)
{
    if (!brush) return;
    D2D1_RECT_F r;
    r.left = ox + x0;
    r.right = ox + x1;
    r.top = ed_line_screen_top(e, (size_t)lo, oy);
    r.bottom = ed_line_screen_bottom(e, (size_t)hi, oy);
    ID2D1RenderTarget_FillRectangle(rt, &r, brush);
}

/* Thematic break: a thin rule across the content at the middle of its line.
 * The source "---" stays on top of it, drawn in the muted colour. */
static void ed_draw_rule(xie_editor *e, ID2D1RenderTarget *rt, ID2D1Brush *brush, int line,
                         float ox, float oy)
{
    if (!brush) return;
    float top = ed_line_screen_top(e, (size_t)line, oy) + e->line_h * 0.5f - 1.0f;
    D2D1_RECT_F r;
    r.left = ox;
    r.right = ox + ed_content_width(e);
    r.top = top;
    r.bottom = top + 2.0f;
    ID2D1RenderTarget_FillRectangle(rt, &r, brush);
}

/* One line's selection, text and composition underline. The text brush comes
 * from the block kind; the marker effect is set around the draw call so a
 * cached layout never holds a brush from a dead render target. */
static void draw_line(xie_editor *e, ID2D1RenderTarget *rt, const xie_palette *pal,
                      const xie_block *blk, size_t i, size_t a, size_t b, int has_sel, float ox,
                      float oy)
{
    xie_line *l = &e->lines[i];
    IDWriteTextLayout *lay = paint_layout(e, i);
    float top = ed_line_screen_top(e, i, oy);

    if (has_sel) {
        g_paint_sel_rects += ed_line_sel_rects(e, i, a, b, ox, top, rt, pal->sel);
    }

    if (lay) {
        int muted = blk->kind == XIE_BLOCK_QUOTE || blk->kind == XIE_BLOCK_HR;
        int comp_line = e->composing && e->comp_lay && e->comp_line == (int)i;

        /* Only a list line's own marker is accent-coloured. The marker is ASCII
         * (indent then "-" / "1."), so its byte length is its UTF-16 length. */
        size_t marker = 0;
        if (blk->kind == XIE_BLOCK_LIST && !comp_line) {
            marker = xie_list_marker_len(e->buf.data + l->start, l->len);
        }
        DWRITE_TEXT_RANGE range;
        range.startPosition = 0;
        range.length = (UINT32)marker;
        if (marker && pal->accent) {
            IDWriteTextLayout_SetDrawingEffect(lay, (IUnknown *)pal->accent, range);
        }

        D2D1_POINT_2F at;
        at.x = ox;
        at.y = top;
        ID2D1RenderTarget_DrawTextLayout(rt, at, lay,
                                         (ID2D1Brush *)(muted ? pal->muted : pal->text),
                                         D2D1_DRAW_TEXT_OPTIONS_NONE);

        if (marker && pal->accent) {
            IDWriteTextLayout_SetDrawingEffect(lay, NULL, range);
        }
    }

    if (e->composing && e->comp_lay && e->comp_line == (int)i && e->comp_len > 0) {
        UINT32 cu = (UINT32)u16_of_byte(e->buf.data + l->start, l->len, e->caret - l->start);
        DWRITE_HIT_TEST_METRICS rects[8];
        UINT32 got = 0;
        if (SUCCEEDED(IDWriteTextLayout_HitTestTextRange(e->comp_lay, cu, e->comp_len, ox, top,
                                                         rects, 8, &got))) {
            for (UINT32 k = 0; k < got; k++) {
                D2D1_RECT_F r;
                r.left = rects[k].left;
                r.top = rects[k].top + rects[k].height - 2.0f;
                r.right = rects[k].left + rects[k].width;
                r.bottom = rects[k].top + rects[k].height;
                ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)pal->accent);
            }
        }
    }
}

void xie_ed_paint(xie_editor *e, ID2D1RenderTarget *rt, const xie_palette *pal, float ox, float oy)
{
    g_paint_sel_rects = 0;
    if (e->nlines == 0 || !pal) return;

    size_t a = 0, b = 0;
    sel_range(e, &a, &b);
    int has_sel = ed_has_selection(e);

    /* The block table decides each line's format, so it is built before any
     * layout is requested; only the viewport's lines are then restyled. */
    size_t nblocks = xie_ed_block_count(e);
    int first, last;
    ed_restyle_visible(e, &first, &last);
    for (int li = first; li <= last; li++) line_layout(e, (size_t)li);
    ed_visible_lines(e, &first, &last);

    /* Walk blocks, not lines: only blocks intersecting the viewport are laid
     * out and drawn. This is the "块 + 行" render path (T3). */
    size_t bi = 0;
    while (bi < nblocks && (int)e->blocks.items[bi].last_line < first) bi++;

    for (; bi < nblocks; bi++) {
        const xie_block *blk = &e->blocks.items[bi];
        if ((int)blk->first_line > last) break;

        int lo = first > (int)blk->first_line ? first : (int)blk->first_line;
        int hi = last < (int)blk->last_line ? last : (int)blk->last_line;

        /* Block decorations first: their lines draw on top of them. */
        switch (blk->kind) {
        case XIE_BLOCK_CODE:
            ed_fill_block(e, rt, (ID2D1Brush *)pal->code_bg, lo, hi, -8.0f,
                          ed_content_width(e) + 8.0f, ox, oy);
            break;
        case XIE_BLOCK_QUOTE:
            ed_fill_block(e, rt, (ID2D1Brush *)pal->muted, lo, hi, -14.0f, -10.0f, ox, oy);
            break;
        case XIE_BLOCK_HR:
            ed_draw_rule(e, rt, (ID2D1Brush *)pal->rule, lo, ox, oy);
            break;
        default:
            break;
        }

        for (int li = lo; li <= hi; li++) {
            draw_line(e, rt, pal, blk, (size_t)li, a, b, has_sel, ox, oy);
        }
    }

    if (e->caret_on) {
        float cx, cy, ch;
        xie_ed_caret_metrics(e, &cx, &cy, &ch);
        D2D1_RECT_F r;
        r.left = ox + cx;
        r.top = oy - e->scroll + cy;
        r.right = r.left + 1.5f;
        r.bottom = r.top + ch;
        ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)pal->accent);
    }
}
/* ----------------------------------------------------------------- selftest */

int xie_ed_selftest(void)
{
    xie_buffer b;
    xie_buf_init(&b);
    int rc = 0;

    const char *sample = "a\xE4\xB8\xAD\xF0\x9F\x98\x80"
                         "b";
    const size_t sample_len = 1 + 3 + 4 + 1;

    if (xie_buf_set(&b, sample, sample_len) != 0) rc = 1;
    if (b.len != sample_len) rc = 1;

    if (u16_of_byte(b.data, b.len, sample_len) != 5) rc = 1;
    if (u16_of_byte(b.data, b.len, 1) != 1) rc = 1;
    if (byte_of_u16(b.data, b.len, 5) != sample_len) rc = 1;

    if (xie_buf_insert(&b, 1, "XY", 2) != 0) rc = 1;
    if (b.len != sample_len + 2) rc = 1;
    if (memcmp(b.data, "aXY", 3) != 0) rc = 1;

    if (xie_buf_delete(&b, 1, 2) != 0) rc = 1;
    if (b.len != sample_len) rc = 1;
    if (memcmp(b.data, sample, sample_len) != 0) rc = 1;

    if (xie_buf_line_begin(&b, 3) != 0) rc = 1;
    if (xie_buf_line_end(&b, 0) != sample_len) rc = 1;

    xie_buf_free(&b);
    return rc;
}

/* -------------------------------------------------------------------- bench */

static double ed_now_us(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000000.0 / (double)f.QuadPart;
}

int xie_ed_bench(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    FILE *f = fopen("bench.txt", "w");
    if (!f) return 1;

    int rc = 0;
    int rows = 0;

    static const char line[] = "\xe8\xbf\x99\xe6\x98\xaf\xe4\xb8\x80\xe8\xa1\x8c\xe7\x94\xa8"
                               "\xe4\xba\x8e\xe5\x8e\x8b\xe6\xb5\x8b\xe7\x9a\x84\xe4\xb8\xad"
                               "\xe6\x96\x87\xe6\x96\x87\xe6\x9c\xac mixed ascii text 123.\n";
    const size_t line_len = sizeof(line) - 1;
    const size_t sizes[] = {1000, 5000, 20000, 100000};

    fprintf(f, "%8s %11s %11s %11s %11s\n", "chars", "keystroke", "reindex", "line layout",
            "caret");

    for (int s = 0; s < 4; s++) {
        size_t target = sizes[s];
        size_t cap = target + line_len + 1;
        char *text = (char *)malloc(cap);
        if (!text) {
            /* A missing row is a failure: the gate reads the exit code. */
            rc = 1;
            break;
        }

        size_t n = 0;
        while (n < target) {
            size_t copy = line_len;
            if (n + copy > target) copy = target - n;
            memcpy(text + n, line, copy);
            n += copy;
        }
        text[n] = '\0';

        xie_editor e;
        xie_ed_init(&e, dw, fmt);
        xie_ed_set_text(&e, text, n);
        xie_ed_viewport(&e, 900.0f, 600.0f);
        e.caret = e.buf.len;
        e.anchor = e.caret;
        xie_ed_char(&e, L'a');
        ed_ensure_caret_visible(&e);

        double t0, t1;

        t0 = ed_now_us();
        for (int i = 0; i < 20; i++) ed_reindex(&e);
        t1 = ed_now_us();
        double reindex_us = (t1 - t0) / 20.0;

        t0 = ed_now_us();
        for (int i = 0; i < 200; i++) {
            size_t li = ed_line_of(&e, e.caret);
            if (e.lines[li].lay) {
                IDWriteTextLayout_Release(e.lines[li].lay);
                e.lines[li].lay = NULL;
            }
            line_layout(&e, li);
            DWRITE_TEXT_METRICS tm;
            IDWriteTextLayout_GetMetrics(e.lines[li].lay, &tm);
        }
        t1 = ed_now_us();
        double line_us = (t1 - t0) / 200.0;

        t0 = ed_now_us();
        for (int i = 0; i < 500; i++) {
            float x, y, h;
            xie_ed_caret_metrics(&e, &x, &y, &h);
        }
        t1 = ed_now_us();
        double caret_us = (t1 - t0) / 500.0;

        /* The budget compares one number, and a single 100-key run moves with
         * scheduling noise by ~10%; report the best of three, like the 1 MB
         * open benchmark. Each run appends 100 chars (0.1% at 100k), which
         * does not move the measurement. */
        double key_us = 1e9;
        for (int run = 0; run < 3; run++) {
            t0 = ed_now_us();
            for (int i = 0; i < 100; i++) xie_ed_char(&e, L'a');
            t1 = ed_now_us();
            double us = (t1 - t0) / 100.0;
            if (us < key_us) key_us = us;
        }

        fprintf(f, "%8zu %10.1f %11.2f %11.1f %11.2f\n", n, key_us, reindex_us, line_us, caret_us);
        rows++;

        /* SPEC §3: a keystroke at 100k chars is budgeted at 2000 us. The
         * budget lives here so `bench-check` fails by exit code and check.ps1
         * stays orchestration (AGENTS). */
        if (target == 100000 && key_us > 2000.0) rc = 1;

        xie_ed_free(&e);
        free(text);
    }

    if (rows != 4) rc = 1;
    if (ferror(f)) rc = 1;
    if (fclose(f) != 0) rc = 1;
    return rc;
}

/* ------------------------------------------------------------------ IME soak */

/* SPEC §3's Chinese-IME row has parts a headless harness can honestly own:
 * composition never reaches the buffer until commit, the per-character candidate
 * anchor advances with the composition, and ten minutes of continuous
 * composing / committing / cancelling neither crashes nor leaks. The real
 * Microsoft Pinyin candidate window still needs a human (test/manual.md). */
static double ed_soak_now_ms(void)
{
    return ed_now_us() / 1000.0;
}

static int ed_process_private_bytes(unsigned long long *out)
{
    PROCESS_MEMORY_COUNTERS_EX counters;
    ZeroMemory(&counters, sizeof(counters));
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&counters,
                              sizeof(counters))) {
        return -1;
    }
    *out = (unsigned long long)counters.PrivateUsage;
    return 0;
}

static unsigned long long ed_handle_count(void)
{
    DWORD n = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &n) ? (unsigned long long)n : 0;
}

int xie_ed_ime_soak(double seconds, IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    /* A few hundred lines in the block kinds, so the composition is laid out
     * on headings, lists and quotes as well as paragraphs. The Chinese text
     * arrives through the commit path, like a real IME result. */
    static const char seed_unit[] = "# heading\n"
                                    "\n"
                                    "paragraph with words and numbers 0123456789\n"
                                    "\n"
                                    "- item one\n"
                                    "- item two\n"
                                    "\n"
                                    "> quoted line\n"
                                    "\n";
    const size_t unit_len = sizeof(seed_unit) - 1;
    const size_t target = 8192;
    char *seed = (char *)malloc(target + unit_len + 1);
    if (!seed) return 2;
    size_t seed_len = 0;
    while (seed_len + unit_len <= target) {
        memcpy(seed + seed_len, seed_unit, unit_len);
        seed_len += unit_len;
    }

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, seed, seed_len);
    xie_ed_viewport(&ed, 700.0f, 400.0f);

    static const WCHAR *const words[] = {L"\u4E2D\u6587", L"\u8F93\u5165", L"\u6D4B\u8BD5",
                                         L"\u597D"};
    const unsigned long long leak_budget = 8ull * 1024ull * 1024ull;

    double start = ed_soak_now_ms();
    double last_reset = start;
    double next_sample = start;
    unsigned long long baseline = 0, peak = 0;
    unsigned long long handles_before = ed_handle_count();
    unsigned long long handles_warm = handles_before;
    unsigned long long cycles = 0, commits = 0, cancels = 0, resets = 0;
    unsigned int rng = 0x2545F491u ^ (unsigned int)GetCurrentProcessId();
    int rc = 0;

    for (;;) {
        double now = ed_soak_now_ms();
        if (now - start >= seconds * 1000.0) break;

        /* Keep the document bounded: committing for ten minutes would
         * otherwise make the buffer (and the history) grow with time and hide
         * a leak. Reset between cycles, never while composing. */
        if (now - last_reset >= 2000.0) {
            xie_ed_set_text(&ed, seed, seed_len);
            xie_ed_viewport(&ed, 700.0f, 400.0f);
            last_reset = now;
            resets++;
        }

        unsigned int x = rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng = x;

        size_t nlines = xie_ed_line_count(&ed);
        if (nlines == 0) {
            printf("ime soak FAIL: the editor lost its lines\n");
            rc = 1;
            break;
        }
        size_t start_offset = 0, line_len = 0;
        xie_ed_line_span(&ed, (size_t)(x >> 8) % nlines, &start_offset, &line_len);
        ed.caret = ed.anchor = start_offset; /* a line start is a code point boundary */
        ed.pref_x = -1.0f;
        if (x & 1) xie_ed_wheel(&ed, (x & 2) ? 1.0f : -1.0f);
        xie_ed_prepare_view(&ed);

        size_t before_len = ed.buf.len;
        unsigned int before_fp = fnv1a(ed.buf.data ? ed.buf.data : "", ed.buf.len);

        xie_ed_ime_start(&ed);
        if (!xie_ed_composing(&ed)) {
            printf("ime soak FAIL: composition did not start\n");
            rc = 1;
            break;
        }

        UINT32 ncomp = 1 + (x >> 8) % 8;
        WCHAR comp[8];
        for (UINT32 k = 0; k < ncomp; k++) comp[k] = (WCHAR)(L'a' + ((x >> ((k * 3) % 16)) % 26));

        int bad = 0;
        const char *why = "";
        float bad_x = 0.0f, bad_y = 0.0f, bad_h = 0.0f;
        UINT32 bad_at = 0, bad_k = 0;
        for (UINT32 k = 1; k <= ncomp && !bad; k++) {
            xie_ed_ime_compose(&ed, comp, k);
            if (!xie_ed_composing(&ed)) {
                bad = 1;
                why = "composition ended early";
                bad_k = k;
            }
            if (!bad && ed.buf.len != before_len) {
                bad = 1;
                why = "composition changed the buffer length";
                bad_k = k;
            }
            if (!bad && fnv1a(ed.buf.data ? ed.buf.data : "", ed.buf.len) != before_fp) {
                bad = 1;
                why = "composition changed the buffer";
                bad_k = k;
            }
            /* The candidate anchor the IME asks for is per character
             * (IMR_QUERYCHARPOSITION, ADR-0005): x must advance with the
             * composition and stay finite. A layout that silently failed
             * would leave every anchor at 0, which is what this catches. */
            float first_x = 0.0f, prev_x = 0.0f;
            for (UINT32 at = 0; at <= k && !bad; at++) {
                float px = 0.0f, py = 0.0f, ph = 0.0f;
                xie_ed_composition_point(&ed, at, &px, &py, &ph);
                if (!(px >= -2.0f && px <= 5000.0f) || !(py >= -64.0f && py <= 100000.0f) ||
                    !(ph > 0.0f && ph <= 200.0f)) {
                    bad = 1;
                    why = "composition geometry is out of range";
                    bad_at = at;
                    bad_k = k;
                    bad_x = px;
                    bad_y = py;
                    bad_h = ph;
                } else if (at == 0) {
                    first_x = px;
                } else if (px < prev_x - 0.5f) {
                    bad = 1;
                    why = "composition anchor moves backwards";
                    bad_at = at;
                    bad_k = k;
                    bad_x = px;
                }
                prev_x = px;
            }
            if (!bad && k >= 2 && prev_x <= first_x) {
                bad = 1;
                why = "composition anchor does not advance with the string";
                bad_at = k;
                bad_k = k;
                bad_x = prev_x;
            }
        }
        if (bad) {
            printf("ime soak FAIL: %s at cycle %llu (k=%u at=%u x=%.2f y=%.2f h=%.2f)\n", why,
                   cycles, bad_k, bad_at, bad_x, bad_y, bad_h);
            rc = 1;
            break;
        }

        if (x & 1) {
            const WCHAR *word = words[(x >> 4) % (sizeof(words) / sizeof(words[0]))];
            UINT32 wlen = (UINT32)wcslen(word);
            xie_ed_ime_result(&ed, word, wlen);
            if (xie_ed_composing(&ed) || ed.buf.len <= before_len) {
                printf("ime soak FAIL: result did not commit\n");
                rc = 1;
                break;
            }
            commits++;
        } else {
            xie_ed_ime_compose(&ed, NULL, 0);
            if (xie_ed_composing(&ed) || ed.buf.len != before_len) {
                printf("ime soak FAIL: cancel changed the buffer\n");
                rc = 1;
                break;
            }
            cancels++;
        }

        if ((x & 7) == 0) xie_ed_prepare_view(&ed);
        if ((x & 15) == 0) xie_ed_undo(&ed);
        if ((x & 31) == 0) xie_ed_redo(&ed);
        cycles++;

        if (ed_soak_now_ms() >= next_sample) {
            unsigned long long bytes = 0;
            if (ed_process_private_bytes(&bytes) != 0) {
                printf("ime soak FAIL: could not read process memory\n");
                rc = 1;
                break;
            }
            if (now - start >= 3000.0) {
                if (baseline == 0) {
                    baseline = bytes;
                    handles_warm = ed_handle_count();
                }
                if (bytes > peak) peak = bytes;
            }
            next_sample = ed_soak_now_ms() + 250.0;
        }
    }

    if (xie_ed_composing(&ed)) xie_ed_ime_compose(&ed, NULL, 0);

    double elapsed = (ed_soak_now_ms() - start) / 1000.0;
    unsigned long long handles_after = ed_handle_count();

    if (rc == 0) {
        if (baseline == 0 || peak == 0) {
            printf("ime soak FAIL: the run was too short to sample memory after warm-up\n");
            rc = 1;
        } else if (peak - baseline > leak_budget) {
            rc = 1;
        } else if (handles_after > handles_warm + 4) {
            rc = 1;
        }
    }

    if (rc == 0) {
        printf("ime soak: %.1f s, %llu cycles (%llu commits, %llu cancels, %llu resets)\n", elapsed,
               cycles, commits, cancels, resets);
        printf("ime soak: private baseline %.1f MB, peak %.1f MB; handles %llu -> %llu\n",
               (double)baseline / (1024.0 * 1024.0), (double)peak / (1024.0 * 1024.0),
               handles_before, handles_after);
        printf("ime soak OK\n");
    } else {
        printf(
            "ime soak FAIL: %.1f s, %llu cycles, private %.1f -> %.1f MB, handles %llu -> %llu\n",
            elapsed, cycles, (double)baseline / (1024.0 * 1024.0), (double)peak / (1024.0 * 1024.0),
            handles_before, handles_after);
    }

    xie_ed_free(&ed);
    free(seed);
    return rc;
}
