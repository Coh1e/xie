#include "blocks.h"

#include <string.h>

#include "grow.h"

void xie_blocks_init(xie_blocks *b)
{
    b->items = NULL;
    b->count = 0;
    b->cap = 0;
}

void xie_blocks_free(xie_blocks *b)
{
    free(b->items);
    b->items = NULL;
    b->count = 0;
    b->cap = 0;
}

/* A line of the document, as the scanner sees it. Bundled so the ten
 * predicates below take one argument instead of (text, begin, end). */
typedef struct {
    const char *s;
    size_t begin;
    size_t end;
} line_view;

static int push_block(xie_blocks *b, xie_block_kind kind, unsigned char level, size_t start,
                      size_t end, size_t first_line, size_t last_line)
{
    if (end <= start) return 0;
    if (xie_grow((void **)&b->items, &b->cap, b->count + 1, sizeof(xie_block)) != 0) {
        return -1;
    }
    b->items[b->count].kind = kind;
    b->items[b->count].level = level;
    b->items[b->count].start = start;
    b->items[b->count].end = end;
    b->items[b->count].first_line = first_line;
    b->items[b->count].last_line = last_line;
    b->count++;
    return 0;
}

static size_t line_end_of(const char *t, size_t len, size_t pos)
{
    while (pos < len && t[pos] != '\n') pos++;
    return pos;
}

static int line_is_blank(const line_view *l)
{
    for (size_t i = l->begin; i < l->end; i++) {
        char c = l->s[i];
        if (c != ' ' && c != '\t' && c != '\r') return 0;
    }
    return 1;
}

static size_t indent_of(const line_view *l)
{
    return xie_indent_cols(l->s + l->begin, l->end - l->begin, NULL);
}

static size_t content_start(const line_view *l)
{
    size_t i = l->begin;
    while (i < l->end && (l->s[i] == ' ' || l->s[i] == '\t')) i++;
    return i;
}

/* ``` or ~~~, three or more, at most three columns of indentation. */
static int is_fence_open(const line_view *l, char *marker)
{
    char c = xie_fence_open(l->s + l->begin, l->end - l->begin);
    if (c == 0) return 0;
    *marker = c;
    return 1;
}

/* A closing fence: >= 3 of the same marker, nothing else but whitespace. */
static int is_fence_close(const line_view *l, char marker)
{
    return xie_fence_close(l->s + l->begin, l->end - l->begin, marker);
}

/* Number of '#' in an ATX heading (1..6), or 0 when the line is not one. */
static int heading_level(const line_view *l)
{
    return xie_heading_parse(l->s + l->begin, l->end - l->begin, NULL, NULL);
}

static int is_hr(const line_view *l)
{
    if (indent_of(l) > 3) return 0;
    size_t i = content_start(l);
    if (i >= l->end) return 0;

    char c = l->s[i];
    if (c != '-' && c != '*' && c != '_') return 0;

    int marks = 0;
    for (; i < l->end; i++) {
        char ch = l->s[i];
        if (ch == c)
            marks++;
        else if (ch == ' ' || ch == '\t' || ch == '\r')
            continue;
        else
            return 0;
    }
    return marks >= 3;
}

static int is_quote(const line_view *l)
{
    return xie_quote_marker_len(l->s + l->begin, l->end - l->begin) > 0;
}

/* A list item line: at most three columns of indentation, then a bullet or an
 * ordered marker, then a space. The renderer colors the marker through the same
 * rule, so the scanner and the painter cannot disagree about what a list item
 * is. A tab counts as four columns. */
static int is_list_item(const line_view *l)
{
    return xie_list_marker_len(l->s + l->begin, l->end - l->begin) > 0;
}

/* A GFM delimiter row: -, :, | and spaces, at least three dashes, and at least
 * one pipe (the header row had one, so a pipe-less "---" stays a thematic
 * break). */
static int is_table_separator(const line_view *l)
{
    if (indent_of(l) > 3) return 0;

    int dashes = 0, pipes = 0;
    for (size_t i = l->begin; i < l->end; i++) {
        char c = l->s[i];
        if (c == '-')
            dashes++;
        else if (c == '|')
            pipes++;
        else if (c == ':' || c == ' ' || c == '\t' || c == '\r')
            continue;
        else
            return 0;
    }
    return dashes >= 3 && pipes >= 1;
}

