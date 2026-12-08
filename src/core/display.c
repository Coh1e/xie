/* Display model: turns source text + block table into preview rows (ADR-0012).
 *
 * The block table already tiles the text; this file only decides what each
 * block looks like once its markers are stripped. Rows are parsed lazily, one
 * block at a time, so a 1 MB document does not pay for rows nobody sees. */
#include "display.h"

#include <stdlib.h>
#include <string.h>

#include "grow.h"

/* ------------------------------------------------------------ text builder */

/* A growable UTF-8 string with a trailing NUL. `cap` is bytes, not characters. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} sbuf;

static int sb_put(sbuf *b, const char *s, size_t n)
{
    if (n == 0) return 0;
    if (xie_grow((void **)&b->data, &b->cap, b->len + n + 1, 1) != 0) return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
    return 0;
}

static int sb_ch(sbuf *b, char c)
{
    return sb_put(b, &c, 1);
}

/* --------------------------------------------------------------- styled text */

/* Display text plus the inline runs that style parts of it. */
typedef struct {
    sbuf text;
    xie_display_run *runs;
    size_t nruns;
    size_t cap;
} styled;

static int styled_run(styled *s, size_t start, size_t len, unsigned int style)
{
    if (len == 0) return 0;
    if (xie_grow((void **)&s->runs, &s->cap, s->nruns + 1, sizeof(xie_display_run)) != 0) {
        return -1;
    }
    s->runs[s->nruns].start = start;
    s->runs[s->nruns].len = len;
    s->runs[s->nruns].style = style;
    s->nruns++;
    return 0;
}

/* Make sure an empty result still owns a NUL-terminated string, so callers do
 * not have to special-case "this heading had no text". */
static void styled_finish(styled *s)
{
    if (!s->text.data) sb_put(&s->text, "", 0);
    if (!s->text.data) {
        s->text.data = (char *)malloc(1);
        if (s->text.data) {
            s->text.data[0] = 0;
            s->text.cap = 1;
        }
    }
}

static void styled_free(styled *s)
{
    free(s->text.data);
    free(s->runs);
    memset(s, 0, sizeof(*s));
}

/* ---------------------------------------------------------------- inline scan */

static int is_blank_byte(char c);

/* Escapable ASCII punctuation, CommonMark's set. */
static int ascii_punct(unsigned char c)
{
    return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) ||
           (c >= 0x7B && c <= 0x7E);
}

/* Find `needle` in s[from..n). Returns n when absent. */
static size_t find_bytes(const char *s, size_t from, size_t n, const char *needle, size_t m)
{
    if (m == 0 || from >= n || n - from < m) return n;
    for (size_t i = from; i + m <= n; i++) {
        if (memcmp(s + i, needle, m) == 0) return i;
    }
    return n;
}

/* Find a '*' delimiter of exactly `len` stars, skipping runs of other lengths.
 * Searching for a single '*' inside "**" would close an emphasis too early. */
static size_t find_stars(const char *s, size_t from, size_t n, size_t len)
{
    for (size_t i = from; i < n;) {
        if (s[i] != '*') {
            i++;
            continue;
        }
        size_t run = 1;
        while (i + run < n && s[i + run] == '*') run++;
        if (run == len) return i;
        i += run;
    }
    return n;
}

/* Scan s[0..n) into display text + runs. Markers are removed; malformed or
 * unclosed ones stay as literal text. Deliberately not full CommonMark:
 * emphasis does not cross a source line, nested links are not recognised, and
 * entities / images / HTML are left as text. See ADR-0012. */
