#include "fileio.h"

#include <stdlib.h>
#include <string.h>

#include "grow.h"

void xie_file_image_init(xie_file_image *img)
{
    img->text = NULL;
    img->len = 0;
    img->eol = XIE_EOL_LF;
    img->bom = 0;
}

void xie_file_image_free(xie_file_image *img)
{
    free(img->text);
    xie_file_image_init(img);
}

int xie_file_decode(const char *bytes, size_t n, xie_file_image *img)
{
    xie_file_image_init(img);
    if (!bytes) n = 0;

    size_t off = 0;
    if (n >= 3 && memcmp(bytes, "\xEF\xBB\xBF", 3) == 0) {
        img->bom = 1;
        off = 3;
    }

    img->eol = xie_eol_detect(bytes + off, n - off);

    char *out = (char *)malloc(n - off + 1);
    if (!out) return -1;

    img->len = xie_eol_to_lf(bytes, n, off, out);
    out[img->len] = '\0';
    img->text = out;
    return 0;
}

int xie_file_encode(xie_buffer *out, const char *text, size_t n, xie_eol eol)
{
    if (!text) n = 0;

    /* Reserve the worst case once: every byte a newline, each growing by one.
     * Appending one byte at a time through xie_buf_insert would re-copy the
     * whole output on every newline, which is quadratic on a 1 MB file. */
    if (n > (size_t)-1 / 2 - 1) return -1;
    size_t room = n * (eol == XIE_EOL_CRLF ? 2 : 1) + 1;
    if (xie_buf_set(out, "", 0) != 0) return -1;
    if (xie_grow((void **)&out->data, &out->cap, room, 1) != 0) return -1;

    size_t wr = 0;
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        if (c == '\r') {
            /* A CR in the buffer is text. If an LF follows it, the pair is a
             * line ending the buffer failed to normalize, and the LF expansion
             * below supplies the CR: do not write it twice. */
            if (i + 1 >= n || text[i + 1] != '\n') out->data[wr++] = c;
            continue;
        }
        if (c == '\n' && eol == XIE_EOL_CRLF) out->data[wr++] = '\r';
        out->data[wr++] = c;
    }
    out->data[wr] = '\0';
    out->len = wr;
    return 0;
}
