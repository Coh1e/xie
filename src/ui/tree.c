/* The vault tree: scan, watch, coalesce, draw (ADR-0004). */
#include "tree.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define TREE_HEADER_H 34.0f
#define TREE_ROW_H 24.0f
#define TREE_INDENT 14.0f
#define TREE_PAD_X 10.0f
#define TREE_SCAN_DEPTH_MAX 64
#define TREE_NOTIFY_BUF (64 * 1024)
#define TREE_DEBOUNCE_MS 300

struct xie_tree {
    HWND hwnd;
    wchar_t root[XIE_PATH_MAX];
    int has_root;
    int root_error;

    xie_vault vault;
    wchar_t current_rel[XIE_PATH_MAX];
    int current_inside;
    float scroll;
    float view_w;
    float view_h;

    HANDLE thread;
    HANDLE stop;
    HANDLE wake;
    CRITICAL_SECTION lock;
    xie_vault_paths pending;
    int pending_ready;
    int pending_error;
};

/* ---------------------------------------------------------------- paths */

static void tree_clamp_scroll(xie_tree *tree);

static int path_join(const WCHAR *dir, const WCHAR *name, WCHAR *out, size_t cap)
{
    size_t n = wcslen(dir);
    int sep = n > 0 && dir[n - 1] != L'\\' && dir[n - 1] != L'/';
    int written = _snwprintf(out, cap, L"%ls%ls%ls", dir, sep ? L"\\" : L"", name);
    return (written > 0 && (size_t)written < cap) ? 0 : -1;
}

static int root_usable(const WCHAR *root)
{
    if (!root || !*root) return 0;
    DWORD attrs = GetFileAttributesW(root);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* Store an absolute, long-path-safe root. The dialog already returns an
 * absolute path; --shot and --smoke pass relative ones, and the outside rule
 * compares against absolute document paths. */
static int tree_store_root(xie_tree *tree, const WCHAR *root)
{
    WCHAR full[XIE_PATH_MAX];
    DWORD n = GetFullPathNameW(root, XIE_PATH_MAX, full, NULL);
    if (n == 0 || n >= XIE_PATH_MAX) return -1;
    wcscpy(tree->root, full);
    return 0;
}

/* ---------------------------------------------------------------- scan */

/* One decision point for "do not descend": .git and every dot-prefixed name,
 * hidden directories, and reparse points (junctions/symlinks would let the
 * scan leave the vault or loop). Exposed so --smoke can cover the branch with
 * synthetic attributes instead of creating a junction. */
int xie_tree_dir_skippable(const wchar_t *name, DWORD attrs)
{
    if (!name || !*name) return 1;
    if (name[0] == L'.') return 1;
    return (attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_REPARSE_POINT)) != 0;
}

/* `rel` is empty at the root. Unreadable subdirectories are skipped: one
 * protected folder must not hide the rest of the vault. */
static int scan_dir(const WCHAR *abs, const WCHAR *rel, xie_vault_paths *out, int depth)
{
    WCHAR pattern[XIE_PATH_MAX + 2];
    if (depth > TREE_SCAN_DEPTH_MAX) return 0;
    if (path_join(abs, L"*", pattern, XIE_PATH_MAX + 2) != 0) return depth == 0 ? -1 : 0;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return depth == 0 ? -1 : 0;

    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
            continue;
        }

        WCHAR child_abs[XIE_PATH_MAX + 2];
        if (path_join(abs, fd.cFileName, child_abs, XIE_PATH_MAX + 2) != 0) continue;

        WCHAR child_rel[XIE_PATH_MAX];
        if (rel[0]) {
            if (path_join(rel, fd.cFileName, child_rel, XIE_PATH_MAX) != 0) continue;
        } else {
            if (wcslen(fd.cFileName) >= XIE_PATH_MAX) continue;
            wcscpy(child_rel, fd.cFileName);
        }

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (xie_tree_dir_skippable(fd.cFileName, fd.dwFileAttributes)) continue;
            if (!xie_vault_path_allowed(child_rel)) continue;
            if (scan_dir(child_abs, child_rel, out, depth + 1) != 0) {
                FindClose(h);
                return -1;
            }
        } else {
            if (!xie_vault_is_markdown(fd.cFileName)) continue;
            if (!xie_vault_path_allowed(child_rel)) continue;
            if (xie_vault_paths_add(out, child_rel) != 0) {
                FindClose(h);
                return -1;
            }
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    return 0;
}

