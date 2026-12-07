/* xie_buffer — the canonical document text.
 *
 * Pure C, no Windows dependency (xie_core layer, see ADR-0003).
 * v1 keeps a flat byte array: edits are O(n) because the whole text is
 * shifted, which is fine up to a few MB and keeps the model auditable.
 * A gap buffer or piece table can replace this file without touching callers. */
#ifndef XIE_CORE_BUFFER_H
#define XIE_CORE_BUFFER_H

#include <stddef.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} xie_buffer;

void xie_buf_init(xie_buffer *b);
void xie_buf_free(xie_buffer *b);

/* Replace content. Returns 0 on success. */
int xie_buf_set(xie_buffer *b, const char *src, size_t n);
/* Insert src[0..n) at byte offset pos (clamped). Returns 0 on success. */
int xie_buf_insert(xie_buffer *b, size_t pos, const char *src, size_t n);
/* Delete n bytes at pos (clamped). Returns 0 on success. */
int xie_buf_delete(xie_buffer *b, size_t pos, size_t n);

/* Line helpers: byte offsets of the line containing pos. */
size_t xie_buf_line_begin(const xie_buffer *b, size_t pos);
size_t xie_buf_line_end(const xie_buffer *b, size_t pos);

#endif /* XIE_CORE_BUFFER_H */