static int scan_inline(styled *out, const char *s, size_t n, int depth)
{
    if (depth > 4) return sb_put(&out->text, s, n);

    size_t i = 0;
    while (i < n) {
        char c = s[i];

        if (c == '\\' && i + 1 < n && ascii_punct((unsigned char)s[i + 1])) {
            if (sb_ch(&out->text, s[i + 1]) != 0) return -1;
            i += 2;
            continue;
        }

        if (c == '`') {
            size_t open = 1;
            while (i + open < n && s[i + open] == '`') open++;
            size_t close = n;
            for (size_t j = i + open; j + open <= n;) {
                if (s[j] != '`') {
                    j++;
                    continue;
                }
                size_t run = 1;
                while (j + run < n && s[j + run] == '`') run++;
                if (run == open) {
                    close = j;
                    break;
                }
                j += run;
            }
            if (close < n) {
                size_t start = out->text.len;
                if (sb_put(&out->text, s + i + open, close - (i + open)) != 0) return -1;
                if (styled_run(out, start, out->text.len - start, XIE_RUN_CODE) != 0) return -1;
                i = close + open;
            } else {
                if (sb_put(&out->text, s + i, open) != 0) return -1;
                i += open;
            }
            continue;
        }

        if (c == '*') {
            size_t open = 1;
            while (i + open < n && s[i + open] == '*') open++;
            size_t use = open >= 3 ? 3 : open;
            unsigned int style = use == 3   ? (XIE_RUN_STRONG | XIE_RUN_EMPH)
                                 : use == 2 ? XIE_RUN_STRONG
                                            : XIE_RUN_EMPH;
            /* Flanking rules, simplified: an opener must be followed by text and
             * a closer preceded by it. Without this "2 * 3 * 4" would italicise
             * the middle. */
            int opener = i + use < n && !is_blank_byte(s[i + use]);
            size_t close = n;
            if (opener) {
                close = find_stars(s, i + use, n, use);
                while (close < n && close > i + use && is_blank_byte(s[close - 1])) {
                    close = find_stars(s, close + use, n, use);
                }
            }
            if (close < n && close > i + use) {
                size_t start = out->text.len;
                if (scan_inline(out, s + i + use, close - (i + use), depth + 1) != 0) return -1;
                if (styled_run(out, start, out->text.len - start, style) != 0) return -1;
                i = close + use;
            } else {
                if (sb_put(&out->text, s + i, use) != 0) return -1;
                i += use;
            }
            continue;
        }

        if (c == '~' && i + 1 < n && s[i + 1] == '~') {
            int opener = i + 2 < n && !is_blank_byte(s[i + 2]);
            size_t close = n;
            if (opener) {
                close = find_bytes(s, i + 2, n, "~~", 2);
                while (close < n && close > i + 2 && is_blank_byte(s[close - 1])) {
                    close = find_bytes(s, close + 2, n, "~~", 2);
                }
            }
            if (close < n && close > i + 2) {
                size_t start = out->text.len;
                if (scan_inline(out, s + i + 2, close - (i + 2), depth + 1) != 0) return -1;
                if (styled_run(out, start, out->text.len - start, XIE_RUN_STRIKE) != 0) return -1;
                i = close + 2;
            } else {
                if (sb_put(&out->text, s + i, 2) != 0) return -1;
                i += 2;
            }
            continue;
        }

        if (c == '[') {
            size_t mid = find_bytes(s, i + 1, n, "](", 2);
            if (mid < n) {
                size_t close = find_bytes(s, mid + 2, n, ")", 1);
                if (close < n) {
                    size_t start = out->text.len;
                    if (scan_inline(out, s + i + 1, mid - (i + 1), depth + 1) != 0) return -1;
                    if (styled_run(out, start, out->text.len - start, XIE_RUN_LINK) != 0) return -1;
                    i = close + 1;
                    continue;
                }
            }
            if (sb_ch(&out->text, '[') != 0) return -1;
            i++;
            continue;
        }

        size_t plain = i;
        while (plain < n) {
            char d = s[plain];
            if (d == '\\' || d == '`' || d == '*' || d == '~' || d == '[') break;
            plain++;
        }
        if (plain == i) {
            if (sb_ch(&out->text, s[i]) != 0) return -1;
            i++;
        } else {
            if (sb_put(&out->text, s + i, plain - i) != 0) return -1;
            i = plain;
        }
    }
    return 0;
}

/* Scan a finished string into the output. */
static int styled_scan(styled *out, sbuf *src)
{
    return scan_inline(out, src->data ? src->data : "", src->len, 0);
}

/* --------------------------------------------------------------- row helpers */

