/* Block scanner: splits source text into contiguous markdown blocks.
 *
 * md4c is a SAX parser and reports no source positions (inline markers are
 * consumed), so it cannot produce a block table that maps back to bytes.
 * A source editor needs exactly that mapping, so blocks are scanned here and
 * md4c arrives later, for preview rendering only. See ADR-0007.
 *
 * Contract: blocks tile the input exactly — first.start == 0, each block's
 * end == the next block's start, last.end == len. No gaps, no overlaps. */
#ifndef XIE_CORE_BLOCKS_H
#define XIE_CORE_BLOCKS_H

#include <stddef.h>

typedef enum {
    XIE_BLOCK_PARAGRAPH = 0,
    XIE_BLOCK_HEADING,
    XIE_BLOCK_QUOTE,
    XIE_BLOCK_LIST,
    XIE_BLOCK_CODE,
    XIE_BLOCK_TABLE,
    XIE_BLOCK_HR,
    XIE_BLOCK_BLANK
} xie_block_kind;

typedef struct {
    xie_block_kind kind;
    unsigned char level; /* heading level 1..6; 0 for every other kind */
    size_t start;        /* byte offset, inclusive */
    size_t end;          /* byte offset, exclusive */
    size_t first_line;   /* line index of the first line, inclusive */
    size_t last_line;    /* line index of the last line, inclusive */
} xie_block;

typedef struct {
    xie_block *items;
    size_t count;
    size_t cap;
} xie_blocks;

void xie_blocks_init(xie_blocks *b);
void xie_blocks_free(xie_blocks *b);

/* Rebuild the table. Returns 0 on success. */
int xie_blocks_build(xie_blocks *b, const char *text, size_t len);

/* Length of the list marker that starts this line ("-" / "1." plus the
 * indentation before it), or 0 when the line is not a list item. The block
 * table groups the lines; the renderer colors each line's own marker. */
size_t xie_list_marker_len(const char *text, size_t len);

/* Row-marker helpers: the display model strips these prefixes (ADR-0012) and
 * the scanner classifies with the same rules, so the preview and the editor
 * cannot disagree about where a line's text starts. Each takes one line
 * without its trailing newline. */

/* Columns of leading indentation (a space counts 1, a tab 4) and the byte
 * offset of the first non-blank byte. The scanner, the list marker and the
 * display model all share this rule. */
size_t xie_indent_cols(const char *text, size_t len, size_t *content);

/* Parse an ATX heading line: level 1..6 and the text range [*start, *end) after
 * the opening '#' run and before an optional closing '#' run. Returns 0 when
 * the line is not a heading. The display model strips the marker through this
 * same rule (ADR-0012). */
int xie_heading_parse(const char *text, size_t len, size_t *start, size_t *end);

/* Bytes of a blockquote marker: up to three columns of indent, '>' and at most
 * one space. 0 when the line is not a quote. */
size_t xie_quote_marker_len(const char *text, size_t len);

/* Fence marker character ('`' or '~') when the line opens a fenced code block,
 * 0 when it does not. xie_fence_close answers the closing line for that
 * marker. */
char xie_fence_open(const char *text, size_t len);
int xie_fence_close(const char *text, size_t len, char marker);

/* The block that owns a line, or NULL when the table is empty or the line is
 * past its end. Blocks tile the lines in order, so this is a binary search. */
const xie_block *xie_block_at_line(const xie_blocks *b, size_t line);

#endif /* XIE_CORE_BLOCKS_H */