int xie_tree_scan(const wchar_t *root, xie_vault_paths *out)
{
    if (!root || !out) return -1;
    return scan_dir(root, L"", out, 0) == 0 ? 0 : -1;
}

/* -------------------------------------------------------------- worker */

static void tree_post(xie_tree *tree, xie_vault_paths *paths, int error)
{
    EnterCriticalSection(&tree->lock);
    xie_vault_paths_free(&tree->pending);
    tree->pending = *paths;
    xie_vault_paths_init(paths);
    tree->pending_ready = 1;
    tree->pending_error = error;
    LeaveCriticalSection(&tree->lock);

    if (tree->hwnd) PostMessageW(tree->hwnd, XIE_WM_TREE_READY, 0, 0);
}

static void tree_scan_and_post(xie_tree *tree)
{
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    int rc = xie_tree_scan(tree->root, &paths);
    tree_post(tree, &paths, rc != 0);
}

/* A read left outstanding while the scan runs means a change that lands
 * during the scan completes the read instead of being lost. */
static int watch_start(HANDLE dir, HANDLE change, OVERLAPPED *ov, char *buf)
{
    ResetEvent(change);
    ZeroMemory(ov, sizeof(*ov));
    ov->hEvent = change;
    /* Names only: the tree shows names, so an external content write does not
     * need to rescan the vault. Our own save asks for its refresh explicitly
     * (ADR-0004) and a rename/atomic replace still reports a name change. */
    return ReadDirectoryChangesW(dir, buf, TREE_NOTIFY_BUF, TRUE,
                                 FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME, NULL,
                                 ov, NULL)
               ? 0
               : -1;
}

static void watch_cancel(HANDLE dir, OVERLAPPED *ov)
{
    DWORD bytes = 0;
    CancelIoEx(dir, ov);
    GetOverlappedResult(dir, ov, &bytes, TRUE);
}

static DWORD WINAPI tree_worker(LPVOID param)
{
    xie_tree *tree = (xie_tree *)param;

    HANDLE dir = CreateFileW(
        tree->root, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    HANDLE change = CreateEventW(NULL, TRUE, FALSE, NULL);
    char *buf = (char *)malloc(TREE_NOTIFY_BUF);
    OVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));

    int watching = dir != INVALID_HANDLE_VALUE && change != NULL && buf != NULL;
    if (watching) {
        ov.hEvent = change;
        if (watch_start(dir, change, &ov, buf) != 0) watching = 0;
    }

    /* Initial snapshot. The watch is already armed: a file created while this
     * scan runs is still reported afterwards. */
    tree_scan_and_post(tree);

    while (watching) {
        HANDLE handles[3] = {tree->stop, tree->wake, change};
        DWORD wait = WaitForMultipleObjects(3, handles, FALSE, INFINITE);

        if (wait == WAIT_OBJECT_0) break; /* stop */
        if (wait == WAIT_OBJECT_0 + 1) {
            /* Our own save asked for an immediate scan. Re-arm the watch
             * before scanning so changes that land during the scan are
             * queued instead of lost. */
            watch_cancel(dir, &ov);
            if (watch_start(dir, change, &ov, buf) != 0) break;
            tree_scan_and_post(tree);
            continue;
        }
        if (wait != WAIT_OBJECT_0 + 2) break;

        DWORD bytes = 0;
        if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) {
            DWORD err = GetLastError();
            if (err == ERROR_OPERATION_ABORTED) break;
            /* A failed read (including a buffer overflow, which arrives as
             * ERROR_NOTIFY_ENUM_DIR) means we cannot trust the event chain.
             * Rescan and keep watching instead of blanking the tree: one bad
             * event must not kill the sidebar for the rest of the session. */
            tree_scan_and_post(tree);
            if (watch_start(dir, change, &ov, buf) != 0) break;
            continue;
        }

        /* Debounce: a burst (save, rename, delete) becomes one scan. Any
         * change during the wait is covered by that scan, which starts after
         * the wait; the read is re-armed first for the same reason as above. */
        DWORD quiet =
            WaitForMultipleObjects(2, (HANDLE[]){tree->stop, tree->wake}, FALSE, TREE_DEBOUNCE_MS);
        if (quiet == WAIT_OBJECT_0) break;
        if (watch_start(dir, change, &ov, buf) != 0) break;
        tree_scan_and_post(tree);
    }

    if (watching) {
        watch_cancel(dir, &ov);
        CloseHandle(dir);
    }
    if (dir != INVALID_HANDLE_VALUE && !watching) CloseHandle(dir);
    if (change) CloseHandle(change);
    free(buf);
    return 0;
}