static int is_blank_byte(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static void span_trim(const char *s, size_t *begin, size_t *end)
{
    while (*begin < *end && is_blank_byte(s[*begin])) (*begin)++;
    while (*end > *begin && is_blank_byte(s[*end - 1])) (*end)--;
}

static xie_display_row *rows_push(xie_display_block *b)
{
    if (xie_grow((void **)&b->rows, &b->rows_cap, b->nrows + 1, sizeof(xie_display_row)) != 0) {
        return NULL;
    }
    xie_display_row *r = &b->rows[b->nrows++];
    memset(r, 0, sizeof(*r));
    return r;
}

static void row_free(xie_display_row *r)
{
    free(r->text);
    free(r->runs);
    for (size_t i = 0; i < r->ncells; i++) {
        free(r->cells[i].text);
        free(r->cells[i].runs);
    }
    free(r->cells);
    memset(r, 0, sizeof(*r));
}

static void block_rows_free(xie_display_block *b)
{
    for (size_t i = 0; i < b->nrows; i++) row_free(&b->rows[i]);
    free(b->rows);
    b->rows = NULL;
    b->nrows = 0;
    b->rows_cap = 0;
    b->parsed = 0;
}

/* Move a finished styled string into a row. */
static void styled_into_row(xie_display_row *r, styled *st)
{
    styled_finish(st);
    r->text = st->text.data;
    r->len = st->text.len;
    r->runs = st->runs;
    r->nruns = st->nruns;
    r->runs_cap = st->cap;
    memset(st, 0, sizeof(*st));
}

/* ------------------------------------------------------------ block parsing */

/* One line: [pos, *line_end), and the next line start (end when there is no
 * newline). */
static size_t line_at(const char *text, size_t end, size_t pos, size_t *line_end)
{
    size_t e = pos;
    while (e < end && text[e] != '\n') e++;
    *line_end = e;
    return e < end ? e + 1 : end;
}

static int parse_joined(xie_display_block *b, const char *text, size_t start, size_t end,
                        xie_row_kind kind, int quote)
{
    sbuf joined;
    memset(&joined, 0, sizeof(joined));

    size_t pos = start;
    int any = 0;
    while (pos < end) {
        size_t le = 0;
        size_t next = line_at(text, end, pos, &le);

        size_t a = pos;
        size_t e = le;
        if (quote) {
            size_t marker = xie_quote_marker_len(text + pos, le - pos);
            if (marker > le - pos) marker = le - pos;
            a = pos + marker;
        }
        span_trim(text, &a, &e);
        if (e > a) {
            if (any && sb_ch(&joined, ' ') != 0) goto fail;
            if (sb_put(&joined, text + a, e - a) != 0) goto fail;
            any = 1;
        }
        pos = next;
    }

    styled st;
    memset(&st, 0, sizeof(st));
    if (styled_scan(&st, &joined) != 0) {
        styled_free(&st);
        goto fail;
    }
    free(joined.data);

    xie_display_row *row = rows_push(b);
    if (!row) {
        styled_free(&st);
        return -1;
    }
    row->kind = kind;
    row->src_start = start;
    row->src_end = end;
    styled_into_row(row, &st);
    return 0;

fail:
    free(joined.data);
    return -1;
}

static int parse_heading(xie_display_block *b, const char *text, size_t start, size_t end,
                         unsigned char level)
{
    size_t le = 0;
    (void)line_at(text, end, start, &le);
    size_t a = 0, e = 0;
    if (xie_heading_parse(text + start, le - start, &a, &e) == 0) {
        a = start;
        e = le;
    } else {
        a += start;
        e += start;
    }

    styled st;
    memset(&st, 0, sizeof(st));
    if (scan_inline(&st, text + a, e - a, 0) != 0) {
        styled_free(&st);
        return -1;
    }

    xie_display_row *row = rows_push(b);
    if (!row) {
        styled_free(&st);
        return -1;
    }
    row->kind = XIE_ROW_HEADING;
    row->level = level;
    row->src_start = start;
    row->src_end = le;
    styled_into_row(row, &st);
    return 0;
}

/* Ordered marker value ("12." -> 12). */
static unsigned int ordered_number(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    unsigned int v = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        if (v < 100000u) v = v * 10u + (unsigned int)(s[i] - '0');
        i++;
    }
    return v;
}

/* A GFM task marker: "[ ] " / "[x] " (checked) or with the bracket at the end of
 * the item. Returns the number of bytes to skip, 0 when it is not one; *checked
 * gets the state. */
static size_t task_marker(const char *s, size_t n, int *checked)
{
    if (n < 3 || s[0] != '[' || s[2] != ']') return 0;
    if (s[1] != ' ' && s[1] != 'x' && s[1] != 'X') return 0;
    if (n > 3 && s[3] != ' ' && s[3] != '\t') return 0;

    size_t skip = 3;
    if (skip < n && (s[skip] == ' ' || s[skip] == '\t')) skip++;
    *checked = s[1] != ' ';
    return skip;
}

