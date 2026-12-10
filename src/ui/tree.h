/* The vault tree sidebar (ADR-0004).
 *
 * The model lives in src/core/vault.c and is pure C. This file owns the parts
 * that need Windows: the recursive scan, the recursive ReadDirectoryChangesW
 * watcher, the debounce, the background thread that turns a change burst into
 * one new snapshot, and the drawing/hit-testing of the sidebar.
 *
 * One tree per window. The worker posts XIE_WM_TREE_READY when a snapshot is
 * ready; the window calls xie_tree_poll to adopt it. The smoke harness calls
 * poll directly, so the same path is exercised without a message loop. */
#ifndef XIE_UI_TREE_H
#define XIE_UI_TREE_H

#include "compat.h"
#include "editor.h"
#include "sysfile.h"
#include "../core/vault.h"

#define XIE_WM_TREE_READY (WM_APP + 11)

typedef struct xie_tree xie_tree;

typedef enum { XIE_TREE_HIT_NONE = 0, XIE_TREE_HIT_DIR, XIE_TREE_HIT_FILE } xie_tree_hit_kind;

/* Recursive scan: every `.md` below `root`, relative, hidden and .git
 * directories pruned, reparse points not entered. Synchronous; used by the
 * worker and by --shot/--smoke. Returns 0 on success, -1 when the root cannot
 * be scanned. `out` must be initialized. */
int xie_tree_scan(const wchar_t *root, xie_vault_paths *out);

/* 1 when the scanner must not descend into this directory: dot-prefixed
 * (.git included), hidden attribute, or reparse point. Exposed so --smoke can
 * exercise all branches with synthetic attributes. */
int xie_tree_dir_skippable(const wchar_t *name, DWORD attrs);

xie_tree *xie_tree_create(HWND hwnd);
void xie_tree_destroy(xie_tree *tree);

/* Set the root, clear the old tree and start watching. Returns 0 when the
 * root is a directory; -1 leaves the header in the "unavailable" state (the
 * saved path is not cleared, so a missing drive is diagnosable). */
int xie_tree_set_root(xie_tree *tree, const wchar_t *root);
int xie_tree_has_root(const xie_tree *tree);
int xie_tree_root_error(const xie_tree *tree);

/* One synchronous scan into the tree, no thread: --shot renders a frame
 * without a message loop. */
int xie_tree_load_sync(xie_tree *tree, const wchar_t *root);

/* Adopt a finished background scan. Returns 1 when the rows changed. */
int xie_tree_poll(xie_tree *tree);

/* Force a scan now (after our own save; the watcher would also see it, but
 * ADR-0004 asks for the immediate refresh). */
void xie_tree_request_refresh(xie_tree *tree);

/* Collapse state. Toggle returns the new state: 1 collapsed, 0 expanded. */
int xie_tree_toggle(xie_tree *tree, const wchar_t *rel);
int xie_tree_set_collapsed(xie_tree *tree, const wchar_t *rel, int collapsed);
size_t xie_tree_collapsed_count(const xie_tree *tree);
const wchar_t *xie_tree_collapsed_at(const xie_tree *tree, size_t index);

/* Highlight and classify the open document. `set_current` returns 1 when the
 * path is inside the root (the backlink panel's "outside" rule). */
int xie_tree_set_current(xie_tree *tree, const wchar_t *abs_path);
int xie_tree_current_inside(const xie_tree *tree);

/* Geometry: `h` is the whole sidebar height, header included. */
void xie_tree_viewport(xie_tree *tree, float w, float h);
void xie_tree_paint(xie_tree *tree, ID2D1RenderTarget *rt, const xie_palette *pal,
                    IDWriteTextFormat *fmt, float x, float y, float w, float h);
int xie_tree_wheel(xie_tree *tree, float dy);

/* Hit test in sidebar-local DIPs (0,0 = the sidebar's top-left). Fills the
 * relative and absolute path when a row is hit. */
xie_tree_hit_kind xie_tree_hit(xie_tree *tree, float x, float y, wchar_t *rel, size_t rel_cap,
                               wchar_t *abs, size_t abs_cap);

/* Test seam: the model behind the sidebar, for --smoke's scan/order checks. */
const xie_vault *xie_tree_vault(const xie_tree *tree); /* test seam */

#endif /* XIE_UI_TREE_H */
