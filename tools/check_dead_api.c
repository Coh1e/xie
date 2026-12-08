/* xie_dead_api_check — a declared xie_* function with no caller in src/ is a
 * function that was built but never wired up (ticket #3). This is the C port of
 * the scan that used to live in tools/check.ps1, so the gate is a build target
 * instead of PowerShell.
 *
 * Usage: check_dead_api <root>
 *
 * Declarations in the src headers are collected with the same loose rule as
 * before: any xie_<ident>( token, comments included, so a prose mention can
 * register (known false positive). A "test seam" comment on the declaration
 * line or the line above opts out. The harness bodies (xie_smoke / xie_bench /
 * xie_shot) are blanked before looking for callers, because they are the test
 * harness, not product call sites. A caller is an indented line that names the
 * function immediately before a '('.
 */
#include "tool.h"

typedef struct {
    char *name;
    int seam;
    int used;
} decl;

static decl *g_decls;
static size_t g_count;
static size_t g_cap;

static wchar_t **g_headers;
static size_t g_nheaders;
static size_t g_hcap;

static wchar_t **g_sources;
static size_t g_nsources;
static size_t g_scap;

static void die_oom(void)
{
    fprintf(stderr, "out of memory\n");
    exit(2);
}

static int ident_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static int contains(const char *s, size_t n, const char *needle)
{
    size_t m = strlen(needle);
    if (m == 0 || n < m) return 0;
    for (size_t i = 0; i + m <= n; i++) {
        if (memcmp(s + i, needle, m) == 0) return 1;
    }
    return 0;
}

static void decl_record(const char *name, size_t len, int seam)
{
    for (size_t i = 0; i < g_count; i++) {
        if (strlen(g_decls[i].name) == len && memcmp(g_decls[i].name, name, len) == 0) {
            g_decls[i].seam = seam; /* last declaration wins, like the hashtable did */
            return;
        }
    }

    if (g_count == g_cap) {
        size_t next = g_cap ? g_cap * 2 : 32;
        decl *p = (decl *)realloc(g_decls, next * sizeof(*p));
        if (!p) die_oom();
        g_decls = p;
        g_cap = next;
    }

    char *copy = (char *)malloc(len + 1);
    if (!copy) die_oom();
    memcpy(copy, name, len);
    copy[len] = 0;

    g_decls[g_count].name = copy;
    g_decls[g_count].seam = seam;
    g_decls[g_count].used = 0;
    g_count++;
}

/* Collect declarations from one header. */
static void scan_declarations(const char *buf, size_t len)
{
    size_t pos = 0;
    int prev_seam = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && buf[end] != '\n') end++;
        size_t n = end - pos;
        const char *line = buf + pos;
        int seam = prev_seam || contains(line, n, "test seam");

        for (size_t i = 0; i + 4 <= n; i++) {
            if (memcmp(line + i, "xie_", 4) != 0) continue;
            if (i > 0 && ident_char((unsigned char)line[i - 1])) continue;

            size_t j = i + 4;
            while (j < n && ident_char((unsigned char)line[j])) j++;
            if (j == i + 4) continue;

            size_t k = j;
            while (k < n && (line[k] == ' ' || line[k] == '\t')) k++;
            if (k < n && line[k] == '(') decl_record(line + i, j - i, seam);
            i = j - 1;
        }

        prev_seam = contains(line, n, "test seam");
        pos = end < len ? end + 1 : len;
    }
}

/* Same rule as the old regex: an indented line, a word boundary before the name,
 * and whitespace-only between the name and '('. */
static int line_has_call(const char *line, size_t n, const char *name)
{
    if (n == 0 || (line[0] != ' ' && line[0] != '\t')) return 0;

    size_t m = strlen(name);
    for (size_t i = 0; i + m <= n; i++) {
        if (memcmp(line + i, name, m) != 0) continue;
        if (i > 0 && ident_char((unsigned char)line[i - 1])) continue;

        size_t k = i + m;
        while (k < n && (line[k] == ' ' || line[k] == '\t')) k++;
        if (k < n && line[k] == '(') return 1;
    }
    return 0;
}

static void scan_usage(const char *buf, size_t len)
{
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && buf[end] != '\n') end++;
        size_t n = end - pos;
        for (size_t i = 0; i < g_count; i++) {
            if (!g_decls[i].used && line_has_call(buf + pos, n, g_decls[i].name)) {
                g_decls[i].used = 1;
            }
        }
        pos = end < len ? end + 1 : len;
    }
}

