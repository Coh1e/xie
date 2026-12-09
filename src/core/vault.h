/* The vault: the one root directory the tree shows, and the minimal tree
 * derived from it (ADR-0004).
 *
 * Everything here is scoped to one vault root; `xie_vault` is that root's
 * model (paths + rows + collapse set). The window widget is `src/ui/tree.c`.
 *
 * Pure C, no Windows dependency (ADR-0003). The platform layer scans the disk
 * into a list of relative `.md` paths; this module owns everything that does
 * not need the file system: which paths the tree may show, how directories are
 * ordered, which rows are visible under the collapse set, and whether a path
 * is inside the root (the "outside file" rule).
 *
 * Paths are UTF-16 (wchar_t on Windows) and backslash separated, relative to
 * the root. The core must not include windows.h, so <wchar.h> supplies the
 * width, exactly as document.h does. */
#ifndef XIE_CORE_VAULT_H
#define XIE_CORE_VAULT_H

#include <stddef.h>
#include <wchar.h>

/* One scan result: every `.md` under the root, as a path relative to it.
 * Order is the scanner's; the tree sorts the rows itself. */
typedef struct {
    wchar_t **items;
    size_t count;
    size_t cap;
} xie_vault_paths;

void xie_vault_paths_init(xie_vault_paths *paths);
void xie_vault_paths_free(xie_vault_paths *paths);
int xie_vault_paths_add(xie_vault_paths *paths, const wchar_t *rel);

/* 1 when a file name is a Markdown file: extension `.md`, ASCII case
 * insensitive. `.md` alone (a hidden file with no stem) is not one. */
int xie_vault_is_markdown(const wchar_t *name);

/* 1 when the relative path may appear in the tree: no hidden directory (a
 * component starting with `.` covers `.git`), no `..`, no absolute path. The
 * scanner prunes these directories before descending; the tree checks again so
 * a stale or foreign scan cannot sneak one in. The file component is not
 * checked for a leading dot: hidden files are still notes. */
int xie_vault_path_allowed(const wchar_t *rel);

/* 1 when `path` is `root` itself or below it. ASCII case-insensitive, `/` and
 * `\` equivalent; a sibling with a matching prefix (`C:\notes2`) is outside. */
int xie_vault_path_inside(const wchar_t *root, const wchar_t *path);

/* The relative path of `path` under `root`, written to `out` (empty for the
 * root itself, `/` normalized to `\`). Returns 1 when inside, 0 when not. */
int xie_vault_rel_of_path(const wchar_t *root, const wchar_t *path, wchar_t *out, size_t cap);

/* One node of the tree. `rel` is the path the scanner and the collapse set use;
 * `name` is the last component shown on the row. */
typedef struct xie_vault_node {
    wchar_t *name;
    wchar_t *rel;
    int is_dir;
    struct xie_vault_node *parent;
    struct xie_vault_node **kids;
    size_t nkids;
    size_t kids_cap;
} xie_vault_node;

/* A row the tree view draws, in visible order. Pointers are owned by the
 * vault and valid until the next mutation. */
typedef struct {
    const wchar_t *name;
    const wchar_t *rel;
    int depth;
    int is_dir;
    int expanded; /* directories only */
} xie_vault_row;

/* The tree plus its visible rows plus the collapse set. The collapse set is
 * keyed by relative directory path and survives a rescan: the tree module
 * rebuilds the symbols, the user's open/closed choices stay. */
typedef struct {
    xie_vault_node *root;
    xie_vault_row *rows;
    size_t nrows;
    size_t rows_cap;
    wchar_t **collapsed;
    size_t ncollapsed;
    size_t collapsed_cap;
} xie_vault;

void xie_vault_init(xie_vault *vault);
void xie_vault_free(xie_vault *vault);

/* Replace the tree with one built from `paths`; order does not matter. Paths
 * that are not allowed or not Markdown are ignored. The collapse set is
 * preserved. Returns 0 on success, -1 on allocation failure. */
int xie_vault_set_paths(xie_vault *vault, const xie_vault_paths *paths);

/* Rebuild the visible rows from the tree and the collapse set. Returns 0 on
 * success, -1 on allocation failure (the row list is left empty). */
int xie_vault_flatten(xie_vault *vault);

const xie_vault_row *xie_vault_row_at(const xie_vault *vault, size_t index);
size_t xie_vault_row_count(const xie_vault *vault);

/* Collapse state. `xie_vault_collapsed` is 1 when the directory at `rel` is
 * closed; a path that is not in the tree simply has no effect on the rows.
 * Set/clear return 0 on success, -1 when the new rows could not be built. */
int xie_vault_collapsed(const xie_vault *vault, const wchar_t *rel);
int xie_vault_set_collapsed(xie_vault *vault, const wchar_t *rel, int collapsed);
int xie_vault_clear_collapsed(xie_vault *vault);
size_t xie_vault_collapsed_count(const xie_vault *vault);
const wchar_t *xie_vault_collapsed_at(const xie_vault *vault, size_t index);

#endif /* XIE_CORE_VAULT_H */