/* --------------------------------------------------------------- state */

static void tree_stop(xie_tree *tree)
{
    if (!tree->thread) return;
    SetEvent(tree->stop);
    WaitForSingleObject(tree->thread, INFINITE);
    CloseHandle(tree->thread);
    tree->thread = NULL;
    ResetEvent(tree->stop);
}

static void clear_pending(xie_tree *tree)
{
    EnterCriticalSection(&tree->lock);
    xie_vault_paths_free(&tree->pending);
    tree->pending_ready = 0;
    tree->pending_error = 0;
    LeaveCriticalSection(&tree->lock);
}

static void tree_reset_model(xie_tree *tree)
{
    xie_vault_clear_collapsed(&tree->vault);
    xie_vault_free(&tree->vault);
    xie_vault_init(&tree->vault);
    tree->current_rel[0] = 0;
    tree->current_inside = 0;
    tree->scroll = 0.0f;
    clear_pending(tree);
}

xie_tree *xie_tree_create(HWND hwnd)
{
    xie_tree *tree = (xie_tree *)calloc(1, sizeof(*tree));
    if (!tree) return NULL;
    tree->hwnd = hwnd;
    xie_vault_init(&tree->vault);
    xie_vault_paths_init(&tree->pending);
    InitializeCriticalSection(&tree->lock);
    tree->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    tree->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!tree->stop || !tree->wake) {
        if (tree->stop) CloseHandle(tree->stop);
        if (tree->wake) CloseHandle(tree->wake);
        DeleteCriticalSection(&tree->lock);
        free(tree);
        return NULL;
    }
    return tree;
}

void xie_tree_destroy(xie_tree *tree)
{
    if (!tree) return;
    tree_stop(tree);
    xie_vault_free(&tree->vault);
    xie_vault_paths_free(&tree->pending);
    CloseHandle(tree->stop);
    CloseHandle(tree->wake);
    DeleteCriticalSection(&tree->lock);
    free(tree);
}

int xie_tree_set_root(xie_tree *tree, const wchar_t *root)
{
    if (!tree || !root || !*root) return -1;
    tree_stop(tree);
    tree_reset_model(tree);

    tree->has_root = 1;
    tree->root_error = 0;
    if (tree_store_root(tree, root) != 0) {
        tree->root[0] = 0;
        tree->root_error = 1;
        return -1;
    }

    if (!root_usable(tree->root)) {
        tree->root_error = 1;
        return -1;
    }

    ResetEvent(tree->stop);
    ResetEvent(tree->wake);
    tree->thread = CreateThread(NULL, 0, tree_worker, tree, 0, NULL);
    if (!tree->thread) {
        tree->root_error = 1;
        return -1;
    }
    return 0;
}

