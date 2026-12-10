/* The backlink panel and the Ctrl+P quick jump (ADR-0004, ADR-0014).
 *
 * One worker owns every index write: it scans the vault on start, re-reads a
 * single file when a save or a watcher event names it, and swaps in a whole new
 * index after a full rescan. The UI thread reads the index under the same lock
 * only to copy what a row or a match needs; it never reads a file while
 * painting. Rows are rebuilt in poll/set_current, when the target or the index
 * changed, and paint draws the strings already there. */
#include "panels.h"

#include "sysfile.h"
#include "tree.h"
#include "utf8.h"

#include "../core/fileio.h"
#include "../core/grow.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* One directory-notification buffer. A burst larger than this arrives as one
 * overflow event, which we answer with a full rescan anyway. */
#define PANEL_NOTIFY_BUF (64 * 1024)
#define PANEL_DEBOUNCE_MS 300
#define PANEL_JOB_MAX 512

/* Cap on what the panel lists per section. A note referenced from 10k places
 * would otherwise build 10k rows and read 10k files to find their context
 * lines; the rest is reported as a count. The collision warning lists at most
 * this many of the files that share the key, then reports how many are left. */
#define PANEL_REF_MAX 50
#define PANEL_OUT_MAX 128
#define PANEL_OWNER_MAX 3

#define PANEL_ROW_H 18.0f
#define PANEL_PAD_X 12.0f
#define PANEL_INDENT 10.0f

#define PANEL_QUICK_MAX_MATCHES 200

/* Quick-jump geometry, in DIPs. */
#define QUICK_ROW_H 20.0f
#define QUICK_VISIBLE 8
#define QUICK_QUERY_H 30.0f

typedef struct {
    wchar_t *rel; /* relative to the vault root, owned */
    char *text;   /* decoded text when the caller has it; NULL = read the file */
    size_t len;
} panel_job;

struct xie_panels {
    HWND hwnd;
    wchar_t root[XIE_PATH_MAX];
    int has_root;
    int root_error;

    /* The index and its queue, everything behind one lock. `revision` moves
     * whenever the index changes; `built_revision` is what the rows show. */
    CRITICAL_SECTION lock;
    xie_index index;
    unsigned revision;
    int scan_error;
    panel_job *jobs;
    size_t njobs;
    size_t jobs_cap;
    int rescan;

    HANDLE thread;
    HANDLE stop;
    HANDLE wake;

    /* The open document, resolved against the root. */
    int has_current;
    int current_inside;
    wchar_t current_rel[XIE_PATH_MAX];
    wchar_t current_key[XIE_INDEX_KEY_MAX];

    xie_panel_row *rows;
    size_t nrows;
    size_t rows_cap;
    unsigned built_revision;
    float scroll;
    float view_w;
    float view_h;

    /* Ctrl+P */
    int quick;
    WCHAR q_text[XIE_QUICK_MAX];
    UINT32 q_len;
    wchar_t **q_matches;
    size_t q_nmatches;
    size_t q_matches_cap;
    size_t q_selected;
    size_t q_scroll;
    int q_composing;
    WCHAR q_comp[XIE_COMP_MAX];
    UINT32 q_comp_len;
    /* The query caret's place in the last painted frame, content-relative. */
    float q_caret_x;
    float q_caret_y;
    float q_caret_h;
};

/* ---------------------------------------------------------------- strings */

static void quick_rebuild(xie_panels *panels);

static wchar_t *copy_string(const wchar_t *s)
{
    size_t n = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!p) return NULL;
    memcpy(p, s, (n + 1) * sizeof(wchar_t));
    return p;
}

static wchar_t *format_alloc(const wchar_t *fmt, ...)
{
    wchar_t buf[XIE_PATH_MAX + 128];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(buf, XIE_PATH_MAX + 128, fmt, ap);
    va_end(ap);
    if (n < 0) buf[XIE_PATH_MAX + 127] = 0;
    return copy_string(buf);
}

/* ---------------------------------------------------------------- paths */