static int parse_list_block(xie_display_block *b, const char *text, size_t start, size_t end)
{
    size_t pos = start;
    while (pos < end) {
        size_t le = 0;
        size_t next = line_at(text, end, pos, &le);
        size_t linelen = le - pos;

        size_t marker = xie_list_marker_len(text + pos, linelen);
        if (marker == 0) {
            /* The scanner merges only item lines; a zero marker here means the
             * two rules disagree. Keep the text visible as a paragraph row
             * instead of silently dropping it. */
            xie_display_row *row = rows_push(b);
            if (!row) return -1;
            styled st;
            memset(&st, 0, sizeof(st));
            size_t a = pos, e = le;
            span_trim(text, &a, &e);
            if (scan_inline(&st, text + a, e - a, 0) != 0) {
                styled_free(&st);
                return -1;
            }
            row->kind = XIE_ROW_PARAGRAPH;
            row->src_start = pos;
            row->src_end = le;
            styled_into_row(row, &st);
            pos = next;
            continue;
        }

        size_t indent = xie_indent_cols(text + pos, linelen, NULL);
        size_t first = 0;
        while (first < linelen && (text[pos + first] == ' ' || text[pos + first] == '\t')) first++;
        char mark = text[pos + first];
        int ordered = mark >= '0' && mark <= '9';
        unsigned int number = ordered ? ordered_number(text + pos, linelen) : 0;

        size_t a = pos + marker;
        size_t e = le;
        while (a < e && (text[a] == ' ' || text[a] == '\t')) a++;

        int checked = 0;
        size_t skip = task_marker(text + a, e - a, &checked);
        if (skip > 0) {
            a += skip;
            while (a < e && (text[a] == ' ' || text[a] == '\t')) a++;
        }
        span_trim(text, &a, &e);

        styled st;
        memset(&st, 0, sizeof(st));
        if (scan_inline(&st, text + a, e - a, 0) != 0) {
            styled_free(&st);
            return -1;
        }

        xie_display_row *row = rows_push(b);
        if (!row) {
            styled_free(&st);
            return -1;
        }
        row->kind = skip > 0 ? XIE_ROW_TASK : XIE_ROW_LIST;
        row->marker = ordered ? XIE_LIST_ORDERED : XIE_LIST_BULLET;
        row->number = number;
        row->checked = checked ? 1 : 0;
        row->indent = indent;
        row->src_start = pos;
        row->src_end = le;
        styled_into_row(row, &st);
        pos = next;
    }
    return 0;
}

static int parse_code_block(xie_display_block *b, const char *text, size_t start, size_t end)
{
    size_t pos = 0;
    size_t first_end = 0;
    (void)line_at(text, end, start, &first_end);
    char marker = xie_fence_open(text + start, first_end - start);

    pos = start;
    while (pos < end) {
        size_t le = 0;
        size_t next = line_at(text, end, pos, &le);
        int is_first = pos == start;
        int is_last = next >= end;

        if (is_first && marker != 0) {
            pos = next;
            continue;
        }
        if (is_last && marker != 0 && xie_fence_close(text + pos, le - pos, marker)) break;

        size_t e = le;
        if (e > pos && text[e - 1] == '\r') e--;

        xie_display_row *row = rows_push(b);
        if (!row) return -1;
        row->kind = XIE_ROW_CODE;
        row->src_start = pos;
        row->src_end = le;
        row->len = e - pos;
        row->text = (char *)malloc(row->len + 1);
        if (!row->text) return -1;
        if (row->len) memcpy(row->text, text + pos, row->len);
        row->text[row->len] = 0;
        pos = next;
    }
    return 0;
}

/* Split a table line into cell spans (positions relative to `line`). Leading and
 * trailing pipes are optional and not cells; spaces around cells are trimmed.
 * Backslash-escaped pipes are not supported (ADR-0012). */
typedef struct {
    size_t *starts;
    size_t *ends;
    size_t count;
} cell_spans;

static void cells_free(cell_spans *c)
{
    free(c->starts);
    free(c->ends);
    memset(c, 0, sizeof(*c));
}

