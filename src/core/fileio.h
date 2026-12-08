/* File container <-> text buffer: UTF-8 BOM handling and end-of-line style.
 *
 * Pure C, no Windows dependency (ADR-0003). Reading and writing the bytes
 * themselves is the platform layer's job (src/ui/sysfile.c); deciding what the
 * bytes *mean* is here, so it can be tested without a desktop. See ADR-0008.
 *
 * The contract that makes "saved file is byte-identical to the editor" true:
 *   buffer text holds \n as its only line ending; a lone \r is text
 *   decode: strip BOM, record the file's EOL style, drop the CR of each CRLF
 *   encode: expand \n to the recorded style, write any CR through as text
 *
 * The CR-run rules ("\r\r\n" is ambiguous) live in xie_eol_detect and
 * xie_eol_to_lf in buffer.h, so decode and normalize cannot disagree. */
#ifndef XIE_CORE_FILEIO_H
#define XIE_CORE_FILEIO_H

#include <stddef.h>

#include "buffer.h"

typedef struct {
    char *text; /* decoded buffer text; malloc'd, empty file gives NULL/len 0 */
    size_t len;
    xie_eol eol;
    int bom; /* the file started with EF BB BF (diagnostic only, ADR-0008) */
} xie_file_image;

/* Decode a file image into text the buffer can hold.
 * Strips a leading UTF-8 BOM, picks the EOL style from the first newline that
 * occurs, and removes every \r. Returns 0 on success, -1 when out of memory
 * (in which case *img is left empty). */
int xie_file_decode(const char *bytes, size_t n, xie_file_image *img);

void xie_file_image_init(xie_file_image *img);
void xie_file_image_free(xie_file_image *img);

/* Encode buffer text into the bytes to write. Output goes to *out, which the
 * caller owns (it is replaced, not appended to). Any \r in the input is
 * dropped first, so a stray one can never produce \r\r\n.
 * Returns 0 on success, -1 when out of memory. */
int xie_file_encode(xie_buffer *out, const char *text, size_t n, xie_eol eol);

#endif /* XIE_CORE_FILEIO_H */