int xie_tree_load_sync(xie_tree *tree, const wchar_t *root)
{
    if (!tree || !root || !*root) return -1;
    tree_stop(tree);
    tree_reset_model(tree);
    tree->has_root = 1;
    tree->root_error = 0;
    if (tree_store_root(tree, root) != 0) {
        tree->root_error = 1;
        return -1;
    }

    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    int rc = xie_tree_scan(tree->root, &paths);
    if (rc != 0) {
        xie_vault_paths_free(&paths);
        tree->root_error = 1;
        return -1;
    }
    int built = xie_vault_set_paths(&tree->vault, &paths);
    xie_vault_paths_free(&paths);
    if (built != 0) {
        tree->root_error = 1;
        return -1;
    }
    return 0;
}

int xie_tree_has_root(const xie_tree *tree)
{
    return tree && tree->has_root;
}

int xie_tree_root_error(const xie_tree *tree)
{
    return tree && tree->root_error;
}

int xie_tree_poll(xie_tree *tree)
{
    if (!tree) return 0;

    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    int error = 0;
    int ready = 0;

    EnterCriticalSection(&tree->lock);
    if (tree->pending_ready) {
        paths = tree->pending;
        xie_vault_paths_init(&tree->pending);
        error = tree->pending_error;
        tree->pending_ready = 0;
        ready = 1;
    }
    LeaveCriticalSection(&tree->lock);

    if (!ready) return 0;

    int rc = xie_vault_set_paths(&tree->vault, &paths);
    xie_vault_paths_free(&paths);
    tree->root_error = error || rc != 0;
    tree_clamp_scroll(tree);
    return 1;
}

void xie_tree_request_refresh(xie_tree *tree)
{
    if (tree && tree->thread) SetEvent(tree->wake);
}

/* ---------------------------------------------------------- collapse */

int xie_tree_toggle(xie_tree *tree, const wchar_t *rel)
{
    if (!tree || !rel) return 0;
    int collapsed = !xie_vault_collapsed(&tree->vault, rel);
    xie_vault_set_collapsed(&tree->vault, rel, collapsed);
    return collapsed;
}

int xie_tree_set_collapsed(xie_tree *tree, const wchar_t *rel, int collapsed)
{
    if (!tree) return -1;
    return xie_vault_set_collapsed(&tree->vault, rel, collapsed);
}

size_t xie_tree_collapsed_count(const xie_tree *tree)
{
    return tree ? xie_vault_collapsed_count(&tree->vault) : 0;
}

const wchar_t *xie_tree_collapsed_at(const xie_tree *tree, size_t index)
{
    return tree ? xie_vault_collapsed_at(&tree->vault, index) : NULL;
}

/* ----------------------------------------------------------- document */

static void tree_clamp_scroll(xie_tree *tree)
{
    float view = tree->view_h - TREE_HEADER_H;
    if (view < 0.0f) view = 0.0f;
    float content = (float)xie_vault_row_count(&tree->vault) * TREE_ROW_H;
    float max = content - view;
    if (max < 0.0f) max = 0.0f;
    if (tree->scroll < 0.0f) tree->scroll = 0.0f;
    if (tree->scroll > max) tree->scroll = max;
}

int xie_tree_set_current(xie_tree *tree, const wchar_t *abs_path)
{
    if (!tree) return 0;
    tree->current_rel[0] = 0;
    tree->current_inside = 0;
    if (!tree->has_root || tree->root_error || !abs_path) return 0;

    if (!xie_vault_rel_of_path(tree->root, abs_path, tree->current_rel, XIE_PATH_MAX)) {
        tree->current_rel[0] = 0;
        return 0;
    }
    tree->current_inside = 1;
    /* Highlight only: do not scroll the user's tree on every adopted
     * snapshot. Opening from the tree leaves the row where it was clicked. */
    return 1;
}

int xie_tree_current_inside(const xie_tree *tree)
{
    return tree && tree->current_inside;
}

/* -------------------------------------------------------------- paint */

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

