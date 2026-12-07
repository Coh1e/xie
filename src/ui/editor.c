#include "editor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---------------------------------------------------------------- utf8/utf16 */

static size_t seq_len(const char *s, size_t n, size_t i)
{
    unsigned char c = (unsigned char)s[i];
    size_t l;
    if (c < 0x80) l = 1;
    else if ((c & 0xE0) == 0xC0) l = 2;
    else if ((c & 0xF0) == 0xE0) l = 3;
    else if ((c & 0xF8) == 0xF0) l = 4;
    else l = 1;
    if (i + l > n) l = 1;
    return l;
}

static size_t u16_of_byte(const char *s, size_t n, size_t off)
{
    size_t i = 0, u = 0;
    if (off > n) off = n;
    while (i < off) {
        size_t l = seq_len(s, n, i);
        u += (l == 4) ? 2u : 1u;
        i += l;
    }
    return u;
}

static size_t byte_of_u16(const char *s, size_t n, size_t u16idx)
{
    size_t i = 0, u = 0;
    while (i < n && u < u16idx) {
        size_t l = seq_len(s, n, i);
        u += (l == 4) ? 2u : 1u;
        i += l;
    }
    return i;
}

static size_t utf8_to_utf16(const char *s, size_t n, WCHAR *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        size_t l = seq_len(s, n, i);
        unsigned int cp;
        if (l == 1) cp = c;
        else if (l == 2) cp = ((unsigned)(c & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3Fu);
        else if (l == 3) cp = ((unsigned)(c & 0x0F) << 12) |
                              (((unsigned char)s[i + 1] & 0x3Fu) << 6) |
                              ((unsigned char)s[i + 2] & 0x3Fu);
        else cp = ((unsigned)(c & 0x07) << 18) |
                  (((unsigned char)s[i + 1] & 0x3Fu) << 12) |
                  (((unsigned char)s[i + 2] & 0x3Fu) << 6) |
                  ((unsigned char)s[i + 3] & 0x3Fu);

        if (cp >= 0x10000u) {
            if (o + 2 > cap) break;
            cp -= 0x10000u;
            out[o++] = (WCHAR)(0xD800u + (cp >> 10));
            out[o++] = (WCHAR)(0xDC00u + (cp & 0x3FFu));
        } else {
            if (o + 1 > cap) break;
            out[o++] = (WCHAR)cp;
        }
        i += l;
    }
    return o;
}

