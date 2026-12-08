#include "blocks.h"

#include <stdlib.h>
#include <string.h>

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

static int push_block(xie_blocks *b, xie_block_kind kind, size_t start, size_t end)
{
    if (end <= start) return 0;
    if (b->count == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 32;
        xie_block *p = (xie_block *)realloc(b->items, cap * sizeof(xie_block));
        if (!p) return -1;
        b->items = p;
        b->cap = cap;
    }
    b->items[b->count].kind = kind;
    b->items[b->count].start = start;
    b->items[b->count].end = end;
    b->count++;
    return 0;
}

static size_t line_end_of(const char *t, size_t len, size_t pos)
{
    while (pos < len && t[pos] != '\n') pos++;
    return pos;
}

static int line_is_blank(const char *t, size_t pos, size_t end)
{
    for (size_t i = pos; i < end; i++) {
        char c = t[i];
        if (c != ' ' && c != '\t' && c != '\r') return 0;
    }
    return 1;
}

static size_t indent_of(const char *t, size_t pos, size_t end)
{
    size_t col = 0;
    for (size_t i = pos; i < end; i++) {
        if (t[i] == ' ') col++;
        else if (t[i] == '\t') col += 4;
        else break;
    }
    return col;
}

static size_t content_start(const char *t, size_t pos, size_t end)
{
    size_t i = pos;
    while (i < end && (t[i] == ' ' || t[i] == '\t')) i++;
    return i;
}

/* ``` or ~~~, three or more, at most three columns of indentation. */
static int is_fence_open(const char *t, size_t pos, size_t end, char *marker)
{
    if (indent_of(t, pos, end) > 3) return 0;
    size_t i = content_start(t, pos, end);
    if (i >= end) return 0;
    char c = t[i];
    if (c != '`' && c != '~') return 0;
    size_t n = 0;
    while (i < end && t[i] == c) { i++; n++; }
    if (n < 3) return 0;
    *marker = c;
    return 1;
}