static int is_sep(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

static int path_join(const wchar_t *dir, const wchar_t *name, wchar_t *out, size_t cap)
{
    size_t n = wcslen(dir);
    int sep = n > 0 && !is_sep(dir[n - 1]);
    int written = _snwprintf(out, cap, L"%ls%ls%ls", dir, sep ? L"\\" : L"", name);
    return (written > 0 && (size_t)written < cap) ? 0 : -1;
}

static int panels_abs(const xie_panels *panels, const wchar_t *rel, wchar_t *out, size_t cap)
{
    return path_join(panels->root, rel, out, cap);
}

/* --------------------------------------------------------------- rows */

static void panels_rows_clear(xie_panels *panels)
{
    for (size_t i = 0; i < panels->nrows; i++) {
        free((wchar_t *)panels->rows[i].text);
        free((wchar_t *)panels->rows[i].rel);
    }
    panels->nrows = 0;
}

static xie_panel_row *panel_row_push(xie_panels *panels, xie_panel_row_kind kind, wchar_t *text,
                                     int indent)
{
    if (!text) return NULL;
    if (xie_grow((void **)&panels->rows, &panels->rows_cap, panels->nrows + 1,
                 sizeof(*panels->rows)) != 0) {
        free(text);
        return NULL;
    }
    xie_panel_row *row = &panels->rows[panels->nrows++];
    memset(row, 0, sizeof(*row));
    row->kind = kind;
    row->text = text;
    row->indent = indent;
    return row;
}

static void panel_row_target(xie_panel_row *row, const wchar_t *rel, size_t offset)
{
    if (row && rel) {
        row->rel = copy_string(rel);
        row->offset = offset;
    }
}

/* ------------------------------------------------------- index snapshot */

/* One incoming reference, copied out of the index under the lock so the context
 * line can be read without holding it. */
typedef struct {
    wchar_t *path;
    size_t offset;
    size_t line_start;
    size_t line_len;
} panel_ref;

/* One of the open note's links, with what its key resolves to. */
typedef struct {
    wchar_t *key;
    size_t offset;
    size_t targets;
    wchar_t *target;
} panel_out;

typedef struct {
    size_t owners;
    wchar_t *owner[PANEL_OWNER_MAX];
    size_t nowners;
    panel_ref refs[PANEL_REF_MAX];
    size_t nrefs;
    size_t refs_total;
    panel_out outs[PANEL_OUT_MAX];
    size_t nouts;
    size_t outs_resolved;
    size_t outs_unresolved;
    size_t outs_truncated; /* links beyond the copy cap, not resolved */
} panel_snapshot;

static void panel_snapshot_free(panel_snapshot *snap)
{
    for (size_t i = 0; i < snap->nowners; i++) free(snap->owner[i]);
    for (size_t i = 0; i < snap->nrefs; i++) free(snap->refs[i].path);
    for (size_t i = 0; i < snap->nouts; i++) {
        free(snap->outs[i].key);
        free(snap->outs[i].target);
    }
    memset(snap, 0, sizeof(*snap));
}

/* Everything the rows need from the index, copied under the lock: the files
 * that own this note's key, every reference to it, and this note's own links
 * with their resolution. */
static void panels_snapshot(xie_panels *panels, panel_snapshot *snap)
{
    memset(snap, 0, sizeof(*snap));
    if (!panels->current_key[0]) return;

    EnterCriticalSection(&panels->lock);

    for (size_t i = 0; i < xie_index_count(&panels->index); i++) {
        const xie_index_note *note = xie_index_note_at(&panels->index, i);
        if (!note) continue;

        size_t key_len = 0;
        const wchar_t *note_key = xie_index_key_of_path(note->path, &key_len);
        if (note_key && xie_index_key_matches(panels->current_key, note_key, key_len)) {
            snap->owners++;
            if (snap->nowners < PANEL_OWNER_MAX) {
                snap->owner[snap->nowners++] = copy_string(note->path);
            }
        }

        for (size_t k = 0; k < note->nlinks; k++) {
            const xie_index_link *link = &note->links[k];
            if (!xie_index_key_matches(panels->current_key, link->key, wcslen(link->key))) continue;
            snap->refs_total++;
            if (snap->nrefs >= PANEL_REF_MAX) continue;
            panel_ref *ref = &snap->refs[snap->nrefs];
            ref->path = copy_string(note->path);
            ref->offset = link->offset;
            ref->line_start = link->line_start;
            ref->line_len = link->line_len;
            snap->nrefs++;
        }
    }

    const xie_index_note *own = xie_index_find(&panels->index, panels->current_rel);
    if (own) {
        for (size_t k = 0; k < own->nlinks; k++) {
            if (snap->nouts >= PANEL_OUT_MAX) {
                /* A note with more links than the cap is not worth resolving
                 * for a 240 DIP panel; the rest is reported as a count. */
                snap->outs_truncated++;
                continue;
            }
            const xie_index_link *link = &own->links[k];
            panel_out *out = &snap->outs[snap->nouts];
            out->key = copy_string(link->key);
            out->offset = link->offset;
            const xie_index_note *target = NULL;
            out->targets = xie_index_targets(&panels->index, link->key, &target);
            out->target = (out->targets == 1 && target) ? copy_string(target->path) : NULL;
            snap->nouts++;
            if (out->targets == 1) {
                snap->outs_resolved++;
            } else {
                snap->outs_unresolved++;
            }
        }
    }

    LeaveCriticalSection(&panels->lock);
}

/* The line a link sits on, read on demand (ADR-0004: the index keeps offsets,
 * not text). Leading indentation is noise in a 240 DIP sidebar, so it is
 * trimmed; a long line is cut and marked. */
static wchar_t *panel_context_line(const wchar_t *abs, size_t line_start, size_t line_len)
{
    static const wchar_t k_unreadable[] = L"(\u65E0\u6CD5\u8BFB\u53D6)";
    char *bytes = NULL;
    size_t n = 0;
    DWORD err = 0;
    if (xie_sys_read(abs, &bytes, &n, &err) != 0) return copy_string(k_unreadable);

    xie_file_image img;
    xie_file_image_init(&img);
    if (xie_file_decode(bytes, n, &img) != 0) {
        free(bytes);
        return copy_string(k_unreadable);
    }
    free(bytes);

    size_t start = line_start <= img.len ? line_start : img.len;
    size_t end = (line_len > img.len - start) ? img.len : start + line_len;
    const char *text = img.text ? img.text : "";
    while (start < end && (text[start] == ' ' || text[start] == '\t')) start++;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) end--;

    wchar_t buf[220];
    size_t got = utf8_to_utf16(text + start, end - start, buf, 180);
    int cut = (got >= 180);
    if (cut) buf[got++] = 0x2026; /* the ellipsis that marks the cut */
    buf[got] = 0;
    xie_file_image_free(&img);
    return copy_string(buf);
}

/* ---------------------------------------------------------- model build */

static int compare_refs(const void *pa, const void *pb)
{
    const panel_ref *a = (const panel_ref *)pa;
    const panel_ref *b = (const panel_ref *)pb;
    int cmp = _wcsicmp(a->path, b->path);
    if (cmp != 0) return cmp;
    return a->offset < b->offset ? -1 : (a->offset > b->offset ? 1 : 0);
}

/* The collision warning lists the owning files in path order, so a rescan in
 * another directory order does not reshuffle the panel. */
static int compare_owner(const void *pa, const void *pb)
{
    return _wcsicmp(*(const wchar_t *const *)pa, *(const wchar_t *const *)pb);
}

static void panels_append_refs(xie_panels *panels, panel_snapshot *snap, xie_panel_row_kind kind)
{
    if (snap->nrefs > 1) qsort(snap->refs, snap->nrefs, sizeof(snap->refs[0]), compare_refs);

    for (size_t i = 0; i < snap->nrefs; i++) {
        panel_ref *ref = &snap->refs[i];
        xie_panel_row *row = panel_row_push(panels, kind, copy_string(ref->path), 1);
        panel_row_target(row, ref->path, ref->offset);

        wchar_t abs[XIE_PATH_MAX];
        wchar_t *line = NULL;
        if (panels_abs(panels, ref->path, abs, XIE_PATH_MAX) == 0) {
            line = panel_context_line(abs, ref->line_start, ref->line_len);
        }
        panel_row_push(panels, XIE_PANEL_DETAIL,
                       line ? line : copy_string(L"(\u65E0\u6CD5\u8BFB\u53D6)"), 2);
    }
}

