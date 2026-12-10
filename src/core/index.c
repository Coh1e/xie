/* The link index: `[[note key]]` syntax and key resolution (ADR-0004).
 *
 * The platform layer reads a file and hands the decoded text here; this module
 * decides what a link is and which file a key names. No Windows calls, so
 * test_core exercises the same rules the panel uses. */
#include "index.h"

#include "grow.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- helpers */

static int is_sep(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

/* ASCII-only folding: the note-key rule (GLOSSARY: 笔记键) and the vault's path
 * rule agree on it, so a key typed in one case finds a file named in the
 * other. Non-ASCII compares by code unit, as Windows does. */
static wchar_t fold(wchar_t c)
{
    if (c >= L'A' && c <= L'Z') return (wchar_t)(c - L'A' + L'a');
    return c;
}

static wchar_t fold_path(wchar_t c)
{
    return is_sep(c) ? L'\\' : fold(c);
}

static int paths_equal(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b) {
        if (fold_path(*a) != fold_path(*b)) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static wchar_t *copy_string(const wchar_t *s)
{
    size_t n = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!p) return NULL;
    memcpy(p, s, (n + 1) * sizeof(wchar_t));
    return p;
}

/* UTF-8 -> UTF-16, lenient like the editor's mirror (src/ui/utf8.h): a
 * malformed sequence counts as one unit. Returns the units written, capped at
 * `cap`. The core cannot include the UI header (ADR-0003), and a link key is a
 * handful of bytes, so the decoder is local to the core. */
static size_t decode_utf16(const char *s, size_t n, wchar_t *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n) {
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

        unsigned int cp;
        if (l == 1)
            cp = c;
        else if (l == 2)
            cp = ((unsigned)(c & 0x1Fu) << 6) | ((unsigned char)s[i + 1] & 0x3Fu);
        else if (l == 3)
            cp = ((unsigned)(c & 0x0Fu) << 12) | (((unsigned char)s[i + 1] & 0x3Fu) << 6) |
                 ((unsigned char)s[i + 2] & 0x3Fu);
        else
            cp = ((unsigned)(c & 0x07u) << 18) | (((unsigned char)s[i + 1] & 0x3Fu) << 12) |
                 (((unsigned char)s[i + 2] & 0x3Fu) << 6) | ((unsigned char)s[i + 3] & 0x3Fu);

        if (cp >= 0x10000u) {
            if (o + 2 > cap) break;
            cp -= 0x10000u;
            out[o++] = (wchar_t)(0xD800u + (cp >> 10));
            out[o++] = (wchar_t)(0xDC00u + (cp & 0x3FFu));
        } else {
            if (o + 1 > cap) break;
            out[o++] = (wchar_t)cp;
        }
        i += l;
    }
    return o;
}

/* Index of the closing bracket pair that starts at or after `from`, on the same
 * line as it. (size_t)-1 when the line ends first: a link may not span lines. */
static size_t find_close(const char *text, size_t len, size_t from)
{
    for (size_t i = from; i + 1 < len; i++) {
        if (text[i] == '\n') return (size_t)-1;
        if (text[i] == ']' && text[i + 1] == ']') return i;
    }
    return (size_t)-1;
}

/* End of the line that starts at `start`, with the '\r' of a CRLF dropped. */
static size_t line_end(const char *text, size_t len, size_t start)
{
    size_t i = start;
    while (i < len && text[i] != '\n') i++;
    if (i > start && text[i - 1] == '\r') i--;
    return i;
}

static int link_push(xie_index_note *note, const wchar_t *key, size_t key_len, size_t offset,
                     size_t line_start, size_t line_len)
{
    if (xie_grow((void **)&note->links, &note->links_cap, note->nlinks + 1, sizeof(*note->links)) !=
        0) {
        return -1;
    }
    xie_index_link *link = &note->links[note->nlinks];
    link->key = (wchar_t *)malloc((key_len + 1) * sizeof(wchar_t));
    if (!link->key) return -1;
    memcpy(link->key, key, key_len * sizeof(wchar_t));
    link->key[key_len] = 0;
    link->offset = offset;
    link->line_start = line_start;
    link->line_len = line_len;
    note->nlinks++;
    return 0;
}