static size_t utf16_to_utf8(const WCHAR *w, size_t n, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned int cp = w[i++];
        if (cp >= 0xD800u && cp <= 0xDBFFu && i < n &&
            w[i] >= 0xDC00u && w[i] <= 0xDFFFu) {
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (w[i] - 0xDC00u);
            i++;
        }
        unsigned char b[4];
        size_t l;
        if (cp < 0x80u) { b[0] = (unsigned char)cp; l = 1; }
        else if (cp < 0x800u) {
            b[0] = (unsigned char)(0xC0u | (cp >> 6));
            b[1] = (unsigned char)(0x80u | (cp & 0x3Fu));
            l = 2;
        } else if (cp < 0x10000u) {
            b[0] = (unsigned char)(0xE0u | (cp >> 12));
            b[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            b[2] = (unsigned char)(0x80u | (cp & 0x3Fu));
            l = 3;
        } else {
            b[0] = (unsigned char)(0xF0u | (cp >> 18));
            b[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
            b[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            b[3] = (unsigned char)(0x80u | (cp & 0x3Fu));
            l = 4;
        }
        if (o + l > cap) break;
        memcpy(out + o, b, l);
        o += l;
    }
    return o;
}

/* -------------------------------------------------------------------- layout */

void xie_ed_init(xie_editor *e, IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    ZeroMemory(e, sizeof(*e));
    xie_buf_init(&e->buf);
    e->dw = dw;
    e->fmt = fmt;
    e->caret_on = 1;
    e->layout_width = 800.0f;
    e->view_w = 800.0f;
    e->view_h = 600.0f;
    e->pref_x = -1.0f;
}

void xie_ed_free(xie_editor *e)
{
    if (e->layout) { IDWriteTextLayout_Release(e->layout); e->layout = NULL; }
    free(e->u16);
    e->u16 = NULL;
    xie_buf_free(&e->buf);
}

void xie_ed_set_text(xie_editor *e, const char *utf8, size_t n)
{
    xie_buf_set(&e->buf, utf8, n);
    e->caret = 0;
    e->anchor = 0;
    e->scroll = 0;
    e->pref_x = -1.0f;
    e->dirty = 1;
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
}

static void ed_rebuild_layout(xie_editor *e)
{
    if (!e->dw || !e->fmt) return;

    size_t need = e->buf.len * 2 + 8;
    if (need + XIE_COMP_MAX + 8 > e->u16_cap) {
        size_t cap = need + XIE_COMP_MAX + 8;
        WCHAR *p = (WCHAR *)realloc(e->u16, cap * sizeof(WCHAR));
        if (!p) return;
        e->u16 = p;
        e->u16_cap = cap;
    }
    if (!e->u16) return;

    e->u16_len = utf8_to_utf16(e->buf.data ? e->buf.data : "", e->buf.len,
                               e->u16, e->u16_cap);

    const WCHAR *text = e->u16;
    UINT32 tlen = (UINT32)e->u16_len;
    WCHAR *tmp = NULL;

    if (e->composing && e->comp_len > 0) {
        size_t cu = u16_of_byte(e->buf.data, e->buf.len, e->caret);
        size_t total = e->u16_len + e->comp_len;
        tmp = (WCHAR *)malloc((total + 1) * sizeof(WCHAR));
        if (tmp) {
            memcpy(tmp, e->u16, cu * sizeof(WCHAR));
            memcpy(tmp + cu, e->comp, e->comp_len * sizeof(WCHAR));
            memcpy(tmp + cu + e->comp_len, e->u16 + cu,
                   (e->u16_len - cu) * sizeof(WCHAR));
            text = tmp;
            tlen = (UINT32)total;
        }
    }

    if (e->layout) { IDWriteTextLayout_Release(e->layout); e->layout = NULL; }

    float w = e->layout_width > 1.0f ? e->layout_width : 600.0f;
    IDWriteFactory_CreateTextLayout(e->dw, text, tlen, e->fmt, w, 1000000.0f,
                                    &e->layout);
    free(tmp);
    e->dirty = 0;
}

void xie_ed_caret_metrics(xie_editor *e, float *x, float *y, float *height)
{
    *x = 0.0f;
    *y = 0.0f;
    *height = 16.0f;
    if (e->dirty || !e->layout) ed_rebuild_layout(e);
    if (!e->layout) return;

    size_t cu = u16_of_byte(e->buf.data, e->buf.len, e->caret);
    if (e->composing) cu += e->comp_len;

    DWRITE_HIT_TEST_METRICS m;
    float px = 0.0f, py = 0.0f;
    if (SUCCEEDED(IDWriteTextLayout_HitTestTextPosition(e->layout, (UINT32)cu,
                                                       FALSE, &px, &py, &m))) {
        *x = px;
        *y = py;
        *height = m.height;
    }
}

void xie_ed_composition_point(xie_editor *e, UINT32 char_pos,
                              float *x, float *y, float *height)
{
    *x = 0.0f;
    *y = 0.0f;
    *height = 16.0f;
    if (e->dirty || !e->layout) ed_rebuild_layout(e);
    if (!e->layout) return;

    size_t cu = u16_of_byte(e->buf.data, e->buf.len, e->caret) + char_pos;

    DWRITE_HIT_TEST_METRICS m;
    float px = 0.0f, py = 0.0f;
    if (SUCCEEDED(IDWriteTextLayout_HitTestTextPosition(e->layout, (UINT32)cu,
                                                        FALSE, &px, &py, &m))) {
        *x = px;
        *y = py;
        *height = m.height;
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

    float total = e->view_h;
    if (e->layout) {
        DWRITE_TEXT_METRICS tm;
        if (SUCCEEDED(IDWriteTextLayout_GetMetrics(e->layout, &tm))) total = tm.height;
    }

    if (y < e->scroll) e->scroll = y;
    if (y + h > e->scroll + e->view_h) e->scroll = y + h - e->view_h;

    float max_scroll = total - e->view_h;
    if (max_scroll < 0.0f) max_scroll = 0.0f;
    if (e->scroll > max_scroll) e->scroll = max_scroll;
    if (e->scroll < 0.0f) e->scroll = 0.0f;
}

/* ------------------------------------------------------------------ selection */

static void ed_sel_range(const xie_editor *e, size_t *a, size_t *b)
{
    *a = e->anchor < e->caret ? e->anchor : e->caret;
    *b = e->anchor < e->caret ? e->caret : e->anchor;
}

static void ed_set_caret(xie_editor *e, size_t pos, int extend)
{
    if (pos > e->buf.len) pos = e->buf.len;
    e->caret = pos;
    if (!extend) e->anchor = pos;
    ed_ensure_caret_visible(e);
}

static void ed_replace_range(xie_editor *e, size_t a, size_t b, const char *s, size_t n)
{
    if (b > a) xie_buf_delete(&e->buf, a, b - a);
    if (n) xie_buf_insert(&e->buf, a, s, n);
    e->caret = a + n;
    e->anchor = e->caret;
    e->pref_x = -1.0f; /* column preference is stale after an edit */
    e->dirty = 1;
    ed_ensure_caret_visible(e);
}

static void ed_replace_selection(xie_editor *e, const char *s, size_t n)
{
    size_t a, b;
    ed_sel_range(e, &a, &b);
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
    ed_sel_range(e, &a, &b);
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
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const WCHAR *src = (const WCHAR *)GlobalLock(h);
        if (src) {
            size_t wn = wcslen(src);
            size_t cap = wn * 4 + 4;
            char *utf8 = (char *)malloc(cap);
            if (utf8) {
                size_t n = utf16_to_utf8(src, wn, utf8, cap);
                ed_replace_selection(e, utf8, n);
                free(utf8);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

/* --------------------------------------------------------------------- keys */

void xie_ed_key(xie_editor *e, UINT vk, int ctrl, int shift)
{
    if (e->composing) return;

    size_t a, b;
    ed_sel_range(e, &a, &b);
    float cx, cy, ch;

    switch (vk) {
    case VK_LEFT:
        if (!shift && b > a) ed_set_caret(e, a, 0);
        else ed_set_caret(e, ctrl ? ed_prev_word(e, e->caret) : ed_prev_cp(e, e->caret), shift);
        ed_sync_pref_x(e);
        return;

    case VK_RIGHT:
        if (!shift && b > a) ed_set_caret(e, b, 0);
        else ed_set_caret(e, ctrl ? ed_next_word(e, e->caret) : ed_next_cp(e, e->caret), shift);
        ed_sync_pref_x(e);
        return;

    case VK_UP:
    case VK_DOWN: {
        if (e->dirty || !e->layout) ed_rebuild_layout(e);
        if (!e->layout) return;
        if (e->pref_x < 0.0f) ed_sync_pref_x(e);
        xie_ed_caret_metrics(e, &cx, &cy, &ch);
        if (vk == VK_UP) cy -= ch; else cy += ch;
        BOOL trail = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS m;
        if (SUCCEEDED(IDWriteTextLayout_HitTestPoint(e->layout, e->pref_x, cy,
                                                     &trail, &inside, &m))) {
            size_t cu = m.textPosition + (trail ? m.length : 0);
            ed_set_caret(e, byte_of_u16(e->buf.data, e->buf.len, cu), shift);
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
        if (b > a) ed_replace_range(e, a, b, "", 0);
        else ed_replace_range(e, ed_prev_cp(e, e->caret), e->caret, "", 0);
        return;

    case VK_DELETE:
        if (b > a) ed_replace_range(e, a, b, "", 0);
        else ed_replace_range(e, e->caret, ed_next_cp(e, e->caret), "", 0);
        return;

    case 'A':
        if (ctrl) {
            e->anchor = 0;
            e->caret = e->buf.len;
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
    if (e->composing) return;
    if (e->dirty || !e->layout) ed_rebuild_layout(e);
    if (!e->layout) return;

    BOOL trail = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m;
    if (FAILED(IDWriteTextLayout_HitTestPoint(e->layout, x - ox,
                                              y - oy + e->scroll,
                                              &trail, &inside, &m))) return;

    size_t cu = m.textPosition + (trail ? m.length : 0);
    ed_set_caret(e, byte_of_u16(e->buf.data, e->buf.len, cu), extend);
    e->pref_x = x - ox;
}

void xie_ed_wheel(xie_editor *e, float dy)
{
    float total = e->view_h;
    if (e->layout) {
        DWRITE_TEXT_METRICS tm;
        if (SUCCEEDED(IDWriteTextLayout_GetMetrics(e->layout, &tm))) total = tm.height;
    }
    e->scroll -= dy * 40.0f;
    float max_scroll = total - e->view_h;
    if (max_scroll < 0.0f) max_scroll = 0.0f;
    if (e->scroll > max_scroll) e->scroll = max_scroll;
    if (e->scroll < 0.0f) e->scroll = 0.0f;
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
    e->dirty = 1;
}

void xie_ed_ime_compose(xie_editor *e, const WCHAR *s, UINT32 n)
{
    if (n == 0) {
        /* Empty composition string means the IME withdrew it. */
        e->composing = 0;
        e->comp_len = 0;
        e->dirty = 1;
        return;
    }
    if (n > XIE_COMP_MAX) n = XIE_COMP_MAX;
    memcpy(e->comp, s, n * sizeof(WCHAR));
    e->comp_len = n;
    e->composing = 1;
    e->dirty = 1;
    ed_ensure_caret_visible(e);
}

void xie_ed_ime_result(xie_editor *e, const WCHAR *s, UINT32 n)
{
    char *utf8 = (char *)malloc((size_t)n * 4 + 4);
    if (utf8) {
        size_t bytes = utf16_to_utf8(s, n, utf8, (size_t)n * 4 + 4);
        e->composing = 0;
        e->comp_len = 0;
        ed_replace_selection(e, utf8, bytes);
        free(utf8);
    }
}

int xie_ed_composing(const xie_editor *e)
{
    return e->composing;
}

/* -------------------------------------------------------------------- paint */

/* Highlight only what the viewport can show: clamp the selection to the
 * visible character range first, so one HitTestTextRange call is always
 * enough no matter how much text is selected. */
static int g_paint_sel_rects;

int xie_ed_last_sel_rects(void)
{
    return g_paint_sel_rects;
}

static void ed_paint_selection(xie_editor *e, ID2D1RenderTarget *rt,
                               ID2D1SolidColorBrush *sel, float ox, float top)
{
    g_paint_sel_rects = 0;

    size_t a, b;
    ed_sel_range(e, &a, &b);
    if (b <= a || e->composing) return;

    UINT32 ua = (UINT32)u16_of_byte(e->buf.data, e->buf.len, a);
    UINT32 ub = (UINT32)u16_of_byte(e->buf.data, e->buf.len, b);

    BOOL trail = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS hm;

    if (SUCCEEDED(IDWriteTextLayout_HitTestPoint(e->layout, 1.0f, e->scroll,
                                                 &trail, &inside, &hm))) {
        if (hm.textPosition > ua) ua = hm.textPosition;
    }
    if (SUCCEEDED(IDWriteTextLayout_HitTestPoint(e->layout, 1.0f,
                                                 e->scroll + e->view_h,
                                                 &trail, &inside, &hm))) {
        UINT32 vis_end = hm.textPosition + hm.length;
        if (vis_end < ub) ub = vis_end;
    }
    if (ub <= ua) return;

    enum { MAX_RECTS = 512 };
    DWRITE_HIT_TEST_METRICS rects[MAX_RECTS];
    UINT32 got = 0;
    if (FAILED(IDWriteTextLayout_HitTestTextRange(e->layout, ua, ub - ua, ox, top,
                                                  rects, MAX_RECTS, &got))) {
        return;
    }

    for (UINT32 i = 0; i < got; i++) {
        D2D1_RECT_F r;
        r.left = rects[i].left;
        r.top = rects[i].top;
        r.right = rects[i].left + rects[i].width;
        r.bottom = rects[i].top + rects[i].height;
        ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)sel);
        g_paint_sel_rects++;
    }
}

void xie_ed_paint(xie_editor *e, ID2D1RenderTarget *rt,
                 ID2D1SolidColorBrush *text,
                 ID2D1SolidColorBrush *sel,
                 ID2D1SolidColorBrush *accent,
                 float ox, float oy)
{
    if (e->dirty || !e->layout) ed_rebuild_layout(e);
    if (!e->layout) return;

    float top = oy - e->scroll;

    ed_paint_selection(e, rt, sel, ox, top);

    D2D1_POINT_2F at;
    at.x = ox;
    at.y = top;
    ID2D1RenderTarget_DrawTextLayout(rt, at, e->layout, (ID2D1Brush *)text,
                                     D2D1_DRAW_TEXT_OPTIONS_NONE);

    if (e->composing && e->comp_len > 0) {
        size_t cu = u16_of_byte(e->buf.data, e->buf.len, e->caret);
        UINT32 got = 0;
        DWRITE_HIT_TEST_METRICS rects[8];
        if (SUCCEEDED(IDWriteTextLayout_HitTestTextRange(e->layout, (UINT32)cu,
                                                         e->comp_len, ox, top,
                                                         rects, 8, &got))) {
            for (UINT32 i = 0; i < got; i++) {
                D2D1_RECT_F r;
                r.left = rects[i].left;
                r.top = rects[i].top + rects[i].height - 2.0f;
                r.right = rects[i].left + rects[i].width;
                r.bottom = rects[i].top + rects[i].height;
                ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)accent);
            }
        }
    }

    if (e->caret_on) {
        float cx, cy, ch;
        xie_ed_caret_metrics(e, &cx, &cy, &ch);
        D2D1_RECT_F r;
        r.left = ox + cx;
        r.top = top + cy;
        r.right = r.left + 1.5f;
        r.bottom = r.top + ch;
        ID2D1RenderTarget_FillRectangle(rt, &r, (ID2D1Brush *)accent);
    }
}

/* ----------------------------------------------------------------- selftest */

static double ed_now_us(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000000.0 / (double)f.QuadPart;
}

/* Breakdown of where a keystroke's time goes, at several document sizes. */
void xie_ed_bench(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    FILE *f = fopen("bench.txt", "w");
    if (!f) return;

    static const char line[] =
        "\xe8\xbf\x99\xe6\x98\xaf\xe4\xb8\x80\xe8\xa1\x8c\xe7\x94\xa8"
        "\xe4\xba\x8e\xe5\x8e\x8b\xe6\xb5\x8b\xe7\x9a\x84\xe4\xb8\xad"
        "\xe6\x96\x87\xe6\x96\x87\xe6\x9c\xac mixed ascii text 123.\n";
    const size_t line_len = sizeof(line) - 1;
    const size_t sizes[] = {1000, 5000, 20000, 100000};

    fprintf(f, "%8s %11s %11s %11s %11s %11s %11s\n",
            "chars", "keystroke", "layout", "layout+reflow", "utf8->16", "hit-test", "insert");

    for (int s = 0; s < 4; s++) {
        size_t target = sizes[s];
        size_t cap = target + line_len + 1;
        char *text = (char *)malloc(cap);
        if (!text) break;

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
        e.dirty = 1;
        ed_rebuild_layout(&e);

        double t0, t1;

        t0 = ed_now_us();
        for (int i = 0; i < 10; i++) {
            e.dirty = 1;
            ed_rebuild_layout(&e);
        }
        t1 = ed_now_us();
        double layout_us = (t1 - t0) / 10.0;

        /* IDWriteTextLayout defers its analysis: creating it is cheap, and the
         * cost lands on the first call that needs layout (GetMetrics here). */
        t0 = ed_now_us();
        for (int i = 0; i < 10; i++) {
            e.dirty = 1;
            ed_rebuild_layout(&e);
            DWRITE_TEXT_METRICS tm;
            IDWriteTextLayout_GetMetrics(e.layout, &tm);
        }
        t1 = ed_now_us();
        double reflow_us = (t1 - t0) / 10.0;

        t0 = ed_now_us();
        for (int i = 0; i < 10; i++) {
            utf8_to_utf16(e.buf.data, e.buf.len, e.u16, e.u16_cap);
        }
        t1 = ed_now_us();
        double utf16_us = (t1 - t0) / 10.0;

        t0 = ed_now_us();
        for (int i = 0; i < 200; i++) {
            DWRITE_HIT_TEST_METRICS m;
            float px = 0.0f, py = 0.0f;
            IDWriteTextLayout_HitTestTextPosition(e.layout, (UINT32)(i * 7 % 1000),
                                                  FALSE, &px, &py, &m);
        }
        t1 = ed_now_us();
        double hit_us = (t1 - t0) / 200.0;

        t0 = ed_now_us();
        for (int i = 0; i < 100; i++) {
            xie_buf_insert(&e.buf, e.buf.len, "a", 1);
            xie_buf_delete(&e.buf, e.buf.len - 1, 1);
        }
        t1 = ed_now_us();
        double ins_us = (t1 - t0) / 100.0;

        e.caret = e.buf.len;
        e.anchor = e.caret;
        t0 = ed_now_us();
        for (int i = 0; i < 50; i++) xie_ed_char(&e, L'a');
        t1 = ed_now_us();
        double key_us = (t1 - t0) / 50.0;

        fprintf(f, "%8zu %10.1f %11.1f %11.1f %11.2f %11.2f %11.2f\n",
                n, key_us, layout_us, reflow_us, utf16_us, hit_us, ins_us);

        xie_ed_free(&e);
        free(text);
    }

    fclose(f);
}


int xie_ed_selftest(void)
{
    xie_buffer b;
    xie_buf_init(&b);
    int rc = 0;

    /* "a" + U+4E2D + U+1F600 + "b" */
    const char *sample = "a\xE4\xB8\xAD\xF0\x9F\x98\x80" "b";
    const size_t sample_len = 1 + 3 + 4 + 1;

    if (xie_buf_set(&b, sample, sample_len) != 0) rc = 1;
    if (b.len != sample_len) rc = 1;

    /* 4 code points -> 5 UTF-16 units (the emoji is a surrogate pair) */
    if (u16_of_byte(b.data, b.len, sample_len) != 5) rc = 1;
    if (u16_of_byte(b.data, b.len, 1) != 1) rc = 1;
    if (u16_of_byte(b.data, b.len, 4) != 2) rc = 1;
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