static void panels_build_rows(xie_panels *panels)
{
    unsigned built_at;
    EnterCriticalSection(&panels->lock);
    built_at = panels->revision;
    LeaveCriticalSection(&panels->lock);

    panels_rows_clear(panels);
    panels->scroll = 0.0f;

    if (!panels->has_root) {
        panel_row_push(panels, XIE_PANEL_MESSAGE,
                       copy_string(L"\u672A\u9009\u62E9\u7B14\u8BB0\u6839"), 0);
        panels->built_revision = built_at;
        return;
    }
    if (panels->root_error) {
        panel_row_push(panels, XIE_PANEL_MESSAGE,
                       copy_string(L"\u7B14\u8BB0\u6839\u4E0D\u53EF\u7528"), 0);
        panels->built_revision = built_at;
        return;
    }
    if (!panels->has_current) {
        panel_row_push(panels, XIE_PANEL_MESSAGE, copy_string(L"\u672A\u6253\u5F00\u6587\u4EF6"),
                       0);
        panels->built_revision = built_at;
        return;
    }
    if (!panels->current_inside) {
        panel_row_push(panels, XIE_PANEL_MESSAGE,
                       copy_string(L"\u4E0D\u5728\u7B14\u8BB0\u6839\u5185"), 0);
        panels->built_revision = built_at;
        return;
    }

    panel_snapshot snap;
    panels_snapshot(panels, &snap);

    if (snap.owners > 1) {
        /* Two files own this note's key: the key resolves to nothing, so its
         * references are unresolved and the panel must say why (ADR-0004). */
        panel_row_push(panels, XIE_PANEL_HEAD, copy_string(L"\u952E\u51B2\u7A81"), 0);
        panel_row_push(
            panels, XIE_PANEL_WARN,
            format_alloc(L"%ls\uFF1A%zu \u4E2A\u6587\u4EF6", panels->current_key, snap.owners), 1);
        if (snap.nowners > 1) {
            qsort(snap.owner, snap.nowners, sizeof(snap.owner[0]), compare_owner);
        }
        for (size_t i = 0; i < snap.nowners; i++) {
            panel_row_push(panels, XIE_PANEL_WARN, copy_string(snap.owner[i]), 2);
        }
        if (snap.owners > snap.nowners) {
            panel_row_push(
                panels, XIE_PANEL_WARN,
                format_alloc(L"\u2026\u8FD8\u6709 %zu \u4E2A", snap.owners - snap.nowners), 2);
        }
    }

    int collided = snap.owners > 1;
    size_t unresolved_total = snap.outs_unresolved + (collided ? snap.refs_total : (size_t)0);

    if (!collided) {
        panel_row_push(panels, XIE_PANEL_HEAD, format_alloc(L"\u5165\u94FE (%zu)", snap.refs_total),
                       0);
        panels_append_refs(panels, &snap, XIE_PANEL_BACKLINK);
        if (snap.refs_total > snap.nrefs) {
            panel_row_push(
                panels, XIE_PANEL_DETAIL,
                format_alloc(L"\u2026\u8FD8\u6709 %zu \u6761", snap.refs_total - snap.nrefs), 2);
        }
    }

    panel_row_push(panels, XIE_PANEL_HEAD, format_alloc(L"\u51FA\u94FE (%zu)", snap.outs_resolved),
                   0);
    size_t listed_out = 0;
    for (size_t i = 0; i < snap.nouts; i++) {
        panel_out *out = &snap.outs[i];
        if (out->targets != 1) continue;
        listed_out++;
        xie_panel_row *row =
            panel_row_push(panels, XIE_PANEL_OUT, format_alloc(L"\u2192 %ls", out->key), 1);
        panel_row_target(row, out->target, 0);
    }
    if (snap.outs_resolved > listed_out) {
        panel_row_push(
            panels, XIE_PANEL_DETAIL,
            format_alloc(L"\u2026\u8FD8\u6709 %zu \u6761", snap.outs_resolved - listed_out), 2);
    }
    if (snap.outs_truncated > 0) {
        panel_row_push(
            panels, XIE_PANEL_DETAIL,
            format_alloc(L"\u2026\u8FD8\u6709 %zu \u6761\u672A\u5217\u51FA", snap.outs_truncated),
            2);
    }

    panel_row_push(panels, XIE_PANEL_HEAD,
                   format_alloc(L"\u672A\u89E3\u6790 (%zu)", unresolved_total), 0);
    if (collided) panels_append_refs(panels, &snap, XIE_PANEL_UNRESOLVED);

    size_t listed_unresolved = collided ? snap.nrefs : 0;
    for (size_t i = 0; i < snap.nouts; i++) {
        panel_out *out = &snap.outs[i];
        if (out->targets == 1) continue;
        listed_unresolved++;
        wchar_t *text =
            out->targets == 0
                ? format_alloc(L"\u2192 %ls  \u672A\u89E3\u6790", out->key)
                : format_alloc(L"\u2192 %ls  \u952E\u51B2\u7A81\uFF08%zu \u4E2A\u6587\u4EF6\uFF09",
                               out->key, out->targets);
        xie_panel_row *row = panel_row_push(panels, XIE_PANEL_UNRESOLVED, text, 1);
        panel_row_target(row, panels->current_rel, out->offset);
    }
    if (unresolved_total > listed_unresolved) {
        panel_row_push(
            panels, XIE_PANEL_DETAIL,
            format_alloc(L"\u2026\u8FD8\u6709 %zu \u6761", unresolved_total - listed_unresolved),
            2);
    }

    panel_snapshot_free(&snap);
    panels->built_revision = built_at;
}

/* ------------------------------------------------------------- geometry */

size_t xie_panels_row_count(const xie_panels *panels)
{
    return panels ? panels->nrows : 0;
}

const xie_panel_row *xie_panels_row_at(const xie_panels *panels, size_t index)
{
    if (!panels || index >= panels->nrows) return NULL;
    return &panels->rows[index];
}

void xie_panels_viewport(xie_panels *panels, float w, float h)
{
    if (!panels) return;
    panels->view_w = w;
    panels->view_h = h;

    float content = (float)panels->nrows * PANEL_ROW_H;
    float max = content - h;
    if (max < 0.0f) max = 0.0f;
    if (panels->scroll > max) panels->scroll = max;
    if (panels->scroll < 0.0f) panels->scroll = 0.0f;
}

/* Index of the row at panel-local `y`, or (size_t)-1 when the point is past the
 * last row. */
static size_t panel_row_index_at_point(const xie_panels *panels, float y)
{
    if (y < 0.0f) return (size_t)-1;
    size_t index = (size_t)((y + panels->scroll) / PANEL_ROW_H);
    if (index >= panels->nrows) return (size_t)-1;
    return index;
}

int xie_panels_click(xie_panels *panels, float x, float y, wchar_t *abs, size_t abs_cap,
                     size_t *offset)
{
    if (!panels || !abs || abs_cap == 0) return 0;
    if (x < 0.0f || x > panels->view_w) return 0;

    size_t index = panel_row_index_at_point(panels, y);
    if (index == (size_t)-1) return 0;
    const xie_panel_row *row = &panels->rows[index];
    if (!row->rel) return 0;
    if (panels_abs(panels, row->rel, abs, abs_cap) != 0) {
        abs[0] = 0;
        return 0;
    }
    if (offset) *offset = row->offset;
    return 1;
}

int xie_panels_wheel(xie_panels *panels, float dy)
{
    if (!panels || panels->nrows == 0) return 0;
    float content = (float)panels->nrows * PANEL_ROW_H;
    float max = content - panels->view_h;
    if (max < 0.0f) max = 0.0f;

    float before = panels->scroll;
    panels->scroll -= dy * PANEL_ROW_H * 2.0f;
    if (panels->scroll > max) panels->scroll = max;
    if (panels->scroll < 0.0f) panels->scroll = 0.0f;
    return panels->scroll != before;
}

/* ---------------------------------------------------------------- paint */

static void fill_rect(ID2D1RenderTarget *rt, float left, float top, float right, float bottom,
                      ID2D1Brush *brush)
{
    if (!rt || !brush || right <= left || bottom <= top) return;
    D2D1_RECT_F rect;
    rect.left = left;
    rect.top = top;
    rect.right = right;
    rect.bottom = bottom;
    ID2D1RenderTarget_FillRectangle(rt, &rect, brush);
}