static void draw_chevron(ID2D1RenderTarget *rt, ID2D1Brush *brush, float x, float y, int expanded)
{
    if (!brush) return;
    D2D1_POINT_2F a, b, c;
    if (expanded) {
        a.x = x;
        a.y = y + 8.0f;
        b.x = x + 4.0f;
        b.y = y + 12.0f;
        c.x = x + 8.0f;
        c.y = y + 8.0f;
    } else {
        a.x = x;
        a.y = y + 8.0f;
        b.x = x + 4.0f;
        b.y = y + 12.0f;
        c.x = x;
        c.y = y + 16.0f;
    }
    ID2D1RenderTarget_DrawLine(rt, a, b, brush, 1.3f, NULL);
    ID2D1RenderTarget_DrawLine(rt, b, c, brush, 1.3f, NULL);
}

static void root_title(const xie_tree *tree, wchar_t *out, size_t cap)
{
    if (!tree->has_root) {
        wcsncpy(out, L"\u672A\u9009\u62E9\u7B14\u8BB0\u6839", cap - 1); /* 未选择笔记根 */
        out[cap - 1] = 0;
        return;
    }
    if (tree->root_error) {
        wcsncpy(out, L"\u7B14\u8BB0\u6839\u4E0D\u53EF\u7528\uFF08\u70B9\u51FB\u9009\u62E9\uFF09",
                cap - 1);
        out[cap - 1] = 0;
        return;
    }

    wchar_t trimmed[XIE_PATH_MAX];
    wcsncpy(trimmed, tree->root, XIE_PATH_MAX - 1);
    trimmed[XIE_PATH_MAX - 1] = 0;
    size_t n = wcslen(trimmed);
    while (n > 0 && (trimmed[n - 1] == L'\\' || trimmed[n - 1] == L'/')) {
        if (n == 3 && trimmed[1] == L':') break;
        trimmed[--n] = 0;
    }
    const wchar_t *base = xie_sys_base_name(trimmed);
    wcsncpy(out, base && *base ? base : trimmed, cap - 1);
    out[cap - 1] = 0;
}

void xie_tree_viewport(xie_tree *tree, float w, float h)
{
    if (!tree) return;
    tree->view_w = w;
    tree->view_h = h;
    tree_clamp_scroll(tree);
}

