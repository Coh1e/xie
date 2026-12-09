/* Vault model: the minimal tree behind the sidebar (ADR-0004).
 *
 * The platform scanner produces relative `.md` paths; this module decides what
 * the tree shows and the order it shows it in. No Windows calls: the same
 * model is exercised by test_core on the console and by the window. */
#include "vault.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One relative path has to fit the fixed prefix/name scratch below and the
 * UI's path buffers. A longer path is skipped, not allowed to fail the whole
 * scan: one unreadable corner must not empty the tree. */
#define XIE_VAULT_PATH_MAX 1024

/* ---------------------------------------------------------------- helpers */

static int is_sep(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

/* ASCII-only case folding. The note-key rule is the same (GLOSSARY: 笔记键);
 * non-ASCII names compare by code unit, which is what Windows does for the
 * scripts this app targets. */
static wchar_t fold(wchar_t c)
{
    if (c >= L'A' && c <= L'Z') return (wchar_t)(c - L'A' + L'a');
    return c;
}

/* Paths compare with `/` and `\` equivalent; names never contain either, so
 * the same helper is safe for both. */
static wchar_t fold_path(wchar_t c)
{
    if (is_sep(c)) return L'\\';
    return fold(c);
}

static int equal_fold(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b) {
        if (fold_path(*a) != fold_path(*b)) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int compare_fold_key(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b) {
        wchar_t ca = fold_path(*a);
        wchar_t cb = fold_path(*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    return *a == *b ? 0 : (*a == 0 ? -1 : 1);
}

/* Order used for rows and for the collapse set. The fold comparison decides
 * first; an exact tie (only reachable with two names that differ by case)
 * keeps the order stable. */
static int compare_fold(const wchar_t *a, const wchar_t *b)
{
    const wchar_t *pa = a;
    const wchar_t *pb = b;
    while (*pa && *pb) {
        wchar_t ca = fold_path(*pa);
        wchar_t cb = fold_path(*pb);
        if (ca != cb) return ca < cb ? -1 : 1;
        pa++;
        pb++;
    }
    if (*pa == 0 && *pb == 0) {
        /* Exact code-unit tie break so qsort is deterministic. */
        return wcscmp(a, b);
    }
    return *pa == 0 ? -1 : 1;
}

static wchar_t *copy_string(const wchar_t *s)
{
    size_t n = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!p) return NULL;
    memcpy(p, s, (n + 1) * sizeof(wchar_t));
    return p;
}

/* Length of `root` with trailing separators removed, except that a root made
 * only of separators keeps one. `C:\` becomes `C:`; containment then still
 * requires the next path byte to be a separator, so `C:\notes` cannot match
 * `C:notes` by accident. */
static size_t root_length(const wchar_t *root)
{
    size_t n = wcslen(root);
    while (n > 0 && is_sep(root[n - 1])) n--;
    if (n == 0 && root[0]) n = 1;
    return n;
}

static int prefix_equal_fold(const wchar_t *s, const wchar_t *prefix, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (fold_path(s[i]) != fold_path(prefix[i])) return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------- paths */

void xie_vault_paths_init(xie_vault_paths *paths)
{
    if (!paths) return;
    memset(paths, 0, sizeof(*paths));
}

void xie_vault_paths_free(xie_vault_paths *paths)
{
    if (!paths) return;
    for (size_t i = 0; i < paths->count; i++) free(paths->items[i]);
    free(paths->items);
    memset(paths, 0, sizeof(*paths));
}

int xie_vault_paths_add(xie_vault_paths *paths, const wchar_t *rel)
{
    if (!paths || !rel) return -1;
    if (paths->count == paths->cap) {
        size_t next = paths->cap ? paths->cap * 2 : 64;
        wchar_t **items = (wchar_t **)realloc(paths->items, next * sizeof(*items));
        if (!items) return -1;
        paths->items = items;
        paths->cap = next;
    }
    wchar_t *copy = copy_string(rel);
    if (!copy) return -1;
    paths->items[paths->count++] = copy;
    return 0;
}

int xie_vault_is_markdown(const wchar_t *name)
{
    if (!name) return 0;
    size_t n = wcslen(name);
    if (n < 4) return 0;
    return name[n - 3] == L'.' && fold(name[n - 2]) == L'm' && fold(name[n - 1]) == L'd';
}

int xie_vault_path_allowed(const wchar_t *rel)
{
    if (!rel || !*rel) return 0;
    if (is_sep(rel[0])) return 0;
    if (wcschr(rel, L':')) return 0; /* drive-relative, or a name Windows forbids */

    size_t n = wcslen(rel);
    if (is_sep(rel[n - 1])) return 0;
    for (size_t k = 0; k + 1 < n; k++) {
        if (is_sep(rel[k]) && is_sep(rel[k + 1])) return 0; /* doubled separator */
    }

    size_t i = 0;
    while (i < n) {
        while (i < n && is_sep(rel[i])) i++;
        if (i >= n) break;
        size_t start = i;
        while (i < n && !is_sep(rel[i])) i++;
        size_t len = i - start;

        /* Is there another component after this one? */
        size_t j = i;
        while (j < n && is_sep(rel[j])) j++;
        int last = j >= n;

        if (len == 1 && rel[start] == L'.') return 0;
        if (len == 2 && rel[start] == L'.' && rel[start + 1] == L'.') return 0;
        if (!last && rel[start] == L'.') return 0; /* .git and every hidden dir */
    }
    return 1;
}

int xie_vault_path_inside(const wchar_t *root, const wchar_t *path)
{
    if (!root || !path || !*root || !*path) return 0;
    size_t rl = root_length(root);
    size_t pl = wcslen(path);
    if (pl < rl) return 0;
    if (!prefix_equal_fold(path, root, rl)) return 0;
    if (pl == rl) return 1;
    return is_sep(path[rl]) ? 1 : 0;
}

int xie_vault_rel_of_path(const wchar_t *root, const wchar_t *path, wchar_t *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (!xie_vault_path_inside(root, path)) return 0;

    size_t rl = root_length(root);
    size_t start = rl;
    size_t pl = wcslen(path);
    while (start < pl && is_sep(path[start])) start++;

    size_t used = 0;
    for (size_t i = start; i < pl && used + 1 < cap; i++) {
        out[used++] = is_sep(path[i]) ? L'\\' : path[i];
    }
    out[used] = 0;
    return 1;
}

/* ---------------------------------------------------------------- tree */

static xie_vault_node *node_new(const wchar_t *name, const wchar_t *rel, int is_dir)
{
    xie_vault_node *node = (xie_vault_node *)calloc(1, sizeof(*node));
    if (!node) return NULL;
    node->name = copy_string(name);
    node->rel = copy_string(rel);
    node->is_dir = is_dir;
    if (!node->name || !node->rel) {
        free(node->name);
        free(node->rel);
        free(node);
        return NULL;
    }
    return node;
}

static void node_free(xie_vault_node *node)
{
    if (!node) return;
    for (size_t i = 0; i < node->nkids; i++) node_free(node->kids[i]);
    free(node->kids);
    free(node->name);
    free(node->rel);
    free(node);
}

static int node_add_kid(xie_vault_node *parent, xie_vault_node *kid)
{
    if (parent->nkids == parent->kids_cap) {
        size_t next = parent->kids_cap ? parent->kids_cap * 2 : 8;
        xie_vault_node **kids = (xie_vault_node **)realloc(parent->kids, next * sizeof(*kids));
        if (!kids) return -1;
        parent->kids = kids;
        parent->kids_cap = next;
    }
    kid->parent = parent;
    parent->kids[parent->nkids++] = kid;
    return 0;
}

static xie_vault_node *node_find_dir(xie_vault_node *parent, const wchar_t *name)
{
    for (size_t i = 0; i < parent->nkids; i++) {
        if (parent->kids[i]->is_dir && equal_fold(parent->kids[i]->name, name)) {
            return parent->kids[i];
        }
    }
    return NULL;
}

/* Directories before files, then by name. */
static int child_compare(const void *pa, const void *pb)
{
    const xie_vault_node *a = *(const xie_vault_node *const *)pa;
    const xie_vault_node *b = *(const xie_vault_node *const *)pb;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    return compare_fold(a->name, b->name);
}

static void node_sort_kids(xie_vault_node *node)
{
    if (node->nkids > 1) {
        qsort(node->kids, node->nkids, sizeof(*node->kids), child_compare);
    }
    for (size_t i = 0; i < node->nkids; i++) node_sort_kids(node->kids[i]);
}

/* One path -> tree nodes. `rel` is the path being inserted; the caller has
 * checked that it is allowed and Markdown. */
static int tree_insert(xie_vault_node *root, const wchar_t *rel)
{
    size_t n = wcslen(rel);
    size_t i = 0;
    xie_vault_node *cur = root;
    wchar_t prefix[1024];
    size_t used = 0;
    prefix[0] = 0;

    while (i < n) {
        size_t start = i;
        while (i < n && !is_sep(rel[i])) i++;
        size_t len = i - start;
        size_t j = i;
        while (j < n && is_sep(rel[j])) j++;
        int last = j >= n;

        if (len >= 1024) return -1;
        wchar_t name[1024];
        memcpy(name, rel + start, len * sizeof(wchar_t));
        name[len] = 0;

        if (used + (used ? 1 : 0) + len >= 1024) return -1;
        if (used) prefix[used++] = L'\\';
        memcpy(prefix + used, name, len * sizeof(wchar_t));
        used += len;
        prefix[used] = 0;

        if (last) {
            xie_vault_node *file = node_new(name, prefix, 0);
            if (!file) return -1;
            if (node_add_kid(cur, file) != 0) {
                node_free(file);
                return -1;
            }
            return 0;
        }

        xie_vault_node *dir = node_find_dir(cur, name);
        if (!dir) {
            dir = node_new(name, prefix, 1);
            if (!dir) return -1;
            if (node_add_kid(cur, dir) != 0) {
                node_free(dir);
                return -1;
            }
        }
        cur = dir;
        i = j;
    }
    return -1;
}

/* Path pointers sorted by the same rule rows use, so duplicate/conflicting
 * scans insert deterministically. */
static int path_compare(const void *pa, const void *pb)
{
    const wchar_t *a = *(const wchar_t *const *)pa;
    const wchar_t *b = *(const wchar_t *const *)pb;
    return compare_fold(a, b);
}

static int path_usable(const wchar_t *rel)
{
    if (!xie_vault_path_allowed(rel)) return 0;
    if (wcslen(rel) >= XIE_VAULT_PATH_MAX) return 0;
    const wchar_t *name = rel;
    for (const wchar_t *p = rel; *p; p++) {
        if (is_sep(*p)) name = p + 1;
    }
    return xie_vault_is_markdown(name);
}

static void tree_free(xie_vault *vault)
{
    node_free(vault->root);
    vault->root = NULL;
    vault->nrows = 0;
}

static int collapsed_index(const xie_vault *vault, const wchar_t *rel)
{
    size_t lo = 0;
    size_t hi = vault->ncollapsed;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = compare_fold_key(vault->collapsed[mid], rel);
        if (cmp < 0) {
            lo = mid + 1;
        } else if (cmp > 0) {
            hi = mid;
        } else {
            return (int)mid;
        }
    }
    return -1;
}

static int row_push(xie_vault *vault, const xie_vault_node *node, int depth)
{
    if (vault->nrows == vault->rows_cap) {
        size_t next = vault->rows_cap ? vault->rows_cap * 2 : 64;
        xie_vault_row *rows = (xie_vault_row *)realloc(vault->rows, next * sizeof(*rows));
        if (!rows) return -1;
        vault->rows = rows;
        vault->rows_cap = next;
    }
    xie_vault_row *row = &vault->rows[vault->nrows++];
    row->name = node->name;
    row->rel = node->rel;
    row->depth = depth;
    row->is_dir = node->is_dir;
    row->expanded = node->is_dir && collapsed_index(vault, node->rel) < 0;
    return 0;
}

static int flatten_node(xie_vault *vault, const xie_vault_node *node, int depth)
{
    for (size_t i = 0; i < node->nkids; i++) {
        const xie_vault_node *kid = node->kids[i];
        if (row_push(vault, kid, depth) != 0) return -1;
        if (kid->is_dir && collapsed_index(vault, kid->rel) < 0) {
            if (flatten_node(vault, kid, depth + 1) != 0) return -1;
        }
    }
    return 0;
}

void xie_vault_init(xie_vault *vault)
{
    if (!vault) return;
    memset(vault, 0, sizeof(*vault));
}

void xie_vault_free(xie_vault *vault)
{
    if (!vault) return;
    tree_free(vault);
    free(vault->rows);
    for (size_t i = 0; i < vault->ncollapsed; i++) free(vault->collapsed[i]);
    free(vault->collapsed);
    memset(vault, 0, sizeof(*vault));
}

int xie_vault_set_paths(xie_vault *vault, const xie_vault_paths *paths)
{
    if (!vault) return -1;

    tree_free(vault);

    xie_vault_node *root = node_new(L"", L"", 1);
    if (!root) return -1;
    vault->root = root;
    if (!paths || paths->count == 0) {
        return xie_vault_flatten(vault);
    }

    const wchar_t **sorted = (const wchar_t **)malloc(paths->count * sizeof(*sorted));
    if (!sorted) {
        tree_free(vault);
        return -1;
    }
    size_t n = 0;
    for (size_t i = 0; i < paths->count; i++) {
        if (path_usable(paths->items[i])) sorted[n++] = paths->items[i];
    }
    if (n > 1) qsort(sorted, n, sizeof(*sorted), path_compare);

    int rc = 0;
    const wchar_t *previous = NULL;
    for (size_t i = 0; i < n; i++) {
        if (previous && equal_fold(previous, sorted[i])) continue;
        if (tree_insert(root, sorted[i]) != 0) {
            rc = -1;
            break;
        }
        previous = sorted[i];
    }
    free(sorted);

    if (rc != 0) {
        tree_free(vault);
        return -1;
    }

    node_sort_kids(root);
    if (xie_vault_flatten(vault) != 0) {
        tree_free(vault);
        return -1;
    }
    return 0;
}

int xie_vault_flatten(xie_vault *vault)
{
    if (!vault) return -1;
    vault->nrows = 0;
    if (vault->root && flatten_node(vault, vault->root, 0) != 0) {
        vault->nrows = 0;
        return -1;
    }
    return 0;
}

const xie_vault_row *xie_vault_row_at(const xie_vault *vault, size_t index)
{
    if (!vault || index >= vault->nrows) return NULL;
    return &vault->rows[index];
}

size_t xie_vault_row_count(const xie_vault *vault)
{
    return vault ? vault->nrows : 0;
}

int xie_vault_collapsed(const xie_vault *vault, const wchar_t *rel)
{
    if (!vault || !rel) return 0;
    return collapsed_index(vault, rel) >= 0;
}

int xie_vault_set_collapsed(xie_vault *vault, const wchar_t *rel, int collapsed)
{
    if (!vault || !rel || !*rel) return -1;
    int index = collapsed_index(vault, rel);

    if (collapsed) {
        if (index >= 0) return 0;
        if (vault->ncollapsed == vault->collapsed_cap) {
            size_t next = vault->collapsed_cap ? vault->collapsed_cap * 2 : 16;
            wchar_t **items = (wchar_t **)realloc(vault->collapsed, next * sizeof(*items));
            if (!items) return -1;
            vault->collapsed = items;
            vault->collapsed_cap = next;
        }
        /* Insert in fold order: collapsed_index's binary search depends on it. */
        size_t at = 0;
        while (at < vault->ncollapsed && compare_fold(vault->collapsed[at], rel) < 0) at++;
        wchar_t *copy = copy_string(rel);
        if (!copy) return -1;
        memmove(&vault->collapsed[at + 1], &vault->collapsed[at],
                (vault->ncollapsed - at) * sizeof(*vault->collapsed));
        vault->collapsed[at] = copy;
        vault->ncollapsed++;
        return xie_vault_flatten(vault);
    }

    if (index < 0) return 0;
    free(vault->collapsed[index]);
    memmove(&vault->collapsed[index], &vault->collapsed[index + 1],
            (vault->ncollapsed - (size_t)index - 1) * sizeof(*vault->collapsed));
    vault->ncollapsed--;
    return xie_vault_flatten(vault);
}

int xie_vault_clear_collapsed(xie_vault *vault)
{
    if (!vault) return -1;
    for (size_t i = 0; i < vault->ncollapsed; i++) free(vault->collapsed[i]);
    free(vault->collapsed);
    vault->collapsed = NULL;
    vault->ncollapsed = 0;
    vault->collapsed_cap = 0;
    return xie_vault_flatten(vault);
}

size_t xie_vault_collapsed_count(const xie_vault *vault)
{
    return vault ? vault->ncollapsed : 0;
}

const wchar_t *xie_vault_collapsed_at(const xie_vault *vault, size_t index)
{
    if (!vault || index >= vault->ncollapsed) return NULL;
    return vault->collapsed[index];
}
