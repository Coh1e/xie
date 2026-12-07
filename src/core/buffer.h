/* qm_buffer — the canonical document text.
 *
 * Pure C, no Windows dependency (qm_core layer, see ADR-0003).
 * v1 keeps a flat byte array: edits are O(n) because the whole text is
 * shifted, which is fine up to a few MB and keeps the model auditable.
 * A gap buffer or piece table can replace this file without touching callers. */
#ifndef QM_CORE_BUFFER_H
#define QM_CORE_BUFFER_H

#include <stddef.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} qm_buffer;

void qm_buf_init(qm_buffer *b);
void qm_buf_free(qm_buffer *b);

/* Replace content. Returns 0 on success. */
int qm_buf_set(qm_buffer *b, const char *src, size_t n);
/* Insert src[0..n) at byte offset pos (clamped). Returns 0 on success. */
int qm_buf_insert(qm_buffer *b, size_t pos, const char *src, size_t n);
/* Delete n bytes at pos (clamped). Returns 0 on success. */
int qm_buf_delete(qm_buffer *b, size_t pos, size_t n);

/* Line helpers: byte offsets of the line containing pos. */
size_t qm_buf_line_begin(const qm_buffer *b, size_t pos);
size_t qm_buf_line_end(const qm_buffer *b, size_t pos);

#endif /* QM_CORE_BUFFER_H */
