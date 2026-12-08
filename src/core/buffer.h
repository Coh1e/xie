/* xie_buffer — the canonical document text.
 *
 * Pure C, no Windows dependency (xie_core layer, see ADR-0003).
 * v1 keeps a flat byte array: edits are O(n) because the whole text is
 * shifted, which is fine up to a few MB and keeps the model auditable.
 * A gap buffer or piece table can replace this file without touching callers. */
#ifndef XIE_CORE_BUFFER_H
#define XIE_CORE_BUFFER_H

#include <stddef.h>

/* The two line-ending styles a file can have (ADR-0008). The buffer itself
 * always stores \n; the style only matters when bytes enter or leave. */
typedef enum {
    XIE_EOL_LF = 0, /* every newline is \n */
    XIE_EOL_CRLF    /* every newline is \r\n */
} xie_eol;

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

/* Collapse CRLF line endings to LF. The buffer's only line ending is \n
 * (ADR-0008): an opened CRLF file, a WM_CHAR vk_return and a pasted CRLF blob
 * all have to arrive in the same shape, or the encoder would write \r\r\n.
 * Only the line-ending CR of each CRLF pair goes; a CR that is text stays, and
 * text with no newline is untouched, which keeps a file containing such a CR
 * byte-identical across open and save. Idempotent; the style does not matter
 * (it only decides which files are written back with CRLF). Returns 0. */
int xie_buf_normalize_eol(xie_buffer *b);

/* Style of the first newline in s[0..n): CRLF when any CR immediately precedes
 * it, LF otherwise. A run of CRs is ambiguous ("\r\r\n" is either a blank line,
 * or a line ending in a CR), and this function plus xie_eol_to_lf are the one
 * place that decides, so decode and normalize cannot disagree. LF when there
 * is no newline at all (which also means there is no style to unify to).
 * Pure. */
xie_eol xie_eol_detect(const char *s, size_t n);

/* Copy the line endings of s[off..n) to LF: of each CR run that ends at an LF,
 * the last CR (the line ending of the CRLF pair) is dropped; CRs elsewhere are
 * text. With no LF in the range, nothing is touched. Writes at most n bytes to
 * out and returns how many. `out` must hold n. */
size_t xie_eol_to_lf(const char *s, size_t n, size_t off, char *out);

#endif /* XIE_CORE_BUFFER_H */