static void draw_text(ID2D1RenderTarget *rt, IDWriteTextFormat *fmt, const wchar_t *text,
                      float left, float top, float right, float bottom, ID2D1Brush *brush)
{
    if (!rt || !fmt || !text || !brush || right <= left || bottom <= top) return;
    D2D1_RECT_F rect;
    rect.left = left;
    rect.top = top;
    rect.right = right;
    rect.bottom = bottom;
    ID2D1RenderTarget_DrawText(rt, text, (UINT32)wcslen(text), fmt, &rect, brush,
                               D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
}

static ID2D1Brush *panel_row_brush(const xie_panel_row *row, const xie_palette *pal)
{
    switch (row->kind) {
    case XIE_PANEL_HEAD:
    case XIE_PANEL_DETAIL:
    case XIE_PANEL_UNRESOLVED:
        return (ID2D1Brush *)pal->muted;
    case XIE_PANEL_WARN:
        return (ID2D1Brush *)pal->accent;
    case XIE_PANEL_MESSAGE:
    case XIE_PANEL_BACKLINK:
    case XIE_PANEL_OUT:
        return (ID2D1Brush *)pal->text;
    }
    return (ID2D1Brush *)pal->text;
}

void xie_panels_paint(xie_panels *panels, ID2D1RenderTarget *rt, const xie_palette *pal,
                      IDWriteTextFormat *fmt, float x, float y, float w, float h)
{
    if (!panels || !rt || !pal) return;

    fill_rect(rt, x, y, x + w, y + 1.0f, (ID2D1Brush *)pal->rule);

    D2D1_RECT_F clip;
    clip.left = x;
    clip.top = y + 1.0f;
    clip.right = x + w;
    clip.bottom = y + h;
    ID2D1RenderTarget_PushAxisAlignedClip(rt, &clip, D2D1_ANTIALIAS_MODE_ALIASED);

    for (size_t i = 0; i < panels->nrows; i++) {
        float top = y + 1.0f + (float)i * PANEL_ROW_H - panels->scroll;
        if (top >= y + h) break;
        if (top + PANEL_ROW_H <= y + 1.0f) continue;

        const xie_panel_row *row = &panels->rows[i];
        float left = x + PANEL_PAD_X + (float)row->indent * PANEL_INDENT;
        draw_text(rt, fmt, row->text, left, top, x + w - 6.0f, top + PANEL_ROW_H,
                  panel_row_brush(row, pal));
    }

    float content = (float)panels->nrows * PANEL_ROW_H;
    float view = h - 1.0f;
    if (view > 0.0f && content > view) {
        float track_top = y + 3.0f;
        float track_h = view - 4.0f;
        float thumb_h = track_h * (view / content);
        if (thumb_h < 18.0f) thumb_h = 18.0f;
        float max = content - view;
        float frac = max > 0.0f ? panels->scroll / max : 0.0f;
        float thumb_top = track_top + (track_h - thumb_h) * frac;
        fill_rect(rt, x + w - 4.0f, thumb_top, x + w - 2.0f, thumb_top + thumb_h,
                  (ID2D1Brush *)pal->rule);
    }

    ID2D1RenderTarget_PopAxisAlignedClip(rt);
}

/* ---------------------------------------------------------------- state */

static int panels_root_usable(const wchar_t *root)
{
    if (!root || !*root) return 0;
    DWORD attrs = GetFileAttributesW(root);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static int panels_store_root(xie_panels *panels, const wchar_t *root)
{
    WCHAR full[XIE_PATH_MAX];
    DWORD n = GetFullPathNameW(root, XIE_PATH_MAX, full, NULL);
    if (n == 0 || n >= XIE_PATH_MAX) return -1;
    wcscpy(panels->root, full);
    return 0;
}

static void panels_jobs_clear(xie_panels *panels)
{
    for (size_t i = 0; i < panels->njobs; i++) {
        free(panels->jobs[i].rel);
        free(panels->jobs[i].text);
    }
    panels->njobs = 0;
    panels->rescan = 0;
}

static void panels_reset(xie_panels *panels)
{
    EnterCriticalSection(&panels->lock);
    xie_index_clear(&panels->index);
    panels_jobs_clear(panels);
    panels->scan_error = 0;
    panels->revision++;
    LeaveCriticalSection(&panels->lock);

    panels->has_current = 0;
    panels->current_inside = 0;
    panels->current_rel[0] = 0;
    panels->current_key[0] = 0;
}

static void panels_stop_worker(xie_panels *panels)
{
    if (!panels->thread) return;
    SetEvent(panels->stop);
    WaitForSingleObject(panels->thread, INFINITE);
    CloseHandle(panels->thread);
    panels->thread = NULL;
    ResetEvent(panels->stop);
}

/* ---------------------------------------------------------------- worker */

static void panels_post(xie_panels *panels)
{
    if (panels->hwnd) PostMessageW(panels->hwnd, XIE_WM_PANELS_READY, 0, 0);
}

/* Read one note from disk and parse it. Returns 1 when the file was read and
 * parsed (the caller owns the note), 0 when it is missing or unreadable (the
 * caller drops the index entry: the index is a view of the disk). */
static int panels_read_note(const wchar_t *root, const wchar_t *rel, xie_index_note *note)
{
    WCHAR abs[XIE_PATH_MAX];
    if (path_join(root, rel, abs, XIE_PATH_MAX) != 0) return 0;

    char *bytes = NULL;
    size_t n = 0;
    DWORD err = 0;
    if (xie_sys_read(abs, &bytes, &n, &err) != 0) return 0;

    xie_file_image img;
    xie_file_image_init(&img);
    if (xie_file_decode(bytes, n, &img) != 0) {
        free(bytes);
        return 0;
    }
    free(bytes);

    int ok = xie_index_parse(note, rel, img.text, img.len) == 0;
    xie_file_image_free(&img);
    return ok;
}

/* Merge one file from disk into `index`. */
static void panels_index_one(const wchar_t *root, const wchar_t *rel, xie_index *index)
{
    xie_index_note note;
    xie_index_note_init(&note);
    if (!panels_read_note(root, rel, &note)) {
        xie_index_remove(index, rel);
        return;
    }
    if (xie_index_put(index, &note) != 0) xie_index_note_free(&note);
}

/* A whole new index, built off to the side and swapped in under the lock. The
 * stop event is checked as the scan walks so closing the window does not wait
 * for a 10k-file read. */
static void panels_full_scan(xie_panels *panels)
{
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);

    if (xie_tree_scan(panels->root, &paths) != 0) {
        xie_vault_paths_free(&paths);
        EnterCriticalSection(&panels->lock);
        panels->scan_error = 1;
        panels->revision++;
        LeaveCriticalSection(&panels->lock);
        panels_post(panels);
        return;
    }

    xie_index fresh;
    xie_index_init(&fresh);
    int cancelled = 0;
    for (size_t i = 0; i < paths.count; i++) {
        if (WaitForSingleObject(panels->stop, 0) == WAIT_OBJECT_0) {
            cancelled = 1;
            break;
        }
        panels_index_one(panels->root, paths.items[i], &fresh);
    }
    xie_vault_paths_free(&paths);
    if (cancelled) {
        xie_index_free(&fresh);
        return;
    }

    EnterCriticalSection(&panels->lock);
    xie_index old = panels->index;
    panels->index = fresh;
    xie_index_init(&fresh);
    panels->scan_error = 0;
    panels->revision++;
    LeaveCriticalSection(&panels->lock);

    xie_index_free(&old);
    panels_post(panels);
}

static void panels_apply_job(xie_panels *panels, const panel_job *job)
{
    int have_note = 0;
    xie_index_note note;
    xie_index_note_init(&note);

    if (job->text) {
        if (xie_index_parse(&note, job->rel, job->text, job->len) == 0) have_note = 1;
    } else {
        if (panels_read_note(panels->root, job->rel, &note)) have_note = 1;
    }

    EnterCriticalSection(&panels->lock);
    if (have_note) {
        if (xie_index_put(&panels->index, &note) != 0) xie_index_note_free(&note);
    } else {
        xie_index_remove(&panels->index, job->rel);
    }
    panels->revision++;
    LeaveCriticalSection(&panels->lock);

    xie_index_note_free(&note); /* no-op when the note was moved in */
}

/* Take the queued work: returns the job array and whether a full rescan is
 * wanted. The queue is emptied, so work that arrives meanwhile waits for the
 * next round instead of being dropped. */
static void panels_take_jobs(xie_panels *panels, panel_job **jobs, size_t *count, int *rescan)
{
    EnterCriticalSection(&panels->lock);
    *jobs = panels->jobs;
    *count = panels->njobs;
    *rescan = panels->rescan;
    panels->jobs = NULL;
    panels->njobs = 0;
    panels->jobs_cap = 0;
    panels->rescan = 0;
    LeaveCriticalSection(&panels->lock);
}

static int panels_watch_start(HANDLE dir, HANDLE change, OVERLAPPED *ov, char *buf)
{
    ResetEvent(change);
    ZeroMemory(ov, sizeof(*ov));
    ov->hEvent = change;
    /* Last write too: the index is a view of the files' text, unlike the tree,
     * which only cares about names (ADR-0013). */
    return ReadDirectoryChangesW(dir, buf, PANEL_NOTIFY_BUF, TRUE,
                                 FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                     FILE_NOTIFY_CHANGE_LAST_WRITE,
                                 NULL, ov, NULL)
               ? 0
               : -1;
}

static void panels_watch_cancel(HANDLE dir, OVERLAPPED *ov)
{
    DWORD bytes = 0;
    CancelIoEx(dir, ov);
    GetOverlappedResult(dir, ov, &bytes, TRUE);
}

/* A non-markdown change is a directory change unless it is plainly a file. This
 * is how a renamed or deleted folder reaches the index (its files change path
 * but keep their text); a file that still exists and is not a directory is
 * ignored. A folder's name usually has no extension, which covers the "it is
 * gone, so stat cannot tell" case. */
static int panels_non_md_is_dir(xie_panels *panels, const wchar_t *rel, DWORD action)
{
    WCHAR abs[XIE_PATH_MAX];
    if (panels_abs(panels, rel, abs, XIE_PATH_MAX) != 0) return 1;
    DWORD attrs = GetFileAttributesW(abs);
    if (attrs != INVALID_FILE_ATTRIBUTES) return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (action != FILE_ACTION_REMOVED && action != FILE_ACTION_RENAMED_OLD_NAME) return 0;
    return wcschr(xie_sys_base_name(rel), L'.') == NULL;
}

/* Turn one notification buffer into reindex jobs (or a rescan). The path list
 * is copied before the read is re-armed, because the buffer is reused. */
static void panels_collect(xie_panels *panels, const char *buf, DWORD bytes, xie_vault_paths *paths,
                           int *rescan)
{
    size_t offset = 0;
    for (;;) {
        if (offset + sizeof(FILE_NOTIFY_INFORMATION) > bytes) break;
        const FILE_NOTIFY_INFORMATION *info = (const FILE_NOTIFY_INFORMATION *)(buf + offset);
        size_t name_len = info->FileNameLength / sizeof(WCHAR);

        if (name_len > 0 && name_len < XIE_PATH_MAX) {
            wchar_t rel[XIE_PATH_MAX];
            memcpy(rel, info->FileName, name_len * sizeof(WCHAR));
            rel[name_len] = 0;
            for (size_t i = 0; i < name_len; i++) {
                if (rel[i] == L'/') rel[i] = L'\\';
            }

            if (xie_vault_is_markdown(rel)) {
                if (paths->count >= PANEL_JOB_MAX) {
                    *rescan = 1;
                } else if (xie_vault_path_allowed(rel)) {
                    xie_vault_paths_add(paths, rel);
                }
            } else if (xie_sys_is_temp_name(rel)) {
                /* Our own atomic save's scratch file: not a vault change. */
            } else if (panels_non_md_is_dir(panels, rel, info->Action)) {
                *rescan = 1;
            }
        }

        if (info->NextEntryOffset == 0) break;
        offset += info->NextEntryOffset;
    }
}

static DWORD WINAPI panels_worker(LPVOID param)
{
    xie_panels *panels = (xie_panels *)param;

    HANDLE dir = CreateFileW(
        panels->root, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    HANDLE change = CreateEventW(NULL, TRUE, FALSE, NULL);
    char *buf = (char *)malloc(PANEL_NOTIFY_BUF);
    OVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));

    int watching = dir != INVALID_HANDLE_VALUE && change != NULL && buf != NULL;
    if (watching) {
        ov.hEvent = change;
        if (panels_watch_start(dir, change, &ov, buf) != 0) watching = 0;
    }

    /* The watcher is armed above the first scan, so a note created while the
     * scan runs is still reported afterwards. */
    panels_full_scan(panels);

    while (watching) {
        HANDLE handles[3] = {panels->stop, panels->wake, change};
        DWORD wait = WaitForMultipleObjects(3, handles, FALSE, INFINITE);

        if (wait == WAIT_OBJECT_0) break; /* closing */

        if (wait == WAIT_OBJECT_0 + 1) { /* queued work (a save, or a rescan) */
            panel_job *jobs = NULL;
            size_t count = 0;
            int rescan = 0;
            panels_take_jobs(panels, &jobs, &count, &rescan);

            if (rescan) {
                panels_full_scan(panels);
            } else if (count > 0) {
                for (size_t i = 0; i < count; i++) panels_apply_job(panels, &jobs[i]);
                panels_post(panels);
            }
            for (size_t i = 0; i < count; i++) {
                free(jobs[i].rel);
                free(jobs[i].text);
            }
            free(jobs);
            continue;
        }

        if (wait != WAIT_OBJECT_0 + 2) break;

        DWORD bytes = 0;
        if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) {
            if (GetLastError() == ERROR_OPERATION_ABORTED) break;
            /* A lost event (buffer overflow arrives as ERROR_NOTIFY_ENUM_DIR)
             * means the names are unknown: rescan, and keep watching. */
            if (panels_watch_start(dir, change, &ov, buf) != 0) break;
            panels_full_scan(panels);
            continue;
        }

        xie_vault_paths paths;
        xie_vault_paths_init(&paths);
        int rescan = 0;
        panels_collect(panels, buf, bytes, &paths, &rescan);

        /* Debounce: one burst becomes one update. Only `stop` interrupts it; a
         * save during the wait leaves the wake event set, and the next loop
         * turn picks it up. */
        if (WaitForSingleObject(panels->stop, PANEL_DEBOUNCE_MS) == WAIT_OBJECT_0) {
            xie_vault_paths_free(&paths);
            break;
        }
        /* Re-arm before reading the files: a change during the update is queued
         * instead of being lost. */
        if (panels_watch_start(dir, change, &ov, buf) != 0) {
            xie_vault_paths_free(&paths);
            break;
        }

        if (rescan) {
            panels_full_scan(panels);
        } else if (paths.count > 0) {
            for (size_t i = 0; i < paths.count; i++) {
                panel_job job;
                job.rel = copy_string(paths.items[i]);
                job.text = NULL;
                job.len = 0;
                if (job.rel) panels_apply_job(panels, &job);
                free(job.rel);
            }
            panels_post(panels);
        }
        xie_vault_paths_free(&paths);
    }

    if (watching) {
        panels_watch_cancel(dir, &ov);
        CloseHandle(dir);
    }
    if (dir != INVALID_HANDLE_VALUE && !watching) CloseHandle(dir);
    if (change) CloseHandle(change);
    free(buf);
    return 0;
}

