#include "buffer.h"

#include <stdlib.h>
#include <string.h>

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
    if (need <= b->cap) return 0;

    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) return -1;
        cap *= 2;
    }

    char *p = (char *)realloc(b->data, cap);
    if (!p) return -1;
    b->data = p;
    b->cap = cap;
    return 0;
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
