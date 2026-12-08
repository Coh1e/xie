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

/* The block that owns a line, or NULL when the table is empty or the line is
 * past its end. Blocks tile the lines in order, so this is a binary search. */
const xie_block *xie_block_at_line(const xie_blocks *b, size_t line);

#endif /* XIE_CORE_BLOCKS_H */