void xie_tree_paint(xie_tree *tree, ID2D1RenderTarget *rt, const xie_palette *pal,
                    IDWriteTextFormat *fmt, float x, float y, float w, float h)
{
    if (!tree || !rt || !pal) return;

    D2D1_RECT_F clip_all;
    clip_all.left = x;
    clip_all.top = y;
    clip_all.right = x + w;
    clip_all.bottom = y + h;
    ID2D1RenderTarget_PushAxisAlignedClip(rt, &clip_all, D2D1_ANTIALIAS_MODE_ALIASED);

    wchar_t title[XIE_PATH_MAX];
    root_title(tree, title, XIE_PATH_MAX);
    draw_text(rt, fmt, title, x + TREE_PAD_X, y + 7.0f, x + w - TREE_PAD_X,
              y + TREE_HEADER_H - 4.0f,
              (ID2D1Brush *)(tree->has_root && !tree->root_error ? pal->text : pal->muted));

    fill_rect(rt, x, y + TREE_HEADER_H - 1.0f, x + w, y + TREE_HEADER_H, (ID2D1Brush *)pal->rule);

    D2D1_RECT_F clip_list;
    clip_list.left = x;
    clip_list.top = y + TREE_HEADER_H;
    clip_list.right = x + w;
    clip_list.bottom = y + h;
    ID2D1RenderTarget_PushAxisAlignedClip(rt, &clip_list, D2D1_ANTIALIAS_MODE_ALIASED);

    size_t nrows = xie_vault_row_count(&tree->vault);
    if ((!tree->has_root || tree->root_error) && nrows == 0) {
        /* The header already says what to do. */
    } else if (nrows == 0) {
        draw_text(rt, fmt, L"\uFF08\u6CA1\u6709 Markdown \u6587\u4EF6\uFF09", x + TREE_PAD_X,
                  y + TREE_HEADER_H + 6.0f, x + w - TREE_PAD_X, y + TREE_HEADER_H + 26.0f,
                  (ID2D1Brush *)pal->muted);
    } else {
        float list_h = h - TREE_HEADER_H;
        int first = (int)(tree->scroll / TREE_ROW_H);
        if (first < 0) first = 0;
        for (size_t i = (size_t)first; i < nrows; i++) {
            float top = y + TREE_HEADER_H + (float)i * TREE_ROW_H - tree->scroll;
            if (top >= y + h) break;
            float bottom = top + TREE_ROW_H;
            if (bottom <= y + TREE_HEADER_H) continue;

            const xie_vault_row *row = xie_vault_row_at(&tree->vault, i);
            if (!row) break;

            int current = tree->current_inside && tree->current_rel[0] &&
                          _wcsicmp(row->rel, tree->current_rel) == 0;
            if (current) {
                fill_rect(rt, x + 3.0f, top + 1.0f, x + w - 5.0f, bottom - 1.0f,
                          (ID2D1Brush *)pal->sel);
            }

            float left = x + TREE_PAD_X + (float)row->depth * TREE_INDENT;
            if (row->is_dir) {
                draw_chevron(rt, (ID2D1Brush *)pal->muted, left + 1.0f, top + 3.0f, row->expanded);
            }
            draw_text(rt, fmt, row->name, left + 13.0f, top + 3.0f, x + w - 8.0f, bottom - 2.0f,
                      (ID2D1Brush *)pal->text);
        }

        /* A passive scrollbar: the wheel is the input, the thumb says there is
         * more below. */
        float view = list_h;
        float content = (float)nrows * TREE_ROW_H;
        if (view > 0.0f && content > view) {
            float track_top = y + TREE_HEADER_H + 2.0f;
            float track_h = view - 4.0f;
            float thumb_h = track_h * (view / content);
            if (thumb_h < 18.0f) thumb_h = 18.0f;
            float max = content - view;
            float frac = max > 0.0f ? tree->scroll / max : 0.0f;
            float thumb_top = track_top + (track_h - thumb_h) * frac;
            fill_rect(rt, x + w - 4.0f, thumb_top, x + w - 2.0f, thumb_top + thumb_h,
                      (ID2D1Brush *)pal->rule);
        }
    }

    ID2D1RenderTarget_PopAxisAlignedClip(rt);
    ID2D1RenderTarget_PopAxisAlignedClip(rt);
}

/* ------------------------------------------------------------ hit test */

xie_tree_hit_kind xie_tree_hit(xie_tree *tree, float x, float y, wchar_t *rel, size_t rel_cap,
                               wchar_t *abs, size_t abs_cap)
{
    if (!tree || tree->root_error || !tree->has_root) return XIE_TREE_HIT_NONE;
    if (x < 0.0f || x > tree->view_w || y < TREE_HEADER_H || y > tree->view_h) {
        return XIE_TREE_HIT_NONE;
    }

    float row_f = (y - TREE_HEADER_H + tree->scroll) / TREE_ROW_H;
    if (row_f < 0.0f) return XIE_TREE_HIT_NONE;
    size_t index = (size_t)row_f;
    const xie_vault_row *row = xie_vault_row_at(&tree->vault, index);
    if (!row) return XIE_TREE_HIT_NONE;

    if (rel && rel_cap) {
        wcsncpy(rel, row->rel, rel_cap - 1);
        rel[rel_cap - 1] = 0;
    }
    if (abs && abs_cap) {
        if (path_join(tree->root, row->rel, abs, abs_cap) != 0) abs[0] = 0;
    }
    return row->is_dir ? XIE_TREE_HIT_DIR : XIE_TREE_HIT_FILE;
}

int xie_tree_wheel(xie_tree *tree, float dy)
{
    if (!tree || xie_vault_row_count(&tree->vault) == 0) return 0;
    float before = tree->scroll;
    tree->scroll -= dy * TREE_ROW_H * 1.6f;
    tree_clamp_scroll(tree);
    return tree->scroll != before;
}

const xie_vault *xie_tree_vault(const xie_tree *tree)
{
    return tree ? &tree->vault : NULL;
}