static int split_cells(const char *line, size_t len, cell_spans *out)
{
    memset(out, 0, sizeof(*out));

    size_t a = 0, e = len;
    span_trim(line, &a, &e);
    if (a < e && line[a] == '|') a++;
    if (e > a && line[e - 1] == '|') e--;

    size_t count = 0;
    for (size_t i = a; i <= e; i++) {
        if (i == e || line[i] == '|') count++;
    }
    if (count == 0) return 0;

    out->starts = (size_t *)malloc(count * sizeof(size_t));
    out->ends = (size_t *)malloc(count * sizeof(size_t));
    if (!out->starts || !out->ends) {
        cells_free(out);
        return -1;
    }

    size_t cell = a;
    for (size_t i = a; i <= e; i++) {
        if (i != e && line[i] != '|') continue;
        size_t s = cell, t = i;
        span_trim(line, &s, &t);
        out->starts[out->count] = s;
        out->ends[out->count] = t;
        out->count++;
        cell = i + 1;
    }
    return 0;
}

/* Column alignment from a delimiter cell ("---", ":---:", "---:"). */
static xie_align cell_align(const char *s, size_t n)
{
    size_t a = 0, e = n;
    span_trim(s, &a, &e);
    if (e <= a) return XIE_ALIGN_LEFT;
    int left = s[a] == ':';
    int right = s[e - 1] == ':';
    if (left && right) return XIE_ALIGN_CENTER;
    if (right) return XIE_ALIGN_RIGHT;
    return XIE_ALIGN_LEFT;
}

static int fill_cell(xie_display_cell *cell, const char *s, size_t len, xie_align align, int header)
{
    styled st;
    memset(&st, 0, sizeof(st));
    if (scan_inline(&st, s, len, 0) != 0) {
        styled_free(&st);
        return -1;
    }
    if (header && styled_run(&st, 0, st.text.len, XIE_RUN_STRONG) != 0) {
        styled_free(&st);
        return -1;
    }
    styled_finish(&st);
    cell->text = st.text.data;
    cell->len = st.text.len;
    cell->runs = st.runs;
    cell->nruns = st.nruns;
    cell->runs_cap = st.cap;
    cell->align = align;
    return 0;
}

static int table_row_push(xie_display_block *b, const char *line, size_t line_start,
                          size_t line_end, const cell_spans *spans, size_t ncols,
                          const xie_align *aligns, int header)
{
    xie_display_row *row = rows_push(b);
    if (!row) return -1;
    row->kind = XIE_ROW_TABLE;
    row->header = header ? 1 : 0;
    row->src_start = line_start;
    row->src_end = line_end;
    row->ncells = ncols;
    row->cells = (xie_display_cell *)calloc(ncols, sizeof(xie_display_cell));
    if (!row->cells) return -1;

    for (size_t c = 0; c < ncols; c++) {
        const char *cell = "";
        size_t len = 0;
        if (c < spans->count) {
            cell = line + spans->starts[c];
            len = spans->ends[c] - spans->starts[c];
        }
        if (fill_cell(&row->cells[c], cell, len, aligns[c], header) != 0) return -1;
    }
    return 0;
}

static int parse_table_block(xie_display_block *b, const char *text, size_t start, size_t end)
{
    if (start >= end) return 0;

    size_t le = 0;
    size_t line_start = start;
    size_t next = line_at(text, end, start, &le);

    cell_spans header;
    if (split_cells(text + line_start, le - line_start, &header) != 0) return -1;
    size_t ncols = header.count ? header.count : 1;

    xie_align *aligns = (xie_align *)calloc(ncols, sizeof(xie_align));
    if (!aligns) {
        cells_free(&header);
        return -1;
    }

    /* The delimiter row is the second line; it is not drawn, only read for the
     * column alignments. */
    int rc = 0;
    size_t pos = next;
    if (pos < end) {
        size_t dstart = pos;
        next = line_at(text, end, pos, &le);
        cell_spans delim;
        if (split_cells(text + dstart, le - dstart, &delim) == 0) {
            for (size_t c = 0; c < ncols; c++) {
                if (c < delim.count) {
                    aligns[c] = cell_align(text + dstart + delim.starts[c],
                                           delim.ends[c] - delim.starts[c]);
                }
            }
            cells_free(&delim);
        }
        pos = next;
    }

    if (rc == 0) {
        rc = table_row_push(b, text + line_start, line_start, le, &header, ncols, aligns, 1);
    }
    cells_free(&header);

    while (rc == 0 && pos < end) {
        size_t bstart = pos;
        next = line_at(text, end, pos, &le);
        cell_spans cells;
        if (split_cells(text + bstart, le - bstart, &cells) == 0) {
            rc = table_row_push(b, text + bstart, bstart, le, &cells, ncols, aligns, 0);
            cells_free(&cells);
        }
        pos = next;
    }

    free(aligns);
    return rc;
}