/* A closing fence: >= 3 of the same marker, nothing else but whitespace. */
static int is_fence_close(const char *t, size_t pos, size_t end, char marker)
{
    if (indent_of(t, pos, end) > 3) return 0;
    size_t i = content_start(t, pos, end);
    size_t n = 0;
    while (i < end && t[i] == marker) { i++; n++; }
    if (n < 3) return 0;
    while (i < end && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r')) i++;
    return i == end;
}

static int is_heading(const char *t, size_t pos, size_t end)
{
    if (indent_of(t, pos, end) > 3) return 0;
    size_t i = content_start(t, pos, end);
    size_t n = 0;
    while (i < end && t[i] == '#') { i++; n++; }
    if (n == 0 || n > 6) return 0;
    if (i >= end) return 1;
    return t[i] == ' ' || t[i] == '\t' || t[i] == '\r';
}

static int is_hr(const char *t, size_t pos, size_t end)
{
    if (indent_of(t, pos, end) > 3) return 0;
    size_t i = content_start(t, pos, end);
    if (i >= end) return 0;
    char c = t[i];
    if (c != '-' && c != '*' && c != '_') return 0;

    int marks = 0;
    for (; i < end; i++) {
        char ch = t[i];
        if (ch == c) marks++;
        else if (ch == ' ' || ch == '\t' || ch == '\r') continue;
        else return 0;
    }
    return marks >= 3;
}

static int is_quote(const char *t, size_t pos, size_t end)
{
    if (indent_of(t, pos, end) > 3) return 0;
    size_t i = content_start(t, pos, end);
    return i < end && t[i] == '>';
}

static int is_list_item(const char *t, size_t pos, size_t end)
{
    if (indent_of(t, pos, end) > 3) return 0;
    size_t i = content_start(t, pos, end);
    if (i >= end) return 0;

    char c = t[i];
    if (c == '-' || c == '*' || c == '+') {
        return i + 1 < end && (t[i + 1] == ' ' || t[i + 1] == '\t');
    }
    if (c >= '0' && c <= '9') {
        size_t j = i;
        while (j < end && t[j] >= '0' && t[j] <= '9') j++;
        if (j < end && (t[j] == '.' || t[j] == ')') && j + 1 < end &&
            (t[j + 1] == ' ' || t[j + 1] == '\t')) {
            return 1;
        }
    }
    return 0;
}

/* A GFM table delimiter row: -, :, | and spaces, at least three dashes. */
static int is_table_separator(const char *t, size_t pos, size_t end)
{
    int dashes = 0;
    for (size_t i = pos; i < end; i++) {
        char c = t[i];
        if (c == '-') dashes++;
        else if (c == '|' || c == ':' || c == ' ' || c == '\t' || c == '\r') continue;
        else return 0;
    }
    return dashes >= 3;
}

static int line_has_pipe(const char *t, size_t pos, size_t end)
{
    for (size_t i = pos; i < end; i++) {
        if (t[i] == '|') return 1;
    }
    return 0;
}

typedef struct {
    int fence; /* 0 = outside, otherwise the fence marker character */
    int table; /* inside a GFM table: rows continue until a blank/non-pipe line */
} scan_state;

static xie_block_kind classify(const char *t, size_t len, size_t pos, size_t end,
                               scan_state *st)
{
    if (st->fence) {
        if (is_fence_close(t, pos, end, (char)st->fence)) st->fence = 0;
        return XIE_BLOCK_CODE;
    }

    if (line_is_blank(t, pos, end)) {
        st->table = 0;
        return XIE_BLOCK_BLANK;
    }

    if (st->table) {
        if (line_has_pipe(t, pos, end)) return XIE_BLOCK_TABLE;
        st->table = 0;
    }

    if (is_heading(t, pos, end)) return XIE_BLOCK_HEADING;
    if (is_hr(t, pos, end)) return XIE_BLOCK_HR;

    if (is_quote(t, pos, end)) return XIE_BLOCK_QUOTE;
    if (is_list_item(t, pos, end)) return XIE_BLOCK_LIST;

    /* Table: a row containing a pipe whose next line is a delimiter row. */
    if (line_has_pipe(t, pos, end) && end < len && t[end] == '\n') {
        size_t npos = end + 1;
        size_t nend = line_end_of(t, len, npos);
        if (is_table_separator(t, npos, nend)) {
            st->table = 1;
            return XIE_BLOCK_TABLE;
        }
    }

    char marker = 0;
    if (is_fence_open(t, pos, end, &marker)) {
        st->fence = marker;
        return XIE_BLOCK_CODE;
    }

    return XIE_BLOCK_PARAGRAPH;
}

static int merges_with(xie_block_kind a, xie_block_kind b)
{
    if (a != b) return 0;
    switch (a) {
    case XIE_BLOCK_PARAGRAPH:
    case XIE_BLOCK_QUOTE:
    case XIE_BLOCK_LIST:
    case XIE_BLOCK_CODE:
    case XIE_BLOCK_TABLE:
    case XIE_BLOCK_BLANK:
        return 1;
    default:
        return 0;
    }
}

int xie_blocks_build(xie_blocks *b, const char *text, size_t len)
{
    b->count = 0;
    if (!text || len == 0) return 0;

    scan_state st;
    st.fence = 0;
    st.table = 0;

    xie_block_kind current = XIE_BLOCK_PARAGRAPH;
    size_t current_start = 0;
    int have_current = 0;

    size_t pos = 0;
    while (pos < len) {
        size_t end = line_end_of(text, len, pos);
        xie_block_kind kind = classify(text, len, pos, end, &st);

        if (!have_current) {
            current = kind;
            current_start = pos;
            have_current = 1;
        } else if (!merges_with(current, kind)) {
            if (push_block(b, current, current_start, pos) != 0) return -1;
            current = kind;
            current_start = pos;
        }

        pos = (end < len) ? end + 1 : len;
    }

    if (have_current) {
        if (push_block(b, current, current_start, len) != 0) return -1;
    }
    return 0;
}