static int line_has_pipe(const line_view *l)
{
    for (size_t i = l->begin; i < l->end; i++) {
        if (l->s[i] == '|') return 1;
    }
    return 0;
}

typedef struct {
    int fence; /* 0 = outside, otherwise the fence marker character */
    int table; /* inside a GFM table: rows continue until a blank/non-pipe line */
} scan_state;

static xie_block_kind classify(const char *t, size_t len, const line_view *l, scan_state *st,
                               unsigned char *level)
{
    char marker = 0;
    *level = 0;

    if (st->fence) {
        if (is_fence_close(l, (char)st->fence)) st->fence = 0;
        return XIE_BLOCK_CODE;
    }

    if (line_is_blank(l)) {
        st->table = 0;
        return XIE_BLOCK_BLANK;
    }

    if (st->table) {
        if (line_has_pipe(l)) return XIE_BLOCK_TABLE;
        st->table = 0;
    }

    int heading = heading_level(l);
    if (heading) {
        *level = (unsigned char)heading;
        return XIE_BLOCK_HEADING;
    }
    if (is_hr(l)) return XIE_BLOCK_HR;
    if (is_quote(l)) return XIE_BLOCK_QUOTE;
    if (is_list_item(l)) return XIE_BLOCK_LIST;

    /* Table start: a row with a pipe whose next line is a delimiter row. */
    if (line_has_pipe(l) && l->end < len && t[l->end] == '\n') {
        line_view next;
        next.s = t;
        next.begin = l->end + 1;
        next.end = line_end_of(t, len, next.begin);
        if (is_table_separator(&next)) {
            st->table = 1;
            return XIE_BLOCK_TABLE;
        }
    }

    if (is_fence_open(l, &marker)) {
        st->fence = marker;
        return XIE_BLOCK_CODE;
    }

    return XIE_BLOCK_PARAGRAPH;
}

/* Only these kinds absorb following lines of the same kind. */
static const unsigned char k_merges[XIE_BLOCK_BLANK + 1] = {
    [XIE_BLOCK_PARAGRAPH] = 1, [XIE_BLOCK_QUOTE] = 1, [XIE_BLOCK_LIST] = 1,    [XIE_BLOCK_CODE] = 1,
    [XIE_BLOCK_TABLE] = 1,     [XIE_BLOCK_BLANK] = 1, [XIE_BLOCK_HEADING] = 0, [XIE_BLOCK_HR] = 0,
};

static int merges_with(xie_block_kind a, xie_block_kind b)
{
    return a == b && k_merges[a];
}

int xie_blocks_build(xie_blocks *b, const char *text, size_t len)
{
    b->count = 0;
    if (!text || len == 0) return 0;

    scan_state st;
    st.fence = 0;
    st.table = 0;

    xie_block_kind current = XIE_BLOCK_PARAGRAPH;
    unsigned char current_level = 0;
    size_t current_start = 0;
    size_t current_first_line = 0;
    size_t line_no = 0;
    int have_current = 0;

    size_t pos = 0;
    while (pos < len) {
        line_view l;
        l.s = text;
        l.begin = pos;
        l.end = line_end_of(text, len, pos);

        unsigned char level = 0;
        xie_block_kind kind = classify(text, len, &l, &st, &level);

        if (!have_current) {
            current = kind;
            current_level = level;
            current_start = pos;
            current_first_line = line_no;
            have_current = 1;
        } else if (!merges_with(current, kind)) {
            if (push_block(b, current, current_level, current_start, pos, current_first_line,
                           line_no - 1) != 0) {
                return -1;
            }
            current = kind;
            current_level = level;
            current_start = pos;
            current_first_line = line_no;
        }

        line_no++;
        pos = (l.end < len) ? l.end + 1 : len;
    }

    if (have_current && push_block(b, current, current_level, current_start, len,
                                   current_first_line, line_no ? line_no - 1 : 0) != 0) {
        return -1;
    }
    return 0;
}