/* --------------------------------------------------------------- dispatching */

static int parse_block_rows(xie_display *d, xie_display_block *b)
{
    const char *text = d->text;
    size_t start = b->src_start;
    size_t end = b->src_end;

    switch (b->kind) {
    case XIE_BLOCK_HEADING:
        return parse_heading(b, text, start, end, b->level);
    case XIE_BLOCK_QUOTE:
        return parse_joined(b, text, start, end, XIE_ROW_QUOTE, 1);
    case XIE_BLOCK_LIST:
        return parse_list_block(b, text, start, end);
    case XIE_BLOCK_CODE:
        return parse_code_block(b, text, start, end);
    case XIE_BLOCK_TABLE:
        return parse_table_block(b, text, start, end);
    case XIE_BLOCK_HR: {
        xie_display_row *row = rows_push(b);
        if (!row) return -1;
        row->kind = XIE_ROW_RULE;
        row->src_start = start;
        row->src_end = end;
        return 0;
    }
    case XIE_BLOCK_BLANK: {
        /* A run of blank lines is spacing: one row, no text. */
        size_t le = 0;
        (void)line_at(text, end, start, &le);
        xie_display_row *row = rows_push(b);
        if (!row) return -1;
        row->kind = XIE_ROW_BLANK;
        row->src_start = start;
        row->src_end = le;
        return 0;
    }
    case XIE_BLOCK_PARAGRAPH:
    default:
        return parse_joined(b, text, start, end, XIE_ROW_PARAGRAPH, 0);
    }
}

/* ------------------------------------------------------------------ model */

static uint32_t block_hash(const char *text, const xie_block *b)
{
    uint32_t h = 2166136261u;
    for (size_t i = b->start; i < b->end; i++) {
        h ^= (unsigned char)text[i];
        h *= 16777619u;
    }
    h ^= (uint32_t)b->kind;
    h *= 16777619u;
    h ^= (uint32_t)b->level;
    h *= 16777619u;
    return h;
}

void xie_display_init(xie_display *d)
{
    memset(d, 0, sizeof(*d));
}

void xie_display_free(xie_display *d)
{
    if (!d) return;
    for (size_t i = 0; i < d->count; i++) block_rows_free(&d->blocks[i]);
    free(d->blocks);
    memset(d, 0, sizeof(*d));
}

int xie_display_build(xie_display *d, const char *text, size_t len, const xie_blocks *b)
{
    if (!d) return -1;

    for (size_t i = 0; i < d->count; i++) block_rows_free(&d->blocks[i]);
    free(d->blocks);
    d->blocks = NULL;
    d->count = 0;
    d->cap = 0;
    d->text = text ? text : "";
    d->len = text ? len : 0;

    if (!b || b->count == 0) return 0;
    if (xie_grow((void **)&d->blocks, &d->cap, b->count, sizeof(xie_display_block)) != 0) {
        return -1;
    }
    memset(d->blocks, 0, b->count * sizeof(xie_display_block));

    for (size_t i = 0; i < b->count; i++) {
        const xie_block *src = &b->items[i];
        xie_display_block *dst = &d->blocks[i];
        dst->kind = src->kind;
        dst->level = src->level;
        dst->src_start = src->start;
        dst->src_end = src->end;
        dst->first_line = src->first_line;
        dst->last_line = src->last_line;
        dst->hash = block_hash(d->text, src);
        dst->parsed = 0;
    }
    d->count = b->count;
    return 0;
}

const xie_display_block *xie_display_ready(xie_display *d, size_t index)
{
    if (!d || index >= d->count) return NULL;
    xie_display_block *b = &d->blocks[index];
    if (!b->parsed) {
        if (parse_block_rows(d, b) != 0) {
            block_rows_free(b);
            return NULL;
        }
        b->parsed = 1;
    }
    return b;
}