/* ------------------------------------------------------------------- notes */

void xie_index_note_init(xie_index_note *note)
{
    if (!note) return;
    memset(note, 0, sizeof(*note));
}

void xie_index_note_free(xie_index_note *note)
{
    if (!note) return;
    for (size_t i = 0; i < note->nlinks; i++) free(note->links[i].key);
    free(note->links);
    free(note->path);
    memset(note, 0, sizeof(*note));
}

int xie_index_parse(xie_index_note *note, const wchar_t *rel, const char *text, size_t len)
{
    if (!note || !rel || (!text && len != 0)) return -1;
    xie_index_note_free(note);

    note->path = copy_string(rel);
    if (!note->path) return -1;
    if (len == 0) return 0;

    size_t line_start = 0;
    size_t current_line_end = 0; /* 0 means "not computed for this line yet" */
    int fence = 0;               /* inside a ``` / ~~~ block */
    size_t code_ticks = 0;       /* inside an inline span opened by this run */
    size_t i = 0;

    while (i < len) {
        if (i == line_start) {
            /* A fence line opens or closes a block and holds no links itself;
             * a code sample may well contain brackets (ADR-0004's "scan for
             * [[ only" still skips code, or a sample would become a link). */
            size_t j = line_start;
            while (j < len && (text[j] == ' ' || text[j] == '\t')) j++;
            int ticks =
                j + 2 < len && ((text[j] == '`' && text[j + 1] == '`' && text[j + 2] == '`') ||
                                (text[j] == '~' && text[j + 1] == '~' && text[j + 2] == '~'));
            if (ticks) {
                fence = !fence;
                code_ticks = 0;
                while (i < len && text[i] != '\n') i++;
                if (i < len) {
                    i++;
                    line_start = i;
                    current_line_end = 0;
                }
                continue;
            }
        }

        if (text[i] == '\n') {
            i++;
            line_start = i;
            current_line_end = 0;
            code_ticks = 0;
            continue;
        }
        if (fence) {
            i++;
            continue;
        }
        if (text[i] == '`') {
            size_t run = 0;
            while (i + run < len && text[i + run] == '`') run++;
            if (code_ticks == 0) {
                code_ticks = run;
            } else if (run >= code_ticks) {
                code_ticks = 0; /* an equal-or-longer run closes the span */
            }
            i += run;
            continue;
        }
        if (code_ticks > 0) {
            i++;
            continue;
        }
        if (text[i] != '[' || i + 1 >= len || text[i + 1] != '[') {
            i++;
            continue;
        }

        size_t close = find_close(text, len, i + 2);
        if (close == (size_t)-1) {
            /* No closing pair on this line: the brackets are text. Continue
             * one byte in, so a nested "[[[[a]]]]" still finds its inner link. */
            i += 2;
            continue;
        }

        const char *content = text + i + 2;
        size_t clen = close - (i + 2);
        size_t at = 0;
        size_t end = clen;
        while (at < end && (content[at] == ' ' || content[at] == '\t')) at++;
        while (end > at && (content[end - 1] == ' ' || content[end - 1] == '\t')) end--;

        int valid = end > at;
        for (size_t k = at; valid && k < end; k++) {
            unsigned char b = (unsigned char)content[k];
            /* No aliases, anchors or path syntax (ADR-0004); a control byte is
             * not a file name either. */
            if (b < 0x20 || b == '[' || b == ']' || b == '|' || b == '#') valid = 0;
        }

        if (valid) {
            wchar_t key[XIE_INDEX_KEY_MAX];
            size_t key_len = decode_utf16(content + at, end - at, key, XIE_INDEX_KEY_MAX);
            if (key_len == 0 || key_len >= XIE_INDEX_KEY_MAX) {
                valid = 0; /* empty, or too long to ever name a file */
            } else {
                if (current_line_end == 0) {
                    current_line_end = line_end(text, len, line_start);
                }
                if (link_push(note, key, key_len, i, line_start, current_line_end - line_start) !=
                    0) {
                    xie_index_note_free(note);
                    return -1;
                }
            }
        }

        /* A rejected pair is text; keep scanning inside it for a real link
         * ("[[a|[[b]]]]" still finds b), which is also what makes the inner
         * link of "[[[[a]]]]" countable. */
        i = valid ? close + 2 : i + 2;
    }
    return 0;
}

