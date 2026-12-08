#include "buffer.h"

#include <stdlib.h>
#include <string.h>

#include "grow.h"

void xie_buf_init(xie_buffer *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void xie_buf_free(xie_buffer *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buf_reserve(xie_buffer *b, size_t need)
{
    return xie_grow((void **)&b->data, &b->cap, need, 1);
}

int xie_buf_set(xie_buffer *b, const char *src, size_t n)
{
    if (buf_reserve(b, n + 1) != 0) return -1;
    if (n) memcpy(b->data, src, n);
    b->len = n;
    b->data[n] = '\0';
    return 0;
}

int xie_buf_insert(xie_buffer *b, size_t pos, const char *src, size_t n)
{
    if (n == 0) return 0;
    if (pos > b->len) pos = b->len;
    if (buf_reserve(b, b->len + n + 1) != 0) return -1;

    memmove(b->data + pos + n, b->data + pos, b->len - pos);
    memcpy(b->data + pos, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

int xie_buf_delete(xie_buffer *b, size_t pos, size_t n)
{
    if (pos >= b->len || n == 0) return 0;
    if (n > b->len - pos) n = b->len - pos;

    memmove(b->data + pos, b->data + pos + n, b->len - pos - n);
    b->len -= n;
    b->data[b->len] = '\0';
    return 0;
}

size_t xie_buf_line_begin(const xie_buffer *b, size_t pos)
{
    if (pos > b->len) pos = b->len;
    while (pos > 0 && b->data[pos - 1] != '\n') pos--;
    return pos;
}

size_t xie_buf_line_end(const xie_buffer *b, size_t pos)
{
    if (pos > b->len) pos = b->len;
    while (pos < b->len && b->data[pos] != '\n' && b->data[pos] != '\r') pos++;
    return pos;
}

xie_eol xie_eol_detect(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '\n') continue;
        size_t crs = 0;
        while (crs < i && s[i - 1 - crs] == '\r') crs++;
        /* Any CR before the LF means CRLF. Only the last CR of the run is the
         * line ending, but a run is either one CR (the pair) or has a CR before
         * it (that blank line), so counting rather than comparing is enough. */
        return crs ? XIE_EOL_CRLF : XIE_EOL_LF;
    }
    return XIE_EOL_LF;
}

size_t xie_eol_to_lf(const char *s, size_t n, size_t off, char *out)
{
    /* A CR before an LF is a line ending in either style, so decoding folds it
     * whatever the file's dominant style is: the buffer holds no line ending
     * but \n. The style only decides which files are written back with CRLF. */
    int has_newline = 0;
    for (size_t k = off; k < n; k++) {
        if (s[k] == '\n') {
            has_newline = 1;
            break;
        }
    }

    /* Drop the last CR of each run that ends at an LF: that one is the line
     * ending of a CRLF pair. A CR before it in the run is text, and so is a CR
     * in a text with no newline at all: those are what keep a file containing
     * such a CR byte-identical across open and save. */
    size_t wr = 0;
    size_t i = off;
    while (i < n) {
        if (s[i] != '\r') {
            out[wr++] = s[i++];
            continue;
        }

        size_t crs = 0;
        while (i + crs < n && s[i + crs] == '\r') crs++;
        int before_lf = (i + crs < n && s[i + crs] == '\n');
        size_t keep = crs;
        if (has_newline && before_lf) keep = crs - 1;
        for (size_t k = 0; k < keep; k++) out[wr++] = '\r';
        i += crs;
    }
    return wr;
}

int xie_buf_normalize_eol(xie_buffer *b)
{
    if (!b->data || b->len == 0) return 0;

    /* Shrinking in place: output is never longer than input. */
    b->len = xie_eol_to_lf(b->data, b->len, 0, b->data);
    b->data[b->len] = '\0';
    return 0;
}