size_t xie_list_marker_len(const char *text, size_t len)
{
    if (!text || len == 0) return 0;

    /* The same shape the scanner uses to recognise a list item: at most three
     * columns of indentation, then a bullet or an ordered marker, then a
     * space. A tab counts as four columns (blocks.c indent_of). */
    size_t i = 0, col = 0;
    while (i < len && (text[i] == ' ' || text[i] == '\t')) {
        col += text[i] == '\t' ? 4 : 1;
        i++;
    }
    if (col > 3 || i >= len) return 0;

    char c = text[i];
    if (c == '-' || c == '*' || c == '+') {
        if (i + 1 >= len || (text[i + 1] != ' ' && text[i + 1] != '\t')) return 0;
        return i + 1;
    }
    if (c >= '0' && c <= '9') {
        size_t j = i;
        while (j < len && text[j] >= '0' && text[j] <= '9') j++;
        if (j >= len || (text[j] != '.' && text[j] != ')')) return 0;
        if (j + 1 >= len || (text[j + 1] != ' ' && text[j + 1] != '\t')) return 0;
        return j + 1;
    }
    return 0;
}

const xie_block *xie_block_at_line(const xie_blocks *b, size_t line)
{
    size_t lo = 0, hi = b->count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (b->items[mid].last_line < line)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < b->count ? &b->items[lo] : NULL;
}

/* ------------------------------------------------------------- row markers */

/* Skip up to three columns of indentation (a tab counts as four). Returns the
 * first content byte; *cols gets the column count. */
static size_t row_content_start(const char *t, size_t len, size_t *cols)
{
    return xie_indent_cols(t, len, cols);
}

size_t xie_indent_cols(const char *text, size_t len, size_t *content)
{
    size_t i = 0, col = 0;
    if (!text) {
        if (content) *content = 0;
        return 0;
    }
    while (i < len && (text[i] == ' ' || text[i] == '\t')) {
        col += text[i] == '\t' ? 4 : 1;
        i++;
    }
    if (content) *content = i;
    return col;
}

int xie_heading_parse(const char *text, size_t len, size_t *start, size_t *end)
{
    if (!text) return 0;

    size_t col = 0;
    size_t i = row_content_start(text, len, &col);
    if (col > 3) return 0;

    size_t hashes = 0;
    while (i < len && text[i] == '#') {
        i++;
        hashes++;
    }
    if (hashes == 0 || hashes > 6) return 0;
    if (i < len && text[i] != ' ' && text[i] != '\t' && text[i] != '\r') return 0;

    while (i < len && (text[i] == ' ' || text[i] == '\t')) i++;
    size_t text_start = i;

    /* Trailing spaces are not text. A trailing '#' run is a closing sequence
     * only when a space separates it from the text (CommonMark); otherwise the
     * hashes are part of the heading. */
    size_t e = len;
    while (e > 0 && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) e--;
    size_t run_end = e;
    while (e > 0 && text[e - 1] == '#') e--;
    if (e < run_end && e > 0 && (text[e - 1] == ' ' || text[e - 1] == '\t')) {
        while (e > 0 && (text[e - 1] == ' ' || text[e - 1] == '\t')) e--;
    } else {
        e = run_end;
    }
    if (e < text_start) e = text_start;

    if (start) *start = text_start;
    if (end) *end = e;
    return (int)hashes;
}

size_t xie_quote_marker_len(const char *text, size_t len)
{
    if (!text) return 0;

    size_t col = 0;
    size_t i = row_content_start(text, len, &col);
    if (col > 3 || i >= len || text[i] != '>') return 0;
    i++;
    if (i < len && text[i] == ' ') i++; /* at most one space belongs to the marker */
    return i;
}

char xie_fence_open(const char *text, size_t len)
{
    if (!text) return 0;

    size_t col = 0;
    size_t i = row_content_start(text, len, &col);
    if (col > 3 || i >= len) return 0;

    char c = text[i];
    if (c != '`' && c != '~') return 0;

    size_t n = 0;
    while (i < len && text[i] == c) {
        i++;
        n++;
    }
    return n >= 3 ? c : 0;
}

int xie_fence_close(const char *text, size_t len, char marker)
{
    if (!text || marker == 0) return 0;

    size_t col = 0;
    size_t i = row_content_start(text, len, &col);
    if (col > 3) return 0;

    size_t n = 0;
    while (i < len && text[i] == marker) {
        i++;
        n++;
    }
    if (n < 3) return 0;

    while (i < len && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r')) i++;
    return i == len;
}