/* -------------------------------------------------------------- lifecycle */

xie_panels *xie_panels_create(HWND hwnd)
{
    xie_panels *panels = (xie_panels *)calloc(1, sizeof(*panels));
    if (!panels) return NULL;
    panels->hwnd = hwnd;
    xie_index_init(&panels->index);
    InitializeCriticalSection(&panels->lock);
    panels->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    panels->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!panels->stop || !panels->wake) {
        if (panels->stop) CloseHandle(panels->stop);
        if (panels->wake) CloseHandle(panels->wake);
        DeleteCriticalSection(&panels->lock);
        free(panels);
        return NULL;
    }
    /* The first frame says "no root" instead of drawing an empty panel. */
    panels_build_rows(panels);
    return panels;
}

void xie_panels_destroy(xie_panels *panels)
{
    if (!panels) return;
    panels_stop_worker(panels);
    panels_rows_clear(panels);
    free(panels->rows);
    xie_index_free(&panels->index);
    panels_jobs_clear(panels);
    free(panels->jobs);
    for (size_t i = 0; i < panels->q_nmatches; i++) free(panels->q_matches[i]);
    free(panels->q_matches);
    CloseHandle(panels->stop);
    CloseHandle(panels->wake);
    DeleteCriticalSection(&panels->lock);
    free(panels);
}