static void blank_region(char *text, size_t from, size_t to)
{
    for (size_t i = from; i < to; i++) {
        if (text[i] != '\n') text[i] = ' ';
    }
}

/* Blank one harness definition (signature through matching brace), preserving
 * line structure so the offsets of the rest of the file do not move. */
static void strip_harness(char *text, size_t len, const char *name)
{
    size_t name_len = strlen(name);
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        size_t n = end - pos;
        const char *line = text + pos;

        size_t skip = 0;
        if (n >= 4 && memcmp(line, "int ", 4) == 0)
            skip = 4;
        else if (n >= 5 && memcmp(line, "void ", 5) == 0)
            skip = 5;

        if (skip != 0) {
            size_t p = skip;
            while (p < n && (line[p] == ' ' || line[p] == '\t')) p++;
            if (p + name_len <= n && memcmp(line + p, name, name_len) == 0) {
                size_t q = p + name_len;
                while (q < n && (line[q] == ' ' || line[q] == '\t')) q++;
                if (q < n && line[q] == '(') {
                    const char *limit = text + len;
                    const char *brace = (const char *)memchr(text + end, '{', len - end);
                    if (brace) {
                        int depth = 0;
                        const char *r = brace;
                        for (; r < limit; r++) {
                            if (*r == '{') {
                                depth++;
                            } else if (*r == '}') {
                                depth--;
                                if (depth == 0) {
                                    r++;
                                    break;
                                }
                            }
                        }
                        if (depth == 0) {
                            blank_region(text, pos, (size_t)(r - text));
                            return;
                        }
                    }
                }
            }
        }

        pos = end < len ? end + 1 : len;
    }
}

static void push_path(wchar_t ***list, size_t *count, size_t *cap, const wchar_t *path)
{
    if (*count == *cap) {
        size_t next = *cap ? *cap * 2 : 16;
        wchar_t **p = (wchar_t **)realloc(*list, next * sizeof(*p));
        if (!p) die_oom();
        *list = p;
        *cap = next;
    }
    size_t n = wcslen(path);
    wchar_t *copy = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!copy) die_oom();
    memcpy(copy, path, (n + 1) * sizeof(wchar_t));
    (*list)[(*count)++] = copy;
}

static void on_header(const wchar_t *path)
{
    if (xie_tool_has_ext(path, L".h")) push_path(&g_headers, &g_nheaders, &g_hcap, path);
}

static void on_source(const wchar_t *path)
{
    if (xie_tool_has_ext(path, L".c")) push_path(&g_sources, &g_nsources, &g_scap, path);
}

static int read_or_fail(const wchar_t *path, unsigned char **buf, size_t *len)
{
    if (xie_tool_read(path, buf, len) != 0) {
        fwprintf(stderr, L"cannot read: %ls\n", path);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const char *const harnesses[] = {"xie_smoke", "xie_bench", "xie_shot"};

    wchar_t root[1024];
    if (argc < 2 || xie_tool_root(argv[1], root, 1024) != 0) {
        fprintf(stderr, "usage: check_dead_api <root>\n");
        return 2;
    }

    wchar_t src[1024];
    _snwprintf(src, 1024, L"%ls/src", root);
    src[1023] = 0;

    xie_tool_walk(src, NULL, on_header);
    xie_tool_walk(src, NULL, on_source);

    for (size_t i = 0; i < g_nheaders; i++) {
        unsigned char *buf = NULL;
        size_t len = 0;
        if (read_or_fail(g_headers[i], &buf, &len) != 0) return 2;
        scan_declarations((const char *)buf, len);
        free(buf);
    }

    for (size_t i = 0; i < g_nsources; i++) {
        unsigned char *buf = NULL;
        size_t len = 0;
        if (read_or_fail(g_sources[i], &buf, &len) != 0) return 2;
        for (size_t h = 0; h < sizeof(harnesses) / sizeof(harnesses[0]); h++) {
            strip_harness((char *)buf, len, harnesses[h]);
        }
        scan_usage((const char *)buf, len);
        free(buf);
    }

    int dead = 0;
    for (size_t i = 0; i < g_count; i++) {
        if (g_decls[i].seam || g_decls[i].used) continue;
        printf("dead api: %s is declared but never called from src/\n", g_decls[i].name);
        dead++;
    }

    if (dead > 0) {
        printf("%d declared function(s) have no caller in src/\n", dead);
        return 1;
    }
    printf("dead api: %zu declaration(s) all have callers\n", g_count);
    return 0;
}