/* ------------------------------------------------------------------- index */

void xie_index_init(xie_index *index)
{
    if (!index) return;
    memset(index, 0, sizeof(*index));
}

void xie_index_clear(xie_index *index)
{
    if (!index) return;
    for (size_t i = 0; i < index->count; i++) xie_index_note_free(&index->notes[i]);
    index->count = 0;
}

void xie_index_free(xie_index *index)
{
    if (!index) return;
    xie_index_clear(index);
    free(index->notes);
    index->notes = NULL;
    index->cap = 0;
}

const wchar_t *xie_index_key_of_path(const wchar_t *rel, size_t *len)
{
    if (len) *len = 0;
    if (!rel || !*rel) return NULL;

    const wchar_t *name = rel;
    for (const wchar_t *p = rel; *p; p++) {
        if (is_sep(*p)) name = p + 1;
    }

    size_t n = wcslen(name);
    if (n < 4) return NULL; /* a bare ".md" has no stem */
    if (name[n - 3] != L'.' || fold(name[n - 2]) != L'm' || fold(name[n - 1]) != L'd') return NULL;

    if (len) *len = n - 3;
    return name;
}

int xie_index_put(xie_index *index, xie_index_note *note)
{
    if (!index || !note || !note->path) return -1;

    for (size_t i = 0; i < index->count; i++) {
        if (paths_equal(index->notes[i].path, note->path)) {
            xie_index_note_free(&index->notes[i]);
            index->notes[i] = *note;
            memset(note, 0, sizeof(*note));
            return 0;
        }
    }

    if (xie_grow((void **)&index->notes, &index->cap, index->count + 1, sizeof(*index->notes)) !=
        0) {
        return -1;
    }
    index->notes[index->count++] = *note;
    memset(note, 0, sizeof(*note));
    return 0;
}

int xie_index_remove(xie_index *index, const wchar_t *rel)
{
    if (!index || !rel) return 0;
    for (size_t i = 0; i < index->count; i++) {
        if (!paths_equal(index->notes[i].path, rel)) continue;
        xie_index_note_free(&index->notes[i]);
        memmove(&index->notes[i], &index->notes[i + 1],
                (index->count - i - 1) * sizeof(*index->notes));
        index->count--;
        return 1;
    }
    return 0;
}

size_t xie_index_count(const xie_index *index)
{
    return index ? index->count : 0;
}

const xie_index_note *xie_index_note_at(const xie_index *index, size_t note_index)
{
    if (!index || note_index >= index->count) return NULL;
    return &index->notes[note_index];
}

const xie_index_note *xie_index_find(const xie_index *index, const wchar_t *rel)
{
    if (!index || !rel) return NULL;
    for (size_t i = 0; i < index->count; i++) {
        if (paths_equal(index->notes[i].path, rel)) return &index->notes[i];
    }
    return NULL;
}

int xie_index_key_matches(const wchar_t *key, const wchar_t *slice, size_t slice_len)
{
    if (!key || !slice) return 0;
    size_t i = 0;
    for (; key[i] && i < slice_len; i++) {
        if (fold(key[i]) != fold(slice[i])) return 0;
    }
    return key[i] == 0 && i == slice_len;
}

size_t xie_index_targets(const xie_index *index, const wchar_t *key, const xie_index_note **target)
{
    if (target) *target = NULL;
    if (!index || !key || !*key) return 0;

    size_t count = 0;
    const xie_index_note *only = NULL;

    for (size_t i = 0; i < index->count; i++) {
        const xie_index_note *note = &index->notes[i];
        size_t key_len = 0;
        const wchar_t *note_key = xie_index_key_of_path(note->path, &key_len);
        if (!note_key || !xie_index_key_matches(key, note_key, key_len)) continue;

        count++;
        only = note;
    }

    if (count == 1 && target) *target = only;
    return count;
}