int xie_panels_set_root(xie_panels *panels, const wchar_t *root)
{
    if (!panels) return -1;
    panels_stop_worker(panels);
    panels_reset(panels);

    panels->has_root = 1;
    panels->root_error = 0;
    if (!root || panels_store_root(panels, root) != 0 || !panels_root_usable(panels->root)) {
        panels->root_error = 1;
        panels->root[0] = 0;
        panels_build_rows(panels);
        return -1;
    }

    ResetEvent(panels->stop);
    ResetEvent(panels->wake);
    panels->thread = CreateThread(NULL, 0, panels_worker, panels, 0, NULL);
    if (!panels->thread) {
        panels->root_error = 1;
        panels_build_rows(panels);
        return -1;
    }
    panels_build_rows(panels);
    return 0;
}

int xie_panels_load_sync(xie_panels *panels, const wchar_t *root)
{
    if (!panels) return -1;
    panels_stop_worker(panels);
    panels_reset(panels);

    panels->has_root = 1;
    panels->root_error = 0;
    if (!root || panels_store_root(panels, root) != 0 || !panels_root_usable(panels->root)) {
        panels->root_error = 1;
        panels_build_rows(panels);
        return -1;
    }

    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    if (xie_tree_scan(panels->root, &paths) != 0) {
        xie_vault_paths_free(&paths);
        panels->root_error = 1;
        panels_build_rows(panels);
        return -1;
    }

    xie_index fresh;
    xie_index_init(&fresh);
    for (size_t i = 0; i < paths.count; i++) {
        panels_index_one(panels->root, paths.items[i], &fresh);
    }
    xie_vault_paths_free(&paths);

    EnterCriticalSection(&panels->lock);
    xie_index_free(&panels->index);
    panels->index = fresh;
    panels->revision++;
    LeaveCriticalSection(&panels->lock);

    panels_build_rows(panels);
    return 0;
}

int xie_panels_poll(xie_panels *panels)
{
    if (!panels) return 0;

    unsigned revision = 0;
    int error = 0;
    EnterCriticalSection(&panels->lock);
    revision = panels->revision;
    error = panels->scan_error;
    LeaveCriticalSection(&panels->lock);

    if (revision == panels->built_revision) return 0;

    /* A failed scan is the panel's "root unavailable" state; a later scan that
     * works clears it. The root itself failing to open never reaches here
     * because no worker was started. */
    panels->root_error = error ? 1 : 0;
    panels_build_rows(panels);
    if (panels->quick) quick_rebuild(panels);
    return 1;
}

/* The index revision, read under the lock: the worker bumps it. */
static unsigned panels_revision(xie_panels *panels)
{
    EnterCriticalSection(&panels->lock);
    unsigned revision = panels->revision;
    LeaveCriticalSection(&panels->lock);
    return revision;
}

/* ---------------------------------------------------------- document link */

int xie_panels_set_current(xie_panels *panels, const wchar_t *abs_path)
{
    if (!panels) return 0;

    wchar_t rel[XIE_PATH_MAX];
    rel[0] = 0;
    int has_current = (abs_path && *abs_path) ? 1 : 0;
    int inside = 0;
    if (has_current && panels->has_root && !panels->root_error) {
        inside = xie_vault_rel_of_path(panels->root, abs_path, rel, XIE_PATH_MAX);
    }

    int changed = (has_current != panels->has_current) || (inside != panels->current_inside) ||
                  (inside && wcscmp(rel, panels->current_rel) != 0);
    panels->has_current = has_current;
    panels->current_inside = inside;

    if (inside) {
        wcsncpy(panels->current_rel, rel, XIE_PATH_MAX - 1);
        panels->current_rel[XIE_PATH_MAX - 1] = 0;
        size_t key_len = 0;
        const wchar_t *key = xie_index_key_of_path(rel, &key_len);
        if (key && key_len < XIE_INDEX_KEY_MAX) {
            memcpy(panels->current_key, key, key_len * sizeof(wchar_t));
            panels->current_key[key_len] = 0;
        } else {
            panels->current_key[0] = 0;
        }
    } else {
        panels->current_rel[0] = 0;
        panels->current_key[0] = 0;
    }

    if (changed || panels->built_revision != panels_revision(panels)) panels_build_rows(panels);
    return inside;
}

int xie_panels_current_inside(const xie_panels *panels)
{
    return panels && panels->current_inside;
}

void xie_panels_note_saved(xie_panels *panels, const wchar_t *abs_path, const char *text,
                           size_t len)
{
    if (!panels || !panels->has_root || panels->root_error || !abs_path) return;

    wchar_t rel[XIE_PATH_MAX];
    if (!xie_vault_rel_of_path(panels->root, abs_path, rel, XIE_PATH_MAX)) return;

    if (!panels->thread) {
        /* Sync mode (--shot / --smoke): apply it here, where a thread would. */
        panel_job job;
        job.rel = copy_string(rel);
        job.text = (char *)malloc(len + 1);
        job.len = len;
        if (job.rel && job.text) {
            memcpy(job.text, text, len);
            job.text[len] = 0;
            panels_apply_job(panels, &job);
        }
        free(job.rel);
        free(job.text);
        panels_build_rows(panels);
        return;
    }

    char *copy = (char *)malloc(len + 1);
    if (!copy) return;
    memcpy(copy, text, len);
    copy[len] = 0;

    EnterCriticalSection(&panels->lock);
    if (xie_grow((void **)&panels->jobs, &panels->jobs_cap, panels->njobs + 1,
                 sizeof(*panels->jobs)) != 0) {
        LeaveCriticalSection(&panels->lock);
        free(copy);
        return;
    }
    panels->jobs[panels->njobs].rel = copy_string(rel);
    panels->jobs[panels->njobs].text = copy;
    panels->jobs[panels->njobs].len = len;
    panels->njobs++;
    LeaveCriticalSection(&panels->lock);

    SetEvent(panels->wake);
}

/* ------------------------------------------------------------ quick jump */

static wchar_t fold_char(wchar_t c)
{
    if (c >= L'A' && c <= L'Z') return (wchar_t)(c - L'A' + L'a');
    return c;
}

