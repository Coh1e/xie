/* Display model: what the preview draws, derived from the text and the block
 * table (ADR-0012).
 *
 * One display block per source block, in the same order, so a block index is a
 * valid scroll anchor on both sides. Each block is parsed into display rows on
 * demand: a 1 MB document has tens of thousands of blocks, and only the blocks
 * the viewport touches are ever drawn.
 *
 * Pure C: no windows.h, no DWrite (ADR-0003). The renderer turns rows into
 * IDWriteTextLayouts; this file only decides what the text says. */
#ifndef XIE_CORE_DISPLAY_H
#define XIE_CORE_DISPLAY_H

#include "blocks.h"

#include <stddef.h>
#include <stdint.h>

/* What a display row is. The block marker itself is not drawn: a heading row
 * holds the text after '#', a list row the item text, and so on. */
typedef enum {
    XIE_ROW_PARAGRAPH = 0, /* body text; consecutive source lines joined */
    XIE_ROW_HEADING,       /* level in xie_display_row.level */
    XIE_ROW_QUOTE,         /* one paragraph for the whole quote block */
    XIE_ROW_LIST,          /* one item; marker kind and number on the row */
    XIE_ROW_TASK,          /* one item; checked state on the row */
    XIE_ROW_CODE,          /* one source line of code, fences removed */
    XIE_ROW_TABLE,         /* one table row; cells split out */
    XIE_ROW_RULE,          /* thematic break: no text */
    XIE_ROW_BLANK          /* blank source line: spacing, no text */
} xie_row_kind;

typedef enum {
    XIE_LIST_BULLET = 0, /* - * + */
    XIE_LIST_ORDERED     /* 1. 2) */
} xie_list_kind;

/* Inline run styles. They are independent: a run may be strong and emphasised,
 * and the renderer only changes the property each flag names, so overlapping
 * runs (bold inside italic) compose. */
enum {
    XIE_RUN_STRONG = 1u << 0,
    XIE_RUN_EMPH = 1u << 1,
    XIE_RUN_CODE = 1u << 2,
    XIE_RUN_STRIKE = 1u << 3,
    XIE_RUN_LINK = 1u << 4
};

/* A styled range of a row's or cell's display text. start/len are byte offsets
 * into that text (UTF-8), not source offsets. */
typedef struct {
    size_t start;
    size_t len;
    unsigned int style; /* XIE_RUN_* */
} xie_display_run;

/* Table cell alignment, from the delimiter row. */
enum { XIE_ALIGN_LEFT = 0, XIE_ALIGN_CENTER, XIE_ALIGN_RIGHT };

typedef struct {
    char *text; /* UTF-8, NUL-terminated; never NULL when parsed */
    size_t len;
    xie_display_run *runs;
    size_t nruns;
    size_t runs_cap;     /* internal growth capacity */
    unsigned char align; /* xie align enum */
} xie_display_cell;

typedef struct {
    xie_row_kind kind;
    unsigned char level;   /* heading level 1..6, else 0 */
    unsigned char marker;  /* xie_list_kind for LIST/TASK */
    unsigned char checked; /* 1 when a task item is checked */
    unsigned char header;  /* 1 for a table's header row */
    unsigned int number;   /* ordered list marker value; 0 elsewhere */
    size_t indent;         /* marker indentation in columns */
    size_t src_start;      /* source bytes this row covers, newline excluded */
    size_t src_end;

    char *text; /* display text, NULL for RULE/BLANK rows */
    size_t len;
    xie_display_run *runs;
    size_t nruns;
    size_t runs_cap;

    xie_display_cell *cells; /* table row only */
    size_t ncells;
} xie_display_row;

typedef struct {
    xie_block_kind kind; /* the source block's kind */
    unsigned char level;
    size_t src_start; /* source range, identical to the block's */
    size_t src_end;
    size_t first_line; /* source line range, for height estimates */
    size_t last_line;
    uint32_t hash; /* FNV-1a over the source bytes, kind and level */

    xie_display_row *rows; /* parsed on first use (xie_display_ready) */
    size_t nrows;
    size_t rows_cap;
    int parsed;
} xie_display_block;

typedef struct {
    const char *text; /* borrowed: valid until the next build or free */
    size_t len;
    xie_display_block *blocks;
    size_t count;
    size_t cap;
} xie_display;

void xie_display_init(xie_display *d);
void xie_display_free(xie_display *d);

/* Rebuild the block descriptors from the block table. Rows stay unparsed; the
 * descriptor hash covers the block's source bytes so the renderer can reuse
 * layouts for blocks whose text did not change. Returns 0 on success. */
int xie_display_build(xie_display *d, const char *text, size_t len, const xie_blocks *b);

/* Parse and return one block's rows on first use. NULL when the index is out of
 * range or the allocation failed. The pointer is valid until the next build or
 * free. Test seam: the smoke harness reads rows back through this. */
const xie_display_block *xie_display_ready(xie_display *d, size_t index);

#endif /* XIE_CORE_DISPLAY_H */
