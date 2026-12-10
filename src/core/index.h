/* The link index: `[[note key]]` occurrences and the map from a key to the
 * files that own it (ADR-0004).
 *
 * Pure C, no Windows dependency (ADR-0003). The platform layer reads the files
 * and hands their text here; this module owns the syntax and the resolution
 * rules:
 *
 *  - A link is `[[key]]` on one line. The key is the text between the brackets,
 *    trimmed of spaces and tabs. v1 has no aliases (`[[a|b]]`), no anchors
 *    (`[[a#h]]`) and no path resolution (ADR-0004), so a key containing `|`,
 *    `#`, `[` or `]` is not a link at all. Empty keys are not links either.
 *  - Code is not a link: fenced blocks (``` / ~~~) and inline code spans are
 *    skipped, because a code sample may well contain brackets. Indented code
 *    blocks are not recognised (the block scanner does not treat them as code
 *    either).
 *  - A note key is the file name without `.md`; comparison is ASCII
 *    case-insensitive (GLOSSARY: 笔记键).
 *  - A key that more than one file owns is a collision: it resolves to nothing,
 *    so every reference to it is unresolved. Nothing is guessed.
 *  - Per link the index keeps byte offsets into the file text (the link and the
 *    line it sits on), not the text itself; the panel fetches the context line
 *    on demand (ADR-0004).
 *
 * Text is UTF-8, as the buffer holds it (BOM stripped, CRLF folded to LF by
 * xie_file_decode); keys are stored as UTF-16 because the note keys come from
 * UTF-16 file names and the panel draws them. */
#ifndef XIE_CORE_INDEX_H
#define XIE_CORE_INDEX_H

#include <stddef.h>
#include <wchar.h>

/* Longest key the index stores, terminator included. A Windows file name is at
 * most 255 UTF-16 units, so a longer key could never resolve; dropping it
 * bounds every key buffer. */
#define XIE_INDEX_KEY_MAX 256

/* One `[[key]]` occurrence. Offsets are bytes into the file text the index was
 * built from (the decoded text, see above). */
typedef struct {
    wchar_t *key;      /* between the brackets, trimmed, owned */
    size_t offset;     /* byte offset of the first '[' */
    size_t line_start; /* byte offset of the first byte of its line */
    size_t line_len;   /* bytes of that line, '\r' and the newline excluded */
} xie_index_link;

/* One note file: where it lives and the links it contains. `path` is relative
 * to the vault root and owned; the tree uses the same relative paths. */
typedef struct {
    wchar_t *path;
    xie_index_link *links;
    size_t nlinks;
    size_t links_cap;
} xie_index_note;

/* The index: one entry per note file, replaced as a whole when a file is
 * re-read. Lookups are linear; at 10k notes a scan is a handful of
 * milliseconds, and the UI never scans inside the input path. */
typedef struct {
    xie_index_note *notes;
    size_t count;
    size_t cap;
} xie_index;

void xie_index_init(xie_index *index);
void xie_index_free(xie_index *index);

/* Drop every note but keep the array allocation. */
void xie_index_clear(xie_index *index);

/* The note key of a relative path: its file name without the `.md` suffix,
 * returned as a slice of `rel` (not NUL-terminated) with its length in `*len`.
 * NULL when the path has no `.md` file name. The vault only hands over
 * markdown paths, so this is the key rule in one place. */
const wchar_t *xie_index_key_of_path(const wchar_t *rel, size_t *len);

/* 1 when `key` (NUL-terminated) equals the key slice `slice`/`slice_len`, ASCII
 * case-insensitive. The one implementation of the key rule: resolution and the
 * panel's backlink scan both call it, so they cannot disagree. */
int xie_index_key_matches(const wchar_t *key, const wchar_t *slice, size_t slice_len);

void xie_index_note_init(xie_index_note *note);
void xie_index_note_free(xie_index_note *note);

/* Parse `text` into a note for `rel`. `note` must be initialized and empty.
 * Returns 0 on success, -1 when out of memory (the note is left empty). */
int xie_index_parse(xie_index_note *note, const wchar_t *rel, const char *text, size_t len);

/* Merge a parsed note into the index, replacing the entry for the same path.
 * Takes ownership of the note's contents on success; on failure (-1) the note
 * is untouched and still the caller's to free. */
int xie_index_put(xie_index *index, xie_index_note *note);

/* Drop the note for `rel`. Returns 1 when one was removed, 0 when the index had
 * none. */
int xie_index_remove(xie_index *index, const wchar_t *rel);

size_t xie_index_count(const xie_index *index);
const xie_index_note *xie_index_note_at(const xie_index *index, size_t note_index);
const xie_index_note *xie_index_find(const xie_index *index, const wchar_t *rel);

/* How many files own `key`: 0 means no file, 1 is a resolution and anything
 * else is a collision. `*target` receives the only file when the count is 1,
 * NULL otherwise (including 0). Never guesses between two files. */
size_t xie_index_targets(const xie_index *index, const wchar_t *key, const xie_index_note **target);

#endif /* XIE_CORE_INDEX_H */