static int compare_fold(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b) {
        wchar_t ca = fold_char(*a);
        wchar_t cb = fold_char(*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    return *a == *b ? 0 : (*a == 0 ? -1 : 1);
}

/* Fuzzy score of `name` against `query`: both folded, the query's characters in
 * order. -1 when it does not match. Start-of-name and consecutive matches count
 * most; earlier and shorter names win the ties, which is what makes two typed
 * characters enough. */
static int quick_score(const wchar_t *name, const wchar_t *query)
{
    if (!query[0]) return -(int)wcslen(name);

    int score = 0;
    int prev = -1;
    int ni = 0;
    for (int qi = 0; query[qi]; qi++) {
        wchar_t want = fold_char(query[qi]);
        int found = -1;
        for (; name[ni]; ni++) {
            if (fold_char(name[ni]) != want) continue;
            found = ni;
            ni++;
            break;
        }
        if (found < 0) return -1;
        score += 10;
        if (found == 0)
            score += 30;
        else if (name[found - 1] == L' ' || name[found - 1] == L'.' || name[found - 1] == L'-' ||
                 name[found - 1] == L'_')
            score += 15;
        if (prev >= 0 && prev == found - 1) score += 20;
        score -= found;
        prev = found;
    }
    return score - (int)wcslen(name);
}

typedef struct {
    int score;
    const wchar_t *path; /* borrowed from the index, valid under its lock */
} quick_candidate;

static int quick_candidate_compare(const void *pa, const void *pb)
{
    const quick_candidate *a = (const quick_candidate *)pa;
    const quick_candidate *b = (const quick_candidate *)pb;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    return compare_fold(a->path, b->path);
}

static void quick_clear_matches(xie_panels *panels)
{
    for (size_t i = 0; i < panels->q_nmatches; i++) free(panels->q_matches[i]);
    panels->q_nmatches = 0;
    panels->q_selected = 0;
    panels->q_scroll = 0;
}

/* Match every note's name against the query and keep the best. The candidate
 * list borrows index pointers and is sorted under the same lock; only the
 * winners are copied out. */
static void quick_rebuild(xie_panels *panels)
{
    quick_clear_matches(panels);
    if (!panels->has_root || panels->root_error) return;

    quick_candidate *candidates = NULL;
    size_t count = 0;
    size_t cap = 0;

    EnterCriticalSection(&panels->lock);
    size_t notes = xie_index_count(&panels->index);
    for (size_t i = 0; i < notes; i++) {
        const xie_index_note *note = xie_index_note_at(&panels->index, i);
        if (!note) continue;
        const wchar_t *name = xie_sys_base_name(note->path);
        int score = quick_score(name, panels->q_text);
        if (score < 0) continue;
        if (xie_grow((void **)&candidates, &cap, count + 1, sizeof(*candidates)) != 0) break;
        candidates[count].score = score;
        candidates[count].path = note->path;
        count++;
    }
    if (count > 1) qsort(candidates, count, sizeof(*candidates), quick_candidate_compare);

    size_t keep = count < PANEL_QUICK_MAX_MATCHES ? count : PANEL_QUICK_MAX_MATCHES;
    for (size_t i = 0; i < keep; i++) {
        wchar_t *copy = copy_string(candidates[i].path);
        if (!copy) break;
        if (xie_grow((void **)&panels->q_matches, &panels->q_matches_cap, panels->q_nmatches + 1,
                     sizeof(*panels->q_matches)) != 0) {
            free(copy);
            break;
        }
        panels->q_matches[panels->q_nmatches++] = copy;
    }
    LeaveCriticalSection(&panels->lock);

    free(candidates);
}

int xie_panels_quick_open(xie_panels *panels)
{
    if (!panels || !panels->has_root || panels->root_error) return 0;
    panels->quick = 1;
    panels->q_text[0] = 0;
    panels->q_len = 0;
    panels->q_composing = 0;
    panels->q_comp_len = 0;
    quick_rebuild(panels);
    return 1;
}

int xie_panels_quick_active(const xie_panels *panels)
{
    return panels && panels->quick;
}

void xie_panels_quick_close(xie_panels *panels)
{
    if (!panels) return;
    panels->quick = 0;
    panels->q_text[0] = 0;
    panels->q_len = 0;
    panels->q_composing = 0;
    panels->q_comp_len = 0;
    quick_clear_matches(panels);
}

xie_quick_result xie_panels_quick_key(xie_panels *panels, UINT vk)
{
    if (!panels || !panels->quick) return XIE_QUICK_NONE;
    /* The IME owns the keyboard while composing: only closing the quick jump is
     * ours to handle (the window already swallows the rest). */
    if (panels->q_composing) {
        if (vk != VK_ESCAPE) return XIE_QUICK_NONE;
    }

    switch (vk) {
    case VK_ESCAPE:
        xie_panels_quick_close(panels);
        return XIE_QUICK_CLOSED;

    case VK_RETURN:
        return panels->q_nmatches > 0 ? XIE_QUICK_ACCEPT : XIE_QUICK_NONE;

    case VK_UP:
        if (panels->q_selected > 0) panels->q_selected--;
        if (panels->q_selected < panels->q_scroll) panels->q_scroll = panels->q_selected;
        return XIE_QUICK_NONE;

    case VK_DOWN:
        if (panels->q_selected + 1 < panels->q_nmatches) panels->q_selected++;
        if (panels->q_selected >= panels->q_scroll + QUICK_VISIBLE) {
            panels->q_scroll = panels->q_selected - QUICK_VISIBLE + 1;
        }
        return XIE_QUICK_NONE;

    case VK_BACK:
        if (panels->q_len > 0) {
            panels->q_len--;
            /* Keep surrogate pairs whole. */
            if (panels->q_len > 0 && panels->q_text[panels->q_len] >= 0xDC00 &&
                panels->q_text[panels->q_len] <= 0xDFFF &&
                panels->q_text[panels->q_len - 1] >= 0xD800 &&
                panels->q_text[panels->q_len - 1] <= 0xDBFF) {
                panels->q_len--;
            }
            panels->q_text[panels->q_len] = 0;
            quick_rebuild(panels);
        }
        return XIE_QUICK_NONE;

    default:
        return XIE_QUICK_NONE;
    }
}

void xie_panels_quick_char(xie_panels *panels, WCHAR ch)
{
    if (!panels || !panels->quick) return;
    if (ch < 0x20 || panels->q_len + 1 >= XIE_QUICK_MAX) return;
    panels->q_text[panels->q_len++] = ch;
    panels->q_text[panels->q_len] = 0;
    quick_rebuild(panels);
}

void xie_panels_quick_ime_start(xie_panels *panels)
{
    if (!panels) return;
    panels->q_composing = 1;
    panels->q_comp_len = 0;
}

void xie_panels_quick_ime_compose(xie_panels *panels, const WCHAR *s, UINT32 n)
{
    if (!panels) return;
    if (n == 0 || !s) {
        panels->q_composing = 0;
        panels->q_comp_len = 0;
        return;
    }
    if (n > XIE_COMP_MAX) n = XIE_COMP_MAX;
    memcpy(panels->q_comp, s, n * sizeof(WCHAR));
    panels->q_comp_len = n;
    panels->q_composing = 1;
}

void xie_panels_quick_ime_result(xie_panels *panels, const WCHAR *s, UINT32 n)
{
    if (!panels) return;
    panels->q_composing = 0;
    panels->q_comp_len = 0;
    if (!s) return;
    for (UINT32 i = 0; i < n && panels->q_len + 1 < XIE_QUICK_MAX; i++) {
        if (s[i] < 0x20) continue;
        panels->q_text[panels->q_len++] = s[i];
    }
    panels->q_text[panels->q_len] = 0;
    quick_rebuild(panels);
}

int xie_panels_quick_composing(const xie_panels *panels)
{
    return panels && panels->q_composing && panels->q_comp_len > 0;
}

void xie_panels_quick_composition(const xie_panels *panels, const WCHAR **text, UINT32 *len)
{
    if (text) *text = (panels && panels->q_composing) ? panels->q_comp : NULL;
    if (len) *len = (panels && panels->q_composing) ? panels->q_comp_len : 0;
}

void xie_panels_quick_caret(const xie_panels *panels, float *x, float *y, float *height)
{
    if (x) *x = panels ? panels->q_caret_x : 0.0f;
    if (y) *y = panels ? panels->q_caret_y : 0.0f;
    if (height) *height = panels ? panels->q_caret_h : 0.0f;
}

int xie_panels_quick_choice(const xie_panels *panels, wchar_t *abs, size_t cap)
{
    if (!panels || !abs || cap == 0) return 0;
    abs[0] = 0;
    if (panels->q_nmatches == 0 || panels->q_selected >= panels->q_nmatches) return 0;
    if (path_join(panels->root, panels->q_matches[panels->q_selected], abs, cap) != 0) return 0;
    return 1;
}

/* Width of `text` in DWrite DIPs, or 0 when it cannot be measured (no factory
 * in a headless frame, or a DWrite failure). */
static float quick_measure(IDWriteFactory *dw, IDWriteTextFormat *fmt, const WCHAR *text, UINT32 n,
                           float max_width)
{
    if (!dw || !fmt || !text || n == 0) return 0.0f;
    IDWriteTextLayout *layout = NULL;
    if (FAILED(
            IDWriteFactory_CreateTextLayout(dw, text, n, fmt, max_width, QUICK_QUERY_H, &layout))) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics;
    float width = 0.0f;
    if (SUCCEEDED(IDWriteTextLayout_GetMetrics(layout, &metrics))) {
        width = metrics.widthIncludingTrailingWhitespace;
    }
    IDWriteTextLayout_Release(layout);
    return width;
}

void xie_panels_quick_paint(xie_panels *panels, ID2D1RenderTarget *rt, const xie_palette *pal,
                            IDWriteTextFormat *fmt, IDWriteFactory *dw, float x, float y, float w,
                            float h)
{
    if (!panels || !panels->quick || !rt || !pal || !fmt) return;

    float width = w - 128.0f;
    if (width > 620.0f) width = 620.0f;
    if (width < 280.0f) width = w - 16.0f;
    float left = x + (w - width) * 0.5f;
    float top = y + 24.0f;

    size_t visible = panels->q_nmatches < QUICK_VISIBLE ? panels->q_nmatches : QUICK_VISIBLE;
    float height = QUICK_QUERY_H + (float)visible * QUICK_ROW_H + 8.0f;
    if (top + height > y + h) height = y + h - top - 4.0f;

    fill_rect(rt, left, top, left + width, top + height, (ID2D1Brush *)pal->code_bg);
    fill_rect(rt, left, top, left + width, top + 1.0f, (ID2D1Brush *)pal->rule);
    fill_rect(rt, left, top + height - 1.0f, left + width, top + height, (ID2D1Brush *)pal->rule);
    fill_rect(rt, left, top, left + 1.0f, top + height, (ID2D1Brush *)pal->rule);
    fill_rect(rt, left + width - 1.0f, top, left + width, top + height, (ID2D1Brush *)pal->rule);

    /* The query line: the committed text, then the live IME composition, then
     * the caret. Widths come from DWrite, not from a guessed advance. */
    const float text_left = left + 12.0f;
    const float text_right = left + width - 60.0f;
    float query_w = quick_measure(dw, fmt, panels->q_text, panels->q_len, width - 24.0f);
    if (panels->q_len > 0 && query_w <= 0.0f)
        query_w = (float)panels->q_len * 7.0f; /* no factory */

    float comp_w = 0.0f;
    if (panels->q_comp_len > 0) {
        comp_w = quick_measure(dw, fmt, panels->q_comp, panels->q_comp_len, width - 24.0f);
        if (comp_w <= 0.0f) comp_w = (float)panels->q_comp_len * 7.0f;
    }

    if (panels->q_len > 0) {
        draw_text(rt, fmt, panels->q_text, text_left, top + 5.0f, text_right, top + QUICK_QUERY_H,
                  (ID2D1Brush *)pal->text);
    } else if (panels->q_comp_len == 0) {
        draw_text(rt, fmt, L"\u8F93\u5165\u6587\u4EF6\u540D", text_left, top + 5.0f, text_right,
                  top + QUICK_QUERY_H, (ID2D1Brush *)pal->muted);
    }
    if (panels->q_comp_len > 0) {
        draw_text(rt, fmt, panels->q_comp, text_left + query_w, top + 5.0f, text_right,
                  top + QUICK_QUERY_H, (ID2D1Brush *)pal->accent);
        /* The composition's underline, the same cue the editor draws. */
        fill_rect(rt, text_left + query_w, top + QUICK_QUERY_H - 8.0f, text_left + query_w + comp_w,
                  top + QUICK_QUERY_H - 6.5f, (ID2D1Brush *)pal->accent);
    }

    const float caret_x = text_left + query_w + comp_w;
    fill_rect(rt, caret_x, top + 7.0f, caret_x + 1.5f, top + QUICK_QUERY_H - 6.0f,
              (ID2D1Brush *)pal->accent);

    /* Remember where the caret is (content-relative) so the IME candidate
     * window can follow it; the window asks through xie_panels_quick_caret. */
    panels->q_caret_x = caret_x - x + 2.0f;
    panels->q_caret_y = top - y + 6.0f;
    panels->q_caret_h = QUICK_QUERY_H - 10.0f;

    wchar_t count[64];
    if (panels->q_nmatches == 0) {
        wcscpy(count, L"\u65E0\u5339\u914D");
    } else {
        _snwprintf(count, 64, L"%zu / %zu", panels->q_selected + 1, panels->q_nmatches);
    }
    count[63] = 0;
    draw_text(rt, fmt, count, left + width - 88.0f, top + 5.0f, left + width - 8.0f,
              top + QUICK_QUERY_H, (ID2D1Brush *)pal->muted);

    fill_rect(rt, left + 1.0f, top + QUICK_QUERY_H - 1.0f, left + width - 1.0f, top + QUICK_QUERY_H,
              (ID2D1Brush *)pal->rule);

    for (size_t i = 0; i < visible; i++) {
        size_t index = panels->q_scroll + i;
        if (index >= panels->q_nmatches) break;
        float row_top = top + QUICK_QUERY_H + (float)i * QUICK_ROW_H;
        if (index == panels->q_selected) {
            fill_rect(rt, left + 2.0f, row_top, left + width - 2.0f, row_top + QUICK_ROW_H,
                      (ID2D1Brush *)pal->sel);
        }
        draw_text(rt, fmt, panels->q_matches[index], left + 12.0f, row_top + 1.0f,
                  left + width - 10.0f, row_top + QUICK_ROW_H, (ID2D1Brush *)pal->text);
    }
}
