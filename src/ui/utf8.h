/* UTF-8 <-> UTF-16 helpers shared by the editor and the preview.
 *
 * The editor's text is UTF-8; DWrite is UTF-16. Both files need the bytes <->
 * code-unit mapping (caret geometry, inline run ranges), so it lives in one
 * header as static functions. Pure UI layer: no DWrite types here. */
#ifndef XIE_UI_UTF8_H
#define XIE_UI_UTF8_H

#include <stddef.h>
#include <string.h>
#include <wchar.h>

/* Bytes in the UTF-8 sequence starting at s[i]. Malformed input counts as one
 * byte, so a caller can always advance. */
static inline size_t seq_len(const char *s, size_t n, size_t i)
{
    unsigned char c = (unsigned char)s[i];
    size_t l;
    if (c < 0x80)
        l = 1;
    else if ((c & 0xE0) == 0xC0)
        l = 2;
    else if ((c & 0xF0) == 0xE0)
        l = 3;
    else if ((c & 0xF8) == 0xF0)
        l = 4;
    else
        l = 1;
    if (i + l > n) l = 1;
    return l;
}

/* UTF-16 offset of the code point at byte `off`: a 4-byte UTF-8 sequence is two
 * UTF-16 units. */
static inline size_t u16_of_byte(const char *s, size_t n, size_t off)
{
    size_t i = 0, u = 0;
    if (off > n) off = n;
    while (i < off) {
        size_t l = seq_len(s, n, i);
        u += (l == 4) ? 2u : 1u;
        i += l;
    }
    return u;
}

/* Byte offset of UTF-16 unit `u16idx`, clamped to n. */
static inline size_t byte_of_u16(const char *s, size_t n, size_t u16idx)
{
    size_t i = 0, u = 0;
    while (i < n && u < u16idx) {
        size_t l = seq_len(s, n, i);
        u += (l == 4) ? 2u : 1u;
        i += l;
    }
    return i;
}

/* Decode s[0..n) into out, at most cap units. Returns units written. */
static inline size_t utf8_to_utf16(const char *s, size_t n, WCHAR *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        size_t l = seq_len(s, n, i);
        unsigned int cp;
        if (l == 1)
            cp = c;
        else if (l == 2)
            cp = ((unsigned)(c & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3Fu);
        else if (l == 3)
            cp = ((unsigned)(c & 0x0F) << 12) | (((unsigned char)s[i + 1] & 0x3Fu) << 6) |
                 ((unsigned char)s[i + 2] & 0x3Fu);
        else
            cp = ((unsigned)(c & 0x07) << 18) | (((unsigned char)s[i + 1] & 0x3Fu) << 12) |
                 (((unsigned char)s[i + 2] & 0x3Fu) << 6) | ((unsigned char)s[i + 3] & 0x3Fu);

        if (cp >= 0x10000u) {
            if (o + 2 > cap) break;
            cp -= 0x10000u;
            out[o++] = (WCHAR)(0xD800u + (cp >> 10));
            out[o++] = (WCHAR)(0xDC00u + (cp & 0x3FFu));
        } else {
            if (o + 1 > cap) break;
            out[o++] = (WCHAR)cp;
        }
        i += l;
    }
    return o;
}

/* Encode w[0..n) into out, at most cap bytes. Returns bytes written. */
static inline size_t utf16_to_utf8(const WCHAR *w, size_t n, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned int cp = w[i++];
        if (cp >= 0xD800u && cp <= 0xDBFFu && i < n && w[i] >= 0xDC00u && w[i] <= 0xDFFFu) {
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (w[i] - 0xDC00u);
            i++;
        }
        unsigned char b[4];
        size_t l;
        if (cp < 0x80u) {
            b[0] = (unsigned char)cp;
            l = 1;
        } else if (cp < 0x800u) {
            b[0] = (unsigned char)(0xC0u | (cp >> 6));
            b[1] = (unsigned char)(0x80u | (cp & 0x3Fu));
            l = 2;
        } else if (cp < 0x10000u) {
            b[0] = (unsigned char)(0xE0u | (cp >> 12));
            b[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            b[2] = (unsigned char)(0x80u | (cp & 0x3Fu));
            l = 3;
        } else {
            b[0] = (unsigned char)(0xF0u | (cp >> 18));
            b[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
            b[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            b[3] = (unsigned char)(0x80u | (cp & 0x3Fu));
            l = 4;
        }
        if (o + l > cap) break;
        memcpy(out + o, b, l);
        o += l;
    }
    return o;
}

#endif /* XIE_UI_UTF8_H */
