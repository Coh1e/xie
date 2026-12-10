/* Headless checks for the pure-C core: block table invariants and behaviour.
 * Console program: exit code 0 = all passed. No Windows UI, no DWrite. */
#include "core/blocks.h"
#include "core/buffer.h"
#include "core/display.h"
#include "core/document.h"
#include "core/fileio.h"
#include "core/index.h"
#include "core/undo.h"
#include "core/vault.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <psapi.h>

static int g_failures;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL  %s  (%s:%d)\n", what, __FILE__, __LINE__);                               \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

static void check_coverage(const char *text, size_t len, const char *label)
{
    xie_blocks b;
    xie_blocks_init(&b);
    CHECK(xie_blocks_build(&b, text, len) == 0, label);

    /* Non-empty text must produce blocks: a build that silently returns zero
     * must not pass the tiling checks by skipping them. */
    if (len > 0) CHECK(b.count > 0, "non-empty text produces blocks");
    if (len == 0) CHECK(b.count == 0, "empty text produces no blocks");

    for (size_t i = 1; i < b.count; i++) {
        CHECK(b.items[i].first_line == b.items[i - 1].last_line + 1,
              "block line ranges are consecutive");
    }

    if (b.count > 0) {
        CHECK(b.items[0].start == 0, "first block starts at 0");
        CHECK(b.items[b.count - 1].end == len, "last block ends at len");
        for (size_t i = 1; i < b.count; i++) {
            CHECK(b.items[i].start == b.items[i - 1].end, "blocks are contiguous");
        }
        for (size_t i = 0; i < b.count; i++) {
            CHECK(b.items[i].end > b.items[i].start, "blocks are non-empty");
        }
    }
    xie_blocks_free(&b);
}

static xie_block_kind kind_of(const char *text)
{
    xie_blocks b;
    xie_blocks_init(&b);
    xie_blocks_build(&b, text, strlen(text));
    xie_block_kind k = b.count ? b.items[0].kind : XIE_BLOCK_PARAGRAPH;
    xie_blocks_free(&b);
    return k;
}

static size_t count_of(const char *text)
{
    xie_blocks b;
    xie_blocks_init(&b);
    xie_blocks_build(&b, text, strlen(text));
    size_t n = b.count;
    xie_blocks_free(&b);
    return n;
}

static void test_kinds(void)
{
    CHECK(kind_of("# Title\n") == XIE_BLOCK_HEADING, "atx heading");
    CHECK(kind_of("###### deep\n") == XIE_BLOCK_HEADING, "h6 heading");
    CHECK(kind_of("####### seven\n") == XIE_BLOCK_PARAGRAPH, "seven hashes is text");
    CHECK(kind_of("plain text\n") == XIE_BLOCK_PARAGRAPH, "paragraph");
    CHECK(kind_of("---\n") == XIE_BLOCK_HR, "thematic break");
    CHECK(kind_of("***\n") == XIE_BLOCK_HR, "thematic break stars");
    CHECK(kind_of("> quoted\n") == XIE_BLOCK_QUOTE, "blockquote");
    CHECK(kind_of("- item\n") == XIE_BLOCK_LIST, "dash list");
    CHECK(kind_of("1. item\n") == XIE_BLOCK_LIST, "ordered list");
    CHECK(kind_of("\n") == XIE_BLOCK_BLANK, "blank line");
    CHECK(kind_of("```\ncode\n```\n") == XIE_BLOCK_CODE, "fenced code");
}

/* Heading level of the first block, 0 when the block is not a heading. */
static unsigned char level_of(const char *text)
{
    xie_blocks b;
    xie_blocks_init(&b);
    xie_blocks_build(&b, text, strlen(text));
    unsigned char level = b.count ? b.items[0].level : 0;
    xie_blocks_free(&b);
    return level;
}

/* The level is part of the block because structural styling sizes h1..h6 by
 * it; losing it would make every heading the same size. */
static void test_heading_levels(void)
{
    CHECK(level_of("# t\n") == 1, "h1 level");
    CHECK(level_of("### t\n") == 3, "h3 level");
    CHECK(level_of("###### t\n") == 6, "h6 level");
    CHECK(level_of("  ## t\n") == 2, "indented heading keeps its level");
    CHECK(level_of("## \n") == 2, "an empty heading still has a level");
    CHECK(level_of("####### t\n") == 0, "seven hashes has no level");
    CHECK(level_of("#nospace\n") == 0, "a hash without a space is text");
    CHECK(level_of("body\n") == 0, "a paragraph has no level");
    CHECK(level_of("> # quoted\n") == 0, "a quoted hash is not a heading");
    CHECK(level_of("```\n# code\n```\n") == 0, "a hashed line in code is not a heading");

    /* A heading splits from what follows, so the paragraph after it must not
     * inherit the level. This is the failure a level stored in the scan state
     * would produce. */
    static const char doc[] = "# t\nbody\n";
    xie_blocks b;
    xie_blocks_init(&b);
    CHECK(xie_blocks_build(&b, doc, sizeof(doc) - 1) == 0, "build heading + body");
    CHECK(b.count == 2 && b.items[0].level == 1, "the heading is level 1");
    CHECK(b.count == 2 && b.items[1].level == 0, "the paragraph after it has no level");
    xie_blocks_free(&b);
}

/* The list marker is a per-line byte range: the block table groups whole
 * lines, but the renderer colors just the "-" or "1." of each item. The range
 * includes the item's indentation, so it always starts at the line start. */
static void test_list_marker(void)
{
    CHECK(xie_list_marker_len("- item", 6) == 1, "dash marker");
    CHECK(xie_list_marker_len("* item", 6) == 1, "star marker");
    CHECK(xie_list_marker_len("+ item", 6) == 1, "plus marker");
    CHECK(xie_list_marker_len("12. item", 8) == 3, "ordered marker");
    CHECK(xie_list_marker_len("3) item", 7) == 2, "paren ordered marker");
    CHECK(xie_list_marker_len("  - item", 8) == 3, "indented marker spans the indent");
    CHECK(xie_list_marker_len("\t- item", 7) == 0, "a tab is four columns, so not a list");

    /* These are not list markers, and the renderer must not color them. */
    CHECK(xie_list_marker_len("    - deep", 10) == 0, "four columns of indent is not a list");
    CHECK(xie_list_marker_len("-nospace", 8) == 0, "a marker needs a space after it");
    CHECK(xie_list_marker_len("---", 3) == 0, "a thematic break is not a list item");
    CHECK(xie_list_marker_len("1.only", 6) == 0, "an ordered marker needs a space");
    CHECK(xie_list_marker_len("text - item", 11) == 0, "a marker only starts a line");
    CHECK(xie_list_marker_len("> - quoted", 10) == 0, "a quoted dash is not a list item");
    CHECK(xie_list_marker_len("", 0) == 0, "an empty line has no marker");

    /* Every line of a list block is an item line (the scanner merges only
     * same-kind lines), so a zero marker inside one would be a block the
     * renderer silently draws uncolored. The line starts are walked, not
     * written down, so editing the fixture cannot probe the wrong line. */
    static const char doc[] = "- one\n  1. two\n* three\n";
    xie_blocks b;
    xie_blocks_init(&b);
    CHECK(xie_blocks_build(&b, doc, sizeof(doc) - 1) == 0, "build a list block");
    CHECK(b.count == 1 && b.items[0].kind == XIE_BLOCK_LIST, "three items are one list block");
    size_t begin = 0;
    for (int i = 0; i < 3 && begin < sizeof(doc) - 1; i++) {
        size_t end = begin;
        while (end < sizeof(doc) - 1 && doc[end] != '\n') end++;
        CHECK(xie_list_marker_len(doc + begin, end - begin) > 0, "every list line has a marker");
        begin = end + 1;
    }
    xie_blocks_free(&b);
}

/* Row markers are stripped by the display model before drawing (ADR-0012).
 * These are the same rules the scanner classifies with, tested from the row's
 * side: an opening '#' run, a '>' and at most one space, a fence. */
static void test_row_markers(void)
{
    size_t start = 999, end = 999;

    CHECK(xie_heading_parse("# t", 3, &start, &end) == 1, "h1 parses");
    CHECK(start == 2 && end == 3, "h1 text starts after '# '");
    CHECK(xie_heading_parse("##  t", 5, &start, &end) == 2, "h2 parses");
    CHECK(start == 4 && end == 5, "h2 text starts after the spaces");
    CHECK(xie_heading_parse("  ### t", 7, &start, &end) == 3, "indented heading parses");
    CHECK(start == 6 && end == 7, "indented heading text range");
    CHECK(xie_heading_parse("####### t", 9, &start, &end) == 0, "seven hashes is not a heading");
    CHECK(xie_heading_parse("#t", 2, &start, &end) == 0, "a hash without a space is text");
    CHECK(xie_heading_parse("    # t", 7, &start, &end) == 0, "four columns of indent is text");
    CHECK(xie_heading_parse("> # t", 5, &start, &end) == 0, "a quoted hash is not a heading");
    CHECK(xie_heading_parse("#", 1, &start, &end) == 1, "an empty h1 parses");
    CHECK(start == 1 && end == 1, "an empty h1 has an empty text range");
    CHECK(xie_heading_parse("## ", 3, &start, &end) == 2, "a trailing space h2 parses");
    CHECK(start == 3 && end == 3, "marker and text do not overlap");

    /* Optional closing sequence: only when a space separates it from the text,
     * and never the opening run. */
    CHECK(xie_heading_parse("## title ##", 11, &start, &end) == 2, "closed heading parses");
    CHECK(start == 3 && end == 8, "closing hashes are not text");
    CHECK(xie_heading_parse("## title#", 10, &start, &end) == 2, "a glued hash stays text");
    CHECK(start == 3 && end == 10, "a glued hash is part of the text");
    CHECK(xie_heading_parse("## ###", 6, &start, &end) == 2, "a closing-only heading parses");
    CHECK(start == 3 && end == 3, "a closing-only heading has no text");
    CHECK(xie_heading_parse("## t ###   ", 11, &start, &end) == 2, "trailing spaces are stripped");
    CHECK(start == 3 && end == 4, "trailing spaces are not text");

    CHECK(xie_quote_marker_len("> x", 3) == 2, "quote marker takes one space");
    CHECK(xie_quote_marker_len(">x", 2) == 1, "a quote without a space still has text");
    CHECK(xie_quote_marker_len(">  x", 4) == 2, "only one space belongs to the marker");
    CHECK(xie_quote_marker_len("  > x", 5) == 4, "quote marker includes its indent");
    CHECK(xie_quote_marker_len(">", 1) == 1, "an empty quote has a marker");
    CHECK(xie_quote_marker_len("    > x", 7) == 0, "four columns is not a quote");
    CHECK(xie_quote_marker_len("# > x", 5) == 0, "a quoted arrow is not a quote");

    CHECK(xie_fence_open("```c", 4) == '`', "backtick fence opens");
    CHECK(xie_fence_open("~~~", 3) == '~', "tilde fence opens");
    CHECK(xie_fence_open("  ```", 5) == '`', "indented fence opens");
    CHECK(xie_fence_open("```", 3) == '`', "a bare fence opens");
    CHECK(xie_fence_open("``", 2) == 0, "two backticks is text");
    CHECK(xie_fence_open("    ```", 7) == 0, "four columns of indent is text");
    CHECK(xie_fence_open("``` x ```", 9) == '`', "a fence opens on its first run");
    CHECK(xie_fence_close("```", 3, '`') == 1, "a bare fence closes");
    CHECK(xie_fence_close("```   ", 6, '`') == 1, "a fence closes with trailing spaces");
    CHECK(xie_fence_close("```c", 4, '`') == 0, "a fence with an info string does not close");
    CHECK(xie_fence_close("~~~", 3, '`') == 0, "a fence closes only on its own marker");

    /* Indentation is one shared rule: columns for the scanner, the content
     * byte offset for the display model. */
    size_t content = 999;
    CHECK(xie_indent_cols("   x", 4, &content) == 3, "three spaces are three columns");
    CHECK(content == 3, "content starts after the three spaces");
    CHECK(xie_indent_cols("\tx", 2, &content) == 4, "a tab counts four columns");
    CHECK(content == 1, "a tab is one byte");
    CHECK(xie_indent_cols("", 0, &content) == 0, "an empty line has no indent");
    CHECK(content == 0, "an empty line has no content offset");
}

/* The display model is what the preview draws: one display block per source
 * block, source markers stripped, tables split into cells (ADR-0012). The
 * counts are checked because a preview block index doubles as a block anchor
 * for the source view. */
static int row_text_is(const xie_display_row *r, const char *want)
{
    return r && r->text && strcmp(r->text, want) == 0;
}

static const xie_display_run *row_run(const xie_display_row *r, unsigned int any_style)
{
    if (!r) return NULL;
    for (size_t i = 0; i < r->nruns; i++) {
        if ((r->runs[i].style & any_style) != 0) return &r->runs[i];
    }
    return NULL;
}

static void test_display_model(void)
{
    static const char doc[] = "# Title ##\n"
                              "\n"
                              "first line\n"
                              "second line\n"
                              "\n"
                              "> quoted\n"
                              "> again\n"
                              "\n"
                              "- alpha\n"
                              "- [ ] todo\n"
                              "- [x] done\n"
                              "\n"
                              "```c\n"
                              "int x = 1;\n"
                              "\n"
                              "```\n"
                              "\n"
                              "| a | b |\n"
                              "|---|:--:|\n"
                              "| 1 | 2 |\n"
                              "\n"
                              "---\n";

    xie_blocks blocks;
    xie_blocks_init(&blocks);
    CHECK(xie_blocks_build(&blocks, doc, sizeof(doc) - 1) == 0, "build display fixture blocks");

    xie_display d;
    xie_display_init(&d);
    CHECK(xie_display_build(&d, doc, sizeof(doc) - 1, &blocks) == 0, "build display model");
    CHECK(d.count == blocks.count, "one display block per source block");
    CHECK(blocks.count == 13, "fixture has the expected block count");

    /* Blocks are parsed on demand, not during build. */
    CHECK(d.count == 13 && d.blocks[0].parsed == 0, "rows are not parsed by build");
    const xie_display_block *b0 = xie_display_ready(&d, 0);
    CHECK(b0 != NULL && b0->parsed == 1, "ready parses a block once");
    CHECK(xie_display_ready(&d, d.count) == NULL, "ready rejects an out-of-range index");

    /* Heading: marker and closing hashes are stripped, level is kept. */
    CHECK(b0 && b0->nrows == 1, "a heading is one row");
    CHECK(b0 && b0->rows[0].kind == XIE_ROW_HEADING && b0->rows[0].level == 1,
          "heading row keeps its level");
    CHECK(b0 && row_text_is(&b0->rows[0], "Title"), "heading text drops the markers");

    /* Paragraph and quote rows join their source lines with a space. */
    const xie_display_block *b2 = xie_display_ready(&d, 2);
    CHECK(b2 && b2->kind == XIE_BLOCK_PARAGRAPH && b2->nrows == 1, "paragraph is one row");
    CHECK(b2 && row_text_is(&b2->rows[0], "first line second line"), "paragraph lines join");
    const xie_display_block *b4 = xie_display_ready(&d, 4);
    CHECK(b4 && b4->nrows == 1 && b4->rows[0].kind == XIE_ROW_QUOTE, "quote is one row");
    CHECK(b4 && row_text_is(&b4->rows[0], "quoted again"), "quote markers are stripped");

    /* List: one row per item, with task state from the checkbox marker. */
    const xie_display_block *b6 = xie_display_ready(&d, 6);
    CHECK(b6 && b6->nrows == 3, "three list items");
    CHECK(b6 && b6->rows[0].kind == XIE_ROW_LIST && b6->rows[0].marker == XIE_LIST_BULLET,
          "bullet item");
    CHECK(b6 && row_text_is(&b6->rows[0], "alpha"), "item text drops the marker");
    CHECK(b6 && b6->rows[1].kind == XIE_ROW_TASK && b6->rows[1].checked == 0, "unchecked task");
    CHECK(b6 && row_text_is(&b6->rows[1], "todo"), "task text drops the checkbox");
    CHECK(b6 && b6->rows[2].kind == XIE_ROW_TASK && b6->rows[2].checked == 1, "checked task");
    CHECK(b6 && row_text_is(&b6->rows[2], "done"), "checked task text");

    /* Code: fence lines are not rows, inner lines keep their bytes (including
     * an empty line), and no inline scanning happens. */
    const xie_display_block *b8 = xie_display_ready(&d, 8);
    CHECK(b8 && b8->nrows == 2, "fence lines are not display rows");
    CHECK(b8 && b8->rows[0].kind == XIE_ROW_CODE && row_text_is(&b8->rows[0], "int x = 1;"),
          "code line is verbatim");
    CHECK(b8 && b8->rows[1].kind == XIE_ROW_CODE && row_text_is(&b8->rows[1], ""),
          "an empty code line is still a row");

    /* Table: delimiter row dropped, cells split, alignments kept. */
    const xie_display_block *b10 = xie_display_ready(&d, 10);
    CHECK(b10 && b10->nrows == 2, "table header and one body row");
    CHECK(b10 && b10->rows[0].kind == XIE_ROW_TABLE && b10->rows[0].header == 1,
          "first table row is the header");
    CHECK(b10 && b10->rows[0].ncells == 2, "two columns");
    CHECK(b10 && b10->rows[0].ncells == 2 && strcmp(b10->rows[0].cells[0].text, "a") == 0 &&
              strcmp(b10->rows[0].cells[1].text, "b") == 0,
          "header cells");
    CHECK(b10 && b10->rows[0].cells[0].align == XIE_ALIGN_LEFT, "left column alignment");
    CHECK(b10 && b10->rows[0].cells[1].align == XIE_ALIGN_CENTER, "centre column alignment");
    CHECK(b10 && b10->rows[1].header == 0 && b10->rows[1].ncells == 2 &&
              strcmp(b10->rows[1].cells[0].text, "1") == 0 &&
              strcmp(b10->rows[1].cells[1].text, "2") == 0,
          "body cells");
    CHECK(b10 && b10->rows[0].cells[0].nruns > 0 &&
              (b10->rows[0].cells[0].runs[0].style & XIE_RUN_STRONG) != 0,
          "header cells are strong");

    /* Blank and thematic break rows carry no text. */
    const xie_display_block *b1 = xie_display_ready(&d, 1);
    CHECK(b1 && b1->nrows == 1 && b1->rows[0].kind == XIE_ROW_BLANK, "blank row");
    CHECK(b1 && b1->rows[0].text == NULL && b1->rows[0].len == 0, "blank row has no text");
    const xie_display_block *b12 = xie_display_ready(&d, 12);
    CHECK(b12 && b12->nrows == 1 && b12->rows[0].kind == XIE_ROW_RULE, "rule row");

    /* Every row's source range stays inside its block, and every non-empty
     * block has at least one row. A preview that lost a block's text would
     * leave a hole nobody can click or scroll to. */
    for (size_t i = 0; i < d.count; i++) {
        const xie_display_block *blk = xie_display_ready(&d, i);
        CHECK(blk != NULL, "every block parses");
        if (!blk) continue;
        CHECK(blk->src_start == blocks.items[i].start && blk->src_end == blocks.items[i].end,
              "display block keeps the source range");
        for (size_t r = 0; r < blk->nrows; r++) {
            CHECK(blk->rows[r].src_start >= blk->src_start && blk->rows[r].src_end <= blk->src_end,
                  "row source range stays inside the block");
            CHECK(blk->rows[r].src_start <= blk->rows[r].src_end, "row source range is ordered");
        }
    }

    xie_display_free(&d);
    xie_blocks_free(&blocks);
    CHECK(d.count == 0 && d.blocks == NULL, "free clears the model");
}

/* Edge shapes the fixtures above do not cover: an empty fenced block, an
 * unclosed fence, ordered markers, a table without outer pipes, and a heading
 * with no text. */
static void test_display_edges(void)
{
    xie_blocks blocks;
    xie_blocks_init(&blocks);
    xie_display d;
    xie_display_init(&d);

    static const char empty_code[] = "```\n```\n";
    CHECK(xie_blocks_build(&blocks, empty_code, sizeof(empty_code) - 1) == 0, "empty code blocks");
    CHECK(xie_display_build(&d, empty_code, sizeof(empty_code) - 1, &blocks) == 0,
          "empty code model");
    const xie_display_block *b = xie_display_ready(&d, 0);
    CHECK(b && b->kind == XIE_BLOCK_CODE && b->nrows == 0, "an empty fence pair has no rows");

    static const char unclosed[] = "```\ncode\n";
    CHECK(xie_blocks_build(&blocks, unclosed, sizeof(unclosed) - 1) == 0, "unclosed fence blocks");
    CHECK(xie_display_build(&d, unclosed, sizeof(unclosed) - 1, &blocks) == 0,
          "unclosed fence model");
    b = xie_display_ready(&d, 0);
    CHECK(b && b->nrows == 1 && row_text_is(&b->rows[0], "code"), "unclosed fence keeps its code");

    static const char ordered[] = "3. three\n  1) one\n";
    CHECK(xie_blocks_build(&blocks, ordered, sizeof(ordered) - 1) == 0, "ordered blocks");
    CHECK(xie_display_build(&d, ordered, sizeof(ordered) - 1, &blocks) == 0, "ordered model");
    b = xie_display_ready(&d, 0);
    CHECK(b && b->nrows == 2, "two ordered items");
    CHECK(b && b->rows[0].marker == XIE_LIST_ORDERED && b->rows[0].number == 3,
          "ordered marker keeps its number");
    CHECK(b && b->rows[1].number == 1 && b->rows[1].indent == 2, "ordered indent is columns");

    static const char pipe_table[] = "a | b\n--- | ---\nc | d\n";
    CHECK(xie_blocks_build(&blocks, pipe_table, sizeof(pipe_table) - 1) == 0, "pipe table blocks");
    CHECK(xie_display_build(&d, pipe_table, sizeof(pipe_table) - 1, &blocks) == 0,
          "pipe table model");
    b = xie_display_ready(&d, 0);
    CHECK(b && b->nrows == 2, "outer pipes are optional");
    CHECK(b && b->rows[0].ncells == 2 && strcmp(b->rows[0].cells[0].text, "a") == 0,
          "pipe-less header cells");
    CHECK(b && b->rows[1].ncells == 2 && strcmp(b->rows[1].cells[1].text, "d") == 0,
          "pipe-less body cells");

    static const char empty_heading[] = "## \n";
    CHECK(xie_blocks_build(&blocks, empty_heading, sizeof(empty_heading) - 1) == 0,
          "empty heading");
    CHECK(xie_display_build(&d, empty_heading, sizeof(empty_heading) - 1, &blocks) == 0,
          "empty heading model");
    b = xie_display_ready(&d, 0);
    CHECK(b && b->nrows == 1 && b->rows[0].kind == XIE_ROW_HEADING, "empty heading is a row");
    CHECK(b && b->rows[0].text && b->rows[0].len == 0, "empty heading has empty text");

    /* A table header with fewer cells than a body row: the extra body cell is
     * dropped, so every row of the block has the same column count. */
    static const char ragged[] = "| a |\n|---|\n| 1 | 2 |\n";
    CHECK(xie_blocks_build(&blocks, ragged, sizeof(ragged) - 1) == 0, "ragged table blocks");
    CHECK(xie_display_build(&d, ragged, sizeof(ragged) - 1, &blocks) == 0, "ragged table model");
    b = xie_display_ready(&d, 0);
    CHECK(b && b->nrows == 2 && b->rows[1].ncells == 1, "columns follow the header");

    xie_display_free(&d);
    xie_blocks_free(&blocks);
}

/* Inline markers become runs on the display text; unclosed markers stay text. */
static void test_display_inline_runs(void)
{
    static const char doc[] = "**bold** *it* `code` [site](https://x) ~~gone~~ \\*lit\\*\n";
    xie_blocks blocks;
    xie_blocks_init(&blocks);
    xie_display d;
    xie_display_init(&d);
    CHECK(xie_blocks_build(&blocks, doc, sizeof(doc) - 1) == 0, "inline fixture blocks");
    CHECK(xie_display_build(&d, doc, sizeof(doc) - 1, &blocks) == 0, "inline fixture model");

    const xie_display_block *b = xie_display_ready(&d, 0);
    CHECK(b != NULL && b->nrows == 1, "inline fixture is one row");
    const xie_display_row *r = b ? &b->rows[0] : NULL;
    CHECK(r && row_text_is(r, "bold it code site gone *lit*"), "inline markers are stripped");

    const xie_display_run *strong = row_run(r, XIE_RUN_STRONG);
    CHECK(strong && strong->start == 0 && strong->len == 4, "strong run covers bold");
    const xie_display_run *emph = row_run(r, XIE_RUN_EMPH);
    CHECK(emph && emph->start == 5 && emph->len == 2, "emphasis run covers it");
    const xie_display_run *code = row_run(r, XIE_RUN_CODE);
    CHECK(code && code->start == 8 && code->len == 4, "code run covers code");
    const xie_display_run *link = row_run(r, XIE_RUN_LINK);
    CHECK(link && link->start == 13 && link->len == 4, "link run covers the label only");
    const xie_display_run *strike = row_run(r, XIE_RUN_STRIKE);
    CHECK(strike && strike->start == 18 && strike->len == 4, "strike run covers gone");
    CHECK(strstr(r ? r->text : "", "\\") == NULL, "escapes are consumed");

    /* Nested emphasis: the parent run covers the child, and both apply. */
    static const char nested[] = "**bold *it* here**\n";
    CHECK(xie_blocks_build(&blocks, nested, sizeof(nested) - 1) == 0, "nested blocks");
    CHECK(xie_display_build(&d, nested, sizeof(nested) - 1, &blocks) == 0, "nested model");
    b = xie_display_ready(&d, 0);
    r = b ? &b->rows[0] : NULL;
    CHECK(r && row_text_is(r, "bold it here"), "nested markers are stripped");
    strong = row_run(r, XIE_RUN_STRONG);
    emph = row_run(r, XIE_RUN_EMPH);
    CHECK(strong && strong->start == 0 && strong->len == 12, "outer strong covers the whole run");
    CHECK(emph && emph->start == 5 && emph->len == 2, "inner emphasis stays a run");

    /* Unclosed markers are literal text, not swallowed. */
    static const char unclosed[] = "**open\n";
    CHECK(xie_blocks_build(&blocks, unclosed, sizeof(unclosed) - 1) == 0, "unclosed blocks");
    CHECK(xie_display_build(&d, unclosed, sizeof(unclosed) - 1, &blocks) == 0, "unclosed model");
    b = xie_display_ready(&d, 0);
    CHECK(b && row_text_is(&b->rows[0], "**open"), "an unclosed marker stays literal");

    /* A code span eats emphasis markers inside it. */
    static const char span[] = "`*x*`\n";
    CHECK(xie_blocks_build(&blocks, span, sizeof(span) - 1) == 0, "code span blocks");
    CHECK(xie_display_build(&d, span, sizeof(span) - 1, &blocks) == 0, "code span model");
    b = xie_display_ready(&d, 0);
    r = b ? &b->rows[0] : NULL;
    CHECK(r && row_text_is(r, "*x*"), "a code span keeps its asterisks");
    CHECK(row_run(r, XIE_RUN_EMPH) == NULL, "no emphasis inside a code span");
    CHECK(row_run(r, XIE_RUN_CODE) != NULL, "the span is a code run");

    /* Flanking: a delimiter with a space on the inside is literal. "2 * 3 * 4"
     * is arithmetic, not emphasis. */
    static const char spaced[] = "2 * 3 * 4 and ** not bold **\n";
    CHECK(xie_blocks_build(&blocks, spaced, sizeof(spaced) - 1) == 0, "spaced blocks");
    CHECK(xie_display_build(&d, spaced, sizeof(spaced) - 1, &blocks) == 0, "spaced model");
    b = xie_display_ready(&d, 0);
    r = b ? &b->rows[0] : NULL;
    CHECK(r && row_text_is(r, "2 * 3 * 4 and ** not bold **"), "spaced delimiters stay literal");
    CHECK(row_run(r, XIE_RUN_EMPH) == NULL, "no emphasis on spaced asterisks");
    CHECK(row_run(r, XIE_RUN_STRONG) == NULL, "no strong on spaced double asterisks");

    xie_display_free(&d);
    xie_blocks_free(&blocks);
}

/* Block hashes let the renderer keep layouts for unchanged blocks. The hash must
 * follow the block's bytes: same text means same hash, an edit in one paragraph
 * leaves every other block alone. */
static void test_display_hashes(void)
{
    static const char before[] = "alpha\n\nbeta\n\ngamma\n";
    static const char after[] = "alpha\n\nBETA\n\ngamma\n";

    xie_blocks blocks;
    xie_blocks_init(&blocks);
    xie_display d;
    xie_display_init(&d);
    CHECK(xie_blocks_build(&blocks, before, sizeof(before) - 1) == 0, "hash blocks before");
    CHECK(xie_display_build(&d, before, sizeof(before) - 1, &blocks) == 0, "hash model before");
    CHECK(d.count == 5, "hash fixture has five blocks");
    uint32_t hashes[5] = {0};
    for (size_t i = 0; i < 5 && i < d.count; i++) hashes[i] = d.blocks[i].hash;

    CHECK(xie_blocks_build(&blocks, after, sizeof(after) - 1) == 0, "hash blocks after");
    CHECK(xie_display_build(&d, after, sizeof(after) - 1, &blocks) == 0, "hash model after");
    CHECK(d.count == 5, "the edit did not change the block count");
    CHECK(d.count == 5 && d.blocks[0].hash == hashes[0], "an untouched block keeps its hash");
    CHECK(d.count == 5 && d.blocks[2].hash != hashes[2], "the edited block's hash changes");
    CHECK(d.count == 5 && d.blocks[4].hash == hashes[4], "the block after it keeps its hash");

    const xie_display_block *b = xie_display_ready(&d, 2);
    CHECK(b && row_text_is(&b->rows[0], "BETA"), "the rebuilt row shows the edit");

    xie_display_free(&d);
    xie_blocks_free(&blocks);

    /* Empty input is a valid model with no blocks. */
    xie_blocks empty;
    xie_blocks_init(&empty);
    CHECK(xie_blocks_build(&empty, "", 0) == 0, "empty hash blocks");
    CHECK(xie_display_build(&d, "", 0, &empty) == 0, "empty hash model");
    CHECK(d.count == 0 && xie_display_ready(&d, 0) == NULL, "empty model has no blocks");
    xie_display_free(&d);
    xie_blocks_free(&empty);
}

/* The renderer resolves a line's style through xie_block_at_line; the wrong
 * block at a boundary means the first line of a code block is painted in the
 * body font and the last line of the previous block in monospace. */
static void test_block_at_line(void)
{
    static const char doc[] = "# t\nbody\n\n> quote\n";
    /* One block per line here: heading, paragraph, blank, quote. */
    xie_blocks b;
    xie_blocks_init(&b);
    CHECK(xie_blocks_build(&b, doc, sizeof(doc) - 1) == 0, "build a four-line document");
    CHECK(b.count == 4, "four blocks");

    CHECK(xie_block_at_line(&b, 0) == &b.items[0], "line 0 is the heading");
    CHECK(xie_block_at_line(&b, 1) == &b.items[1], "line 1 is the paragraph");
    CHECK(xie_block_at_line(&b, 2) == &b.items[2], "line 2 is the blank block");
    CHECK(xie_block_at_line(&b, 3) == &b.items[3], "line 3 is the quote");
    CHECK(xie_block_at_line(&b, 4) == NULL, "past the last line there is no block");

    xie_blocks empty;
    xie_blocks_init(&empty);
    CHECK(xie_block_at_line(&empty, 0) == NULL, "an empty table owns no line");
    xie_blocks_free(&empty);
    xie_blocks_free(&b);
}

static void test_grouping(void)
{
    /* consecutive lines of one kind stay one block */
    CHECK(count_of("a\nb\nc\n") == 1, "paragraph lines group");
    CHECK(count_of("> a\n> b\n") == 1, "quote lines group");
    CHECK(count_of("- a\n- b\n") == 1, "list lines group");
    CHECK(count_of("\n\n\n") == 1, "blank lines group");

    /* a heading never merges with the paragraph after it */
    CHECK(count_of("# t\nbody\n") == 2, "heading splits from body");
    CHECK(count_of("body\n---\n") == 2, "hr splits from body");

    /* fenced code swallows markdown-looking lines */
    const char *fence = "```\n# not a heading\n- not a list\n```\nafter\n";
    xie_blocks b;
    xie_blocks_init(&b);
    xie_blocks_build(&b, fence, strlen(fence));
    CHECK(b.count == 2, "fence then paragraph");
    CHECK(b.count == 2 && b.items[0].kind == XIE_BLOCK_CODE, "fence is code");
    CHECK(b.count == 2 && b.items[1].kind == XIE_BLOCK_PARAGRAPH, "after fence is text");
    xie_blocks_free(&b);

    /* tilde fences close only on the same marker */
    CHECK(count_of("~~~\n```\n~~~\n") == 1, "tilde fence ignores backticks");

    /* tables: header, delimiter and rows are one block */
    const char *table = "| a | b |\n|---|---|\n| 1 | 2 |\n\nafter\n";
    xie_blocks_init(&b);
    xie_blocks_build(&b, table, strlen(table));
    CHECK(b.count == 3, "table, blank, paragraph");
    CHECK(b.count == 3 && b.items[0].kind == XIE_BLOCK_TABLE, "table header starts table");
    CHECK(b.count == 3 && b.items[1].kind == XIE_BLOCK_BLANK, "blank after table");
    xie_blocks_free(&b);

    /* A pipe-less delimiter row must not start a table (it is an HR). */
    const char *not_table = "foo | bar\n---\n";
    xie_blocks_init(&b);
    xie_blocks_build(&b, not_table, strlen(not_table));
    CHECK(b.count == 2, "pipe row + hr is two blocks");
    CHECK(b.count == 2 && b.items[0].kind == XIE_BLOCK_PARAGRAPH, "pipe row stays text");
    CHECK(b.count == 2 && b.items[1].kind == XIE_BLOCK_HR, "pipe-less row is hr");
    xie_blocks_free(&b);
}

static void test_coverage_samples(void)
{
    const char *doc = "# Title\n"
                      "\n"
                      "A paragraph\n"
                      "over two lines.\n"
                      "\n"
                      "- one\n"
                      "- two\n"
                      "\n"
                      "> quote\n"
                      "\n"
                      "```c\n"
                      "# not a heading\n"
                      "```\n"
                      "\n"
                      "| a | b |\n"
                      "|---|---|\n"
                      "| 1 | 2 |\n"
                      "\n"
                      "---\n"
                      "\n"
                      "trailing text";
    check_coverage(doc, strlen(doc), "mixed document coverage");

    const char *crlf = "# T\r\n\r\ntext\r\n";
    check_coverage(crlf, strlen(crlf), "crlf document coverage");

    check_coverage("", 0, "empty document");
    check_coverage("no newline", strlen("no newline"), "no trailing newline");
}

static void test_parse_budget(void)
{
    static const char unit[] =
        "# heading\n\nsome paragraph text that wraps\nover a couple of lines\n\n"
        "- item one\n- item two\n\n```\ncode\n```\n\n> quote\n";
    const size_t unit_len = sizeof(unit) - 1;
    const size_t target = 1024 * 1024;

    char *big = (char *)malloc(target + unit_len);
    if (!big) {
        CHECK(0, "alloc big document");
        return;
    }
    size_t n = 0;
    while (n < target) {
        size_t copy = unit_len;
        if (n + copy > target) copy = target - n;
        memcpy(big + n, unit, copy);
        n += copy;
    }

    xie_blocks b;
    xie_blocks_init(&b);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    int rc = xie_blocks_build(&b, big, n);
    QueryPerformanceCounter(&t1);

    double ms = ((double)(t1.QuadPart - t0.QuadPart) * 1000.0) / (double)freq.QuadPart;
    printf("     1 MB block scan: %.2f ms, %zu blocks\n", ms, b.count);

    CHECK(rc == 0, "1 MB build succeeded");
    CHECK(ms < 50.0, "1 MB block scan under 50 ms");
    CHECK(b.count > 0 && b.items[0].start == 0, "1 MB starts at 0");
    CHECK(b.count > 0 && b.items[b.count - 1].end == n, "1 MB covers the input");

    xie_blocks_free(&b);
    free(big);
}

/* ------------------------------------------------------------ vault */

static void vault_add(xie_vault_paths *paths, const wchar_t *rel)
{
    CHECK(xie_vault_paths_add(paths, rel) == 0, "add vault path");
}

static int vault_row_is(const xie_vault *v, size_t i, const wchar_t *rel, int depth, int is_dir)
{
    const xie_vault_row *row = xie_vault_row_at(v, i);
    return row && row->rel && wcscmp(row->rel, rel) == 0 && row->depth == depth &&
           row->is_dir == is_dir;
}

static int vault_row_index(const xie_vault *v, const wchar_t *rel)
{
    for (size_t i = 0; i < xie_vault_row_count(v); i++) {
        const xie_vault_row *row = xie_vault_row_at(v, i);
        if (row && wcscmp(row->rel, rel) == 0) return (int)i;
    }
    return -1;
}

static void test_vault_names(void)
{
    CHECK(xie_vault_is_markdown(L"README.md"), "md extension");
    CHECK(xie_vault_is_markdown(L"a.MD"), "md extension is case insensitive");
    CHECK(xie_vault_is_markdown(L"a.Md"), "mixed-case md extension");
    CHECK(!xie_vault_is_markdown(L"a.md.txt"), "md in the middle is not the extension");
    CHECK(!xie_vault_is_markdown(L"a.markdown"), "markdown is not md");
    CHECK(!xie_vault_is_markdown(L".md"), "a bare .md has no stem");
    CHECK(!xie_vault_is_markdown(L"md"), "md without a dot is not an extension");
    CHECK(!xie_vault_is_markdown(L"a.md "), "a trailing space is part of the name");
    CHECK(!xie_vault_is_markdown(L"a.md\\"), "a directory separator is not a name");
}

static void test_vault_allowed(void)
{
    CHECK(xie_vault_path_allowed(L"a.md"), "root file is allowed");
    CHECK(xie_vault_path_allowed(L"dir\\a.md"), "one directory is allowed");
    CHECK(xie_vault_path_allowed(L"dir\\sub\\a.md"), "nested directories are allowed");
    CHECK(xie_vault_path_allowed(L".hidden.md"), "hidden files are notes");
    CHECK(!xie_vault_path_allowed(L".hidden\\a.md"), "hidden directory is skipped");
    CHECK(!xie_vault_path_allowed(L".git\\a.md"), "a root .git is skipped");
    CHECK(!xie_vault_path_allowed(L"dir\\.git\\a.md"), "a nested .git is skipped");
    CHECK(!xie_vault_path_allowed(L"dir\\.hidden\\a.md"), "a nested hidden directory is skipped");
    CHECK(!xie_vault_path_allowed(L"..\\a.md"), "a parent step is refused");
    CHECK(!xie_vault_path_allowed(L"dir\\..\\a.md"), "an embedded parent step is refused");
    CHECK(!xie_vault_path_allowed(L".."), "a bare parent step is refused");
    CHECK(!xie_vault_path_allowed(L"dir\\.."), "a trailing parent step is refused");
    CHECK(!xie_vault_path_allowed(L"."), "a bare current step is refused");
    CHECK(!xie_vault_path_allowed(L"dir\\.\\a.md"), "a current step is refused");
    CHECK(!xie_vault_path_allowed(L"dir\\\\a.md"), "a doubled separator is refused");
    CHECK(!xie_vault_path_allowed(L"\\abs\\a.md"), "an absolute path is refused");
    CHECK(!xie_vault_path_allowed(L"C:\\abs\\a.md"), "a drive path is refused");
    CHECK(!xie_vault_path_allowed(L""), "an empty path is refused");
}

static void test_vault_inside(void)
{
    CHECK(xie_vault_path_inside(L"C:\\notes", L"C:\\notes\\a.md"), "a child is inside");
    CHECK(xie_vault_path_inside(L"C:\\notes", L"C:\\notes"), "the root is inside itself");
    CHECK(xie_vault_path_inside(L"C:\\notes", L"C:\\notes\\"), "a trailing separator is inside");
    CHECK(xie_vault_path_inside(L"C:\\notes\\", L"C:\\notes\\a.md"), "root trailing slash");
    CHECK(xie_vault_path_inside(L"C:\\NOTES", L"c:\\notes\\A.MD"), "ASCII case-insensitive");
    CHECK(xie_vault_path_inside(L"C:/notes", L"C:\\notes\\a.md"), "slash styles are equivalent");
    CHECK(!xie_vault_path_inside(L"C:\\notes", L"C:\\notes2\\a.md"), "a prefix sibling is outside");
    CHECK(!xie_vault_path_inside(L"C:\\notes", L"D:\\notes\\a.md"), "another drive is outside");
    CHECK(xie_vault_path_inside(L"C:\\", L"C:\\a.md"), "a drive root contains its children");
    CHECK(xie_vault_path_inside(L"\\\\server\\share", L"\\\\server\\share\\a.md"),
          "a UNC share contains its children");
    CHECK(!xie_vault_path_inside(L"", L"C:\\a.md"), "an empty root contains nothing");
    CHECK(!xie_vault_path_inside(L"C:\\notes", L""), "an empty path is outside");

    wchar_t rel[64];
    CHECK(xie_vault_rel_of_path(L"C:\\notes", L"C:\\notes\\dir\\a.md", rel, 64) == 1,
          "rel of a child");
    CHECK(wcscmp(rel, L"dir\\a.md") == 0, "rel is rooted at the vault");
    CHECK(xie_vault_rel_of_path(L"C:\\notes", L"C:/notes/dir/a.md", rel, 64) == 1,
          "rel normalizes slashes");
    CHECK(wcscmp(rel, L"dir\\a.md") == 0, "rel normalizes slash bytes");
    CHECK(xie_vault_rel_of_path(L"C:\\notes", L"C:\\notes", rel, 64) == 1, "rel of the root");
    CHECK(wcscmp(rel, L"") == 0, "the root's rel is empty");
    CHECK(xie_vault_rel_of_path(L"C:\\notes", L"C:\\other\\a.md", rel, 64) == 0,
          "rel refuses an outside path");
    CHECK(wcscmp(rel, L"") == 0, "an outside path clears rel");
}

static void test_vault_tree(void)
{
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    vault_add(&paths, L"b.md");
    vault_add(&paths, L"a.md");
    vault_add(&paths, L"dir\\x.md");
    vault_add(&paths, L"dir\\sub\\y.md");
    vault_add(&paths, L"other\\z.md");
    vault_add(&paths, L".hidden\\h.md");
    vault_add(&paths, L"dir\\.git\\g.md");
    vault_add(&paths, L"notes.txt");

    xie_vault v;
    xie_vault_init(&v);
    CHECK(xie_vault_set_paths(&v, &paths) == 0, "build the vault tree");
    CHECK(xie_vault_row_count(&v) == 8, "only md files and their directories are rows");

    /* Directories first, then files, both by name; a directory's subtree is
     * contiguous. */
    CHECK(vault_row_is(&v, 0, L"dir", 0, 1), "the directory comes first");
    CHECK(vault_row_is(&v, 1, L"dir\\sub", 1, 1), "nested directories come before files");
    CHECK(vault_row_is(&v, 2, L"dir\\sub\\y.md", 2, 0), "a nested note follows its directory");
    CHECK(vault_row_is(&v, 3, L"dir\\x.md", 1, 0), "a directory note follows its subdirectory");
    CHECK(vault_row_is(&v, 4, L"other", 0, 1), "the next directory");
    CHECK(vault_row_is(&v, 5, L"other\\z.md", 1, 0), "its note");
    CHECK(vault_row_is(&v, 6, L"a.md", 0, 0), "root files come after directories");
    CHECK(vault_row_is(&v, 7, L"b.md", 0, 0), "root files are name-sorted");

    const xie_vault_row *dir = xie_vault_row_at(&v, 0);
    CHECK(dir && dir->expanded == 1, "directories start expanded");
    const xie_vault_row *sub = xie_vault_row_at(&v, 1);
    CHECK(sub && sub->name && wcscmp(sub->name, L"sub") == 0, "a row shows the last component");

    /* Collapsing hides the whole subtree and is keyed by the relative path. */
    xie_vault_set_collapsed(&v, L"dir", 1);
    CHECK(xie_vault_row_count(&v) == 5, "collapsing hides descendants");
    CHECK(vault_row_is(&v, 0, L"dir", 0, 1), "the collapsed directory is still a row");
    const xie_vault_row *closed = xie_vault_row_at(&v, 0);
    CHECK(closed && closed->expanded == 0, "the collapsed row says so");
    CHECK(xie_vault_collapsed(&v, L"DIR") == 1, "collapse lookup folds ASCII case");
    CHECK(vault_row_index(&v, L"dir\\sub") == -1, "hidden descendants are not rows");

    /* A rescan (a new file appears) keeps the user's collapse state. */
    vault_add(&paths, L"dir\\new.md");
    CHECK(xie_vault_set_paths(&v, &paths) == 0, "rescan the vault tree");
    CHECK(xie_vault_collapsed(&v, L"dir") == 1, "a rescan keeps the collapse state");
    CHECK(xie_vault_row_count(&v) == 5, "the collapsed subtree stays hidden after a rescan");
    xie_vault_set_collapsed(&v, L"dir", 0);
    CHECK(xie_vault_row_count(&v) == 9, "expanding shows the rescanned file");

    /* The collapse set survives and can be enumerated (settings persistence). */
    CHECK(xie_vault_collapsed_count(&v) == 0, "expanding removed the entry");
    xie_vault_set_collapsed(&v, L"other", 1);
    CHECK(xie_vault_collapsed_count(&v) == 1, "the collapse set has one entry");
    CHECK(wcscmp(xie_vault_collapsed_at(&v, 0), L"other") == 0,
          "the collapse set keeps the relative path");
    xie_vault_clear_collapsed(&v);
    CHECK(xie_vault_row_count(&v) == 9, "clearing the collapse set expands everything");

    xie_vault_free(&v);
    xie_vault_paths_free(&paths);
}

static void test_vault_sort(void)
{
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    vault_add(&paths, L"Beta\\b.md");
    vault_add(&paths, L"alpha\\a.md");
    vault_add(&paths, L"Bravo.md");
    vault_add(&paths, L"apple.md");
    vault_add(&paths, L"Zeta.md");

    xie_vault v;
    xie_vault_init(&v);
    CHECK(xie_vault_set_paths(&v, &paths) == 0, "build a case-mixed tree");
    CHECK(vault_row_is(&v, 0, L"alpha", 0, 1), "directories sort before files");
    CHECK(vault_row_is(&v, 1, L"alpha\\a.md", 1, 0), "the directory's note");
    CHECK(vault_row_is(&v, 2, L"Beta", 0, 1), "directory names fold ASCII case");
    CHECK(vault_row_is(&v, 3, L"Beta\\b.md", 1, 0), "the next directory's note");
    CHECK(vault_row_is(&v, 4, L"apple.md", 0, 0), "file names fold ASCII case");
    CHECK(vault_row_is(&v, 5, L"Bravo.md", 0, 0), "the next file");
    CHECK(vault_row_is(&v, 6, L"Zeta.md", 0, 0), "the last file");
    xie_vault_free(&v);
    xie_vault_paths_free(&paths);
}

/* A flat 10k-file root is the tree-build side of "10k files": the scan budget
 * is measured on real disk in --bench. This guards the model against a
 * quadratic insert turning a 3 s scan into a minute. */
static void test_vault_budget(void)
{
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    wchar_t name[64];
    for (int i = 0; i < 10000; i++) {
        _snwprintf(name, 64, L"note-%05d.md", i);
        name[63] = 0;
        if (xie_vault_paths_add(&paths, name) != 0) {
            CHECK(0, "alloc 10k paths");
            xie_vault_paths_free(&paths);
            return;
        }
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    xie_vault v;
    xie_vault_init(&v);
    int rc = xie_vault_set_paths(&v, &paths);

    QueryPerformanceCounter(&t1);
    double ms = ((double)(t1.QuadPart - t0.QuadPart) * 1000.0) / (double)freq.QuadPart;
    printf("     10k-file tree build: %.2f ms\n", ms);

    CHECK(rc == 0, "build a 10k-file tree");
    CHECK(xie_vault_row_count(&v) == 10000, "a flat 10k root has 10k rows");
    CHECK(ms < 1000.0, "10k-file tree build under 1 s");
    xie_vault_free(&v);
    xie_vault_paths_free(&paths);
}

/* A path longer than the model's scratch is skipped, not a reason to empty
 * the tree: the rest of the vault must still be visible. */
static void test_vault_long_path(void)
{
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    vault_add(&paths, L"short.md");

    wchar_t longpath[1600];
    for (size_t i = 0; i < 1500; i++) longpath[i] = L'a';
    longpath[1500] = L'.';
    longpath[1501] = L'm';
    longpath[1502] = L'd';
    longpath[1503] = 0;
    vault_add(&paths, longpath);

    xie_vault v;
    xie_vault_init(&v);
    CHECK(xie_vault_set_paths(&v, &paths) == 0, "a too-long path does not fail the scan");
    CHECK(xie_vault_row_count(&v) == 1, "the too-long path is skipped");
    CHECK(vault_row_is(&v, 0, L"short.md", 0, 0), "the rest of the tree survives");
    xie_vault_free(&v);
    xie_vault_paths_free(&paths);
}

/* ------------------------------------------------------------ file io */

/* Decode a literal file image and compare against the expected buffer text.
 * The expected text is a byte literal, not a string literal: the buffer keeps
 * every byte it was given except BOM and \r, including NULs. */
static void check_decode(const char *bytes, size_t n, xie_eol want_eol, const char *want_text,
                         size_t want_len, const char *label)
{
    xie_file_image img;
    xie_file_image_init(&img);
    CHECK(xie_file_decode(bytes, n, &img) == 0, label);
    CHECK(img.eol == want_eol, label);
    CHECK(img.len == want_len, label);
    CHECK(img.len == want_len && memcmp(img.text, want_text, want_len) == 0, label);
    xie_file_image_free(&img);
}

/* Convenience for the cases whose expected text is ordinary C strings. */
static void check_decode_str(const char *bytes, size_t n, xie_eol want_eol, const char *want_text,
                             const char *label)
{
    check_decode(bytes, n, want_eol, want_text, strlen(want_text), label);
}

static void test_file_decode(void)
{
    /* A BOM is file-container detail: it must not reach the buffer, or the
     * caret gets a zero-width character in front of it and Home needs two
     * presses. */
    check_decode_str("\xEF\xBB\xBF# Title\n", 11, XIE_EOL_LF, "# Title\n", "bom is stripped");
    /* A BOM-only file is the empty document. */
    check_decode_str("\xEF\xBB\xBF", 3, XIE_EOL_LF, "", "bom-only file is empty");
    /* No BOM, no worries. */
    check_decode_str("# Title\n", 8, XIE_EOL_LF, "# Title\n", "plain utf-8, no bom");
    /* A leading U+FEFF that is not the first three bytes is real text. */
    check_decode_str("a\xEF\xBB\xBF", 4, XIE_EOL_LF, "a\xEF\xBB\xBF", "inner U+FEFF is text");

    /* Dominant newline = the one that is not there: the buffer drops all \r. */
    check_decode_str("a\r\nb\r\nc\r\n", 9, XIE_EOL_CRLF, "a\nb\nc\n",
                     "crlf file is recorded as crlf");
    check_decode_str("a\nb\nc\n", 6, XIE_EOL_LF, "a\nb\nc\n", "lf file is recorded as lf");

    /* Mixed styles take the first newline that appears, not the majority, and
     * the file is unified to that style (GLOSSARY: 行尾风格). Every CRLF in the
     * file becomes LF, whichever line it is on, so saving writes the whole
     * file in one style. */
    check_decode_str("a\nb\r\nc\r\n", 8, XIE_EOL_LF, "a\nb\nc\n", "mixed, lf first");
    check_decode_str("a\r\nb\nc\n", 7, XIE_EOL_CRLF, "a\nb\nc\n", "mixed, crlf first");

    /* "a\r\r\nb\n" is a blank line (CRLF) followed by a CR text: the CR in
     * front of the pair is not itself followed by an LF, so it stays. Decode
     * reports CRLF because the first newline has one CR before it. */
    check_decode_str("a\r\r\nb\n", 6, XIE_EOL_CRLF, "a\r\nb\n", "cr run into crlf is text");

    /* A CR becomes line-ending noise only when the file has line endings at
     * all; with no newline there is nothing to unify to, so it is text. */
    check_decode_str("a\rb", 3, XIE_EOL_LF, "a\rb", "lone cr in a no-newline file is text");
    /* No newline at all: nothing to preserve, so LF. */
    check_decode_str("single line", 11, XIE_EOL_LF, "single line", "no newline picks lf");
    check_decode_str("", 0, XIE_EOL_LF, "", "empty file picks lf");

    /* NUL bytes are kept: a markdown file is UTF-8, but we must not truncate
     * at the first zero byte and silently lose the rest. */
    check_decode("a\0b\n", 4, XIE_EOL_LF, "a\0b\n", 4, "nul bytes survive");
}

static void test_file_encode(void)
{
    xie_buffer out;
    xie_buf_init(&out);

    /* LF document in an LF file: byte identical. */
    CHECK(xie_file_encode(&out, "a\nb\n", 4, XIE_EOL_LF) == 0, "encode lf");
    CHECK(out.len == 4 && memcmp(out.data, "a\nb\n", 4) == 0, "encode lf is identity");

    /* LF document in a CRLF file: every newline expands once. */
    CHECK(xie_file_encode(&out, "a\nb\n", 4, XIE_EOL_CRLF) == 0, "encode crlf");
    CHECK(out.len == 6 && memcmp(out.data, "a\r\nb\r\n", 6) == 0, "encode crlf expands once");

    /* No trailing newline: nothing gets appended. */
    CHECK(xie_file_encode(&out, "a\nb", 3, XIE_EOL_CRLF) == 0, "encode crlf no eol");
    CHECK(out.len == 4 && memcmp(out.data, "a\r\nb", 4) == 0, "no phantom newline");

    /* Empty document stays empty. */
    CHECK(xie_file_encode(&out, "", 0, XIE_EOL_CRLF) == 0, "encode empty");
    CHECK(out.len == 0, "empty stays empty");

    /* A CR can legitimately reach the buffer (text in a no-newline file, a
     * CR before a letter). Encoding writes it back as text in both styles: it
     * never grows into \r\r\n, because that would add a byte the file did not
     * have and break "saving is byte-identical". */
    CHECK(xie_file_encode(&out, "a\rb", 3, XIE_EOL_CRLF) == 0, "encode text cr crlf");
    CHECK(out.len == 3 && memcmp(out.data, "a\rb", 3) == 0, "text cr survives crlf encode");
    CHECK(xie_file_encode(&out, "a\rb", 3, XIE_EOL_LF) == 0, "encode text cr lf");
    CHECK(out.len == 3 && memcmp(out.data, "a\rb", 3) == 0, "text cr survives lf encode");

    /* Whatever the buffer holds, CRLF output must never contain \r\r\n: the
     * buffer's CRs are never followed by an LF after normalize_eol. */
    CHECK(xie_file_encode(&out, "a\r\nb\n", 5, XIE_EOL_CRLF) == 0, "encode cr before lf");
    CHECK(out.len == 6 && memcmp(out.data, "a\r\nb\r\n", 6) == 0,
          "a cr before an lf is not doubled");

    xie_buf_free(&out);
}

static void test_file_round_trip(void)
{
    /* Decode then encode must give back the original bytes, which is the
     * acceptance criterion "saved file is byte-identical to the editor" in
     * its strongest form. */
    static const char *const files[] = {
        "",
        "no newline",
        "a\nb\nc\n",
        "a\r\nb\r\nc\r\n",
        "# Title\r\n\r\n\xE4\xB8\xAD\xE6\x96\x87\r\n\r\n- a\r\n- b\r\n",
        "# Title\n\n\xE4\xB8\xAD\xE6\x96\x87\n\n- a\n- b\n",
        "\xEF\xBB\xBF# bom and crlf\r\n",
    };
    xie_buffer out;
    xie_buf_init(&out);

    /* The strongest form: BOM aside, encode(decode(x)) == x. CRLF files and
     * LF files both survive, which is what "saving keeps the EOL style" means
     * at the byte level. Red if encode forgets to expand, expands twice, or
     * decode picks the wrong style. */
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        const char *src = files[i];
        size_t n = strlen(src);
        int bom = n >= 3 && memcmp(src, "\xEF\xBB\xBF", 3) == 0;
        if (bom) {
            src += 3;
            n -= 3;
        }

        xie_file_image img;
        xie_file_image_init(&img);
        CHECK(xie_file_decode(src, n, &img) == 0, "round trip decode");
        CHECK(xie_file_encode(&out, img.text, img.len, img.eol) == 0, "round trip encode");
        CHECK(out.len == n && memcmp(out.data, src, n) == 0,
              bom ? "round trip drops bom" : "round trip is byte identical");
        xie_file_image_free(&img);
    }

    xie_buf_free(&out);
}

static void test_file_round_trip_limits(void)
{
    /* The documented limitation (ADR-0008): a CR immediately before a CRLF
     * pair is indistinguishable from a line ending, so it is eaten. Pinning it
     * means a future change to the rule shows up here as a decision, not a
     * surprise; this test is red if round-trip support is added (a good thing:
     * update the ADR and this expectation).
     * "x\r" + "\r\n" is 5 bytes; after the round trip the leading CR is gone. */
    xie_file_image img;
    xie_file_image_init(&img);
    xie_file_decode("x\r\r\n", 4, &img);
    CHECK(img.eol == XIE_EOL_CRLF, "cr-run file is crlf");
    CHECK(img.len == 3 && memcmp(img.text, "x\r\n", 3) == 0,
          "the cr of the pair goes, the pair becomes one crlf");

    xie_buffer out;
    xie_buf_init(&out);
    CHECK(xie_file_encode(&out, img.text, img.len, img.eol) == 0, "limit encode");
    CHECK(out.len == 3 && memcmp(out.data, "x\r\n", 3) == 0,
          "a blank line before a line is not preserved from cr-run text");
    xie_buf_free(&out);
    xie_file_image_free(&img);

    /* What *is* preserved: a CR with no newline anywhere, which is the case a
     * one-line file can actually hold. */
    static const char lone[] = "single line with a cr\r";
    xie_file_image_init(&img);
    xie_file_decode(lone, sizeof(lone) - 1, &img);
    CHECK(img.len == sizeof(lone) - 1, "no newline: cr is kept");
    xie_buf_init(&out);
    CHECK(xie_file_encode(&out, img.text, img.len, img.eol) == 0, "lone encode");
    CHECK(out.len == sizeof(lone) - 1 && memcmp(out.data, lone, out.len) == 0,
          "no newline: file is byte identical");
    xie_buf_free(&out);
    xie_file_image_free(&img);
}

static void test_buffer_normalize_eol(void)
{
    xie_buffer b;
    xie_buf_init(&b);

    /* CRLF collapses to LF. */
    CHECK(xie_buf_set(&b, "a\r\nb\r\n", 6) == 0, "normalize set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize crlf");
    CHECK(b.len == 4 && memcmp(b.data, "a\nb\n", 4) == 0, "crlf becomes lf");

    /* The style comes from the file, not from the text's first newline: a
     * CRLF file whose second line was written with a bare LF is still a CRLF
     * file, so the call is the same one decode made. */
    CHECK(xie_buf_set(&b, "a\r\nb\nc\n", 7) == 0, "normalize file style set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize file style");
    CHECK(b.len == 6 && memcmp(b.data, "a\nb\nc\n", 6) == 0, "file style wins");

    /* A run of CRs before an LF keeps all but the line ending: "a\r\r\n" is a
     * CR of text followed by a blank line. The result must not contain
     * \r\r\n, and must not lose the CR that is text. */
    CHECK(xie_buf_set(&b, "a\r\r\nb\n", 6) == 0, "normalize mixed set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize mixed");
    CHECK(b.len == 5 && memcmp(b.data, "a\r\nb\n", 5) == 0, "no doubled cr");

    /* Every CRLF pair collapses; a CR that is not before an LF survives. */
    CHECK(xie_buf_set(&b, "a\nb\r\n\n", 6) == 0, "normalize dirty set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize dirty");
    CHECK(b.len == 5 && memcmp(b.data, "a\nb\n\n", 5) == 0, "crlf pair collapses");

    CHECK(xie_buf_set(&b, "a\rb\n", 4) == 0, "normalize mid cr set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize mid cr");
    CHECK(b.len == 4 && memcmp(b.data, "a\rb\n", 4) == 0, "mid-line cr is kept");

    /* Text with no newline has no line ending to normalise, whatever style was
     * passed: the CR is text and the file saves back byte-identically. */
    CHECK(xie_buf_set(&b, "a\rb", 3) == 0, "normalize no newline set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize no newline");
    CHECK(b.len == 3 && memcmp(b.data, "a\rb", 3) == 0, "cr kept without a newline");

    /* Empty buffer survives. */
    CHECK(xie_buf_set(&b, "", 0) == 0, "normalize empty set");
    CHECK(xie_buf_normalize_eol(&b) == 0, "normalize empty");
    CHECK(b.len == 0, "empty stays empty");

    xie_buf_free(&b);
}

static void test_open_budget(void)
{
    /* "Open a 1 MB document, first frame <= 100 ms" is decided by what happens
     * before the first frame: read + decode + normalize. Assert that part so a
     * regression shows up in CI without a display. */
    static const char unit[] =
        "# heading\r\n\r\nsome paragraph text that wraps\r\nover a couple of lines\r\n\r\n"
        "- item one\r\n- item two\r\n";
    const size_t unit_len = sizeof(unit) - 1;
    const size_t target = 1024 * 1024;

    char *big = (char *)malloc(target + unit_len);
    if (!big) {
        CHECK(0, "alloc 1 MB file image");
        return;
    }
    size_t n = 0;
    while (n < target) {
        size_t copy = unit_len;
        if (n + copy > target) copy = target - n;
        memcpy(big + n, unit, copy);
        n += copy;
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    xie_file_image img;
    xie_file_image_init(&img);
    int rc = xie_file_decode(big, n, &img);
    xie_buffer b;
    xie_buf_init(&b);
    xie_buf_set(&b, img.text, img.len);
    xie_buf_normalize_eol(&b);

    QueryPerformanceCounter(&t1);
    double ms = ((double)(t1.QuadPart - t0.QuadPart) * 1000.0) / (double)freq.QuadPart;
    printf("     1 MB decode + normalize: %.2f ms\n", ms);

    /* Every CRLF in the unit becomes one LF: the buffer is exactly one byte
     * per newline shorter than the file. */
    size_t crlf = 0;
    for (size_t k = 0; k + 1 < n; k++)
        if (big[k] == '\r' && big[k + 1] == '\n') crlf++;

    CHECK(rc == 0, "1 MB decode succeeded");
    CHECK(img.eol == XIE_EOL_CRLF, "1 MB file kept its crlf style");
    CHECK(img.len + crlf == n, "on open every \\r\\n loses exactly its \\r");
    CHECK(b.len + crlf == n, "normalize drops exactly the \\r of each \\r\\n");

    /* Budget: the structural checks above prove correctness; this bounds cost.
     * It is deliberately loose (30 ms against a measured ~1 ms) so a busy CI
     * box does not flake, and it is NOT the SPEC number: "1 MB to first frame
     * <= 100 ms" spans disk read, editor load and the first paint, which only
     * --bench can time. This reds only if decode+normalize starts doing
     * something quadratic (e.g. inserting byte by byte), which is exactly the
     * regression it exists to catch. */
    CHECK(ms < 30.0, "1 MB decode + normalize under 30 ms");

    xie_buf_free(&b);
    xie_file_image_free(&img);
    free(big);
}

/* ------------------------------------------------------------ document */

/* A tiny stand-in for the platform layer: the "disk" is a byte string the test
 * changes by hand, and xie_doc_save_decision is the only thing deciding what a
 * save does. The fingerprint is always computed from the bytes the test put
 * there, never borrowed from the document, so a broken comparison cannot pass. */
typedef struct {
    char bytes[256];
    size_t len;
    int exists;
} fake_disk;

static void disk_set(fake_disk *d, const char *s)
{
    d->len = strlen(s);
    memcpy(d->bytes, s, d->len);
    d->bytes[d->len] = 0;
    d->exists = 1;
}

static xie_disk_state disk_observe(const fake_disk *d)
{
    xie_disk_state s;
    s.exists = d->exists;
    s.len = d->len;
    s.fingerprint = xie_doc_fingerprint(d->bytes, d->len);
    return s;
}

/* Open a document from a fake disk image, as the window would. */
static void doc_from_disk(xie_document *doc, const wchar_t *name, const fake_disk *d)
{
    xie_file_image img;
    xie_file_image_init(&img);
    xie_file_decode(d->bytes, d->len, &img);
    xie_disk_state state = disk_observe(d);

    xie_doc_init(doc);
    xie_doc_opened(doc, name, L"C:\\notes\\x.md", img.text, img.len, img.eol, state);
    xie_file_image_free(&img);
}

static void doc_edit(xie_document *doc, const char *s)
{
    xie_buf_insert(&doc->buf, doc->buf.len, s, strlen(s));
    xie_doc_set_dirty(doc, 1);
}

static void test_doc_dirty(void)
{
    fake_disk d;
    disk_set(&d, "# Title\n");

    xie_document doc;
    doc_from_disk(&doc, L"x.md", &d);
    CHECK(!xie_doc_dirty(&doc), "freshly opened document is clean");

    doc_edit(&doc, "more\n");
    CHECK(xie_doc_dirty(&doc), "typing makes it dirty");

    /* The disk still holds what we opened: saving is a plain write. */
    CHECK(xie_doc_save_decision(&doc, disk_observe(&d), XIE_CONFLICT_CANCEL) == XIE_SAVE_WRITTEN,
          "an unchanged disk is not a conflict");

    /* After a successful write the disk holds exactly these 5 bytes. */
    fake_disk written;
    disk_set(&written, "more\n");
    xie_doc_saved(&doc, disk_observe(&written), 0);
    CHECK(!xie_doc_dirty(&doc), "a successful save clears dirty");

    /* Ctrl+S twice running is the common case and must not self-conflict. */
    fake_disk after;
    disk_set(&after, "more\n");
    CHECK(xie_doc_save_decision(&doc, disk_observe(&after), XIE_CONFLICT_CANCEL) ==
              XIE_SAVE_WRITTEN,
          "saving twice in a row is not a conflict with ourselves");
    xie_doc_free(&doc);
}

static void test_doc_conflict(void)
{
    fake_disk d;
    disk_set(&d, "a\n");

    xie_document doc;
    doc_from_disk(&doc, L"x.md", &d);
    doc_edit(&doc, "b\n");

    /* Somebody else writes the file. */
    disk_set(&d, "changed by someone else\n");
    CHECK(xie_doc_save_decision(&doc, disk_observe(&d), XIE_CONFLICT_CANCEL) == XIE_SAVE_CONFLICT,
          "external change is a conflict");
    CHECK(xie_doc_dirty(&doc), "cancel leaves the document dirty");

    /* Overwrite: the caller wrote the editor's bytes; the new baseline is
     * what we wrote, not what was there before. */
    fake_disk after_write;
    disk_set(&after_write, "a\nb\n");
    xie_doc_saved(&doc, disk_observe(&after_write), 0);
    CHECK(!xie_doc_dirty(&doc), "overwrite clears dirty");
    CHECK(xie_doc_save_decision(&doc, disk_observe(&after_write), XIE_CONFLICT_CANCEL) ==
              XIE_SAVE_WRITTEN,
          "after overwriting, the next save is clean");
    xie_doc_free(&doc);
}

static void test_doc_reload(void)
{
    fake_disk d;
    disk_set(&d, "a\n");

    xie_document doc;
    doc_from_disk(&doc, L"x.md", &d);
    doc_edit(&doc, "local\n");

    disk_set(&d, "remote\n");
    xie_disk_state state = disk_observe(&d);

    size_t n = 0;
    const char *text = xie_doc_reloaded(&doc, d.bytes, d.len, XIE_EOL_LF, state, &n);
    CHECK(n == 7 && memcmp(text, "remote\n", 7) == 0, "reload returns the disk text");
    CHECK(!xie_doc_dirty(&doc), "reload is clean");

    size_t m = 0;
    const char *now = xie_doc_text(&doc, &m);
    CHECK(m == 7 && memcmp(now, "remote\n", 7) == 0, "the document now holds the disk text");

    /* The conflict we just walked past is not reported again. */
    CHECK(xie_doc_save_decision(&doc, disk_observe(&d), XIE_CONFLICT_CANCEL) == XIE_SAVE_WRITTEN,
          "after reloading, saving is clean");
    xie_doc_free(&doc);
}

static void test_doc_absent_disk(void)
{
    fake_disk d;
    disk_set(&d, "a\n");

    xie_document doc;
    doc_from_disk(&doc, L"x.md", &d);

    /* Deleted behind our back: a change from what we recorded, so a conflict,
     * never a silent clean write. */
    CHECK(xie_doc_save_decision(&doc, (xie_disk_state){0, 0, 0}, XIE_CONFLICT_CANCEL) ==
              XIE_SAVE_CONFLICT,
          "a vanished file is a conflict");
    xie_doc_free(&doc);
}

static void test_doc_title(void)
{
    WCHAR title[256];
    fake_disk d;
    disk_set(&d, "a\n");

    xie_document doc;
    doc_from_disk(&doc, L"notes.md", &d);
    xie_doc_title(&doc, title, 256);
    CHECK(wcscmp(title, L"notes.md \x2014 xie") == 0, "title shows the file name");

    doc_edit(&doc, "b\n");
    xie_doc_title(&doc, title, 256);
    CHECK(wcscmp(title, L"notes.md * \x2014 xie") == 0, "dirty title carries the marker");

    /* Too small a buffer truncates instead of overrunning. */
    WCHAR tiny[8];
    xie_doc_title(&doc, tiny, 8);
    CHECK(wcslen(tiny) == 7, "title truncates to the buffer");
    xie_doc_free(&doc);

    /* No file yet. */
    xie_document empty;
    xie_doc_init(&empty);
    xie_doc_title(&empty, title, 256);
    CHECK(wcscmp(title, L"xie") == 0, "untitled window is just xie");
    xie_doc_free(&empty);
}

/* ------------------------------------------------------------ undo */

/* Drive the history the way the editor does: record the edit, then apply it to
 * the buffer. The clock is an argument so the merge window is a test input. */
static void undo_insert_n(xie_undo *u, xie_buffer *b, size_t pos, const char *s, size_t n,
                          unsigned long long now_ms)
{
    xie_undo_record(u, pos, NULL, 0, s, n, now_ms);
    xie_buf_insert(b, pos, s, n);
}

static void undo_insert(xie_undo *u, xie_buffer *b, size_t pos, const char *s,
                        unsigned long long now_ms)
{
    undo_insert_n(u, b, pos, s, strlen(s), now_ms);
}

static void undo_delete(xie_undo *u, xie_buffer *b, size_t pos, size_t n, unsigned long long now_ms)
{
    xie_undo_record(u, pos, b->data + pos, n, NULL, 0, now_ms);
    xie_buf_delete(b, pos, n);
}

static int buf_is(const xie_buffer *b, const char *s)
{
    size_t n = strlen(s);
    return b->len == n && (n == 0 || memcmp(b->data, s, n) == 0);
}

static void test_undo_one_edit(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "abc", 1000);
    CHECK(buf_is(&b, "abc"), "the edit landed in the buffer");

    size_t caret = 999;
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == 0, "an insert can be undone");
    CHECK(buf_is(&b, ""), "undo removes the inserted bytes");
    CHECK(caret == 0, "undo leaves the caret at the start of the change");
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == -1, "nothing left to undo");

    CHECK(xie_undo_apply(&u, &b, 1, &caret) == 0, "the insert can be redone");
    CHECK(buf_is(&b, "abc"), "redo restores the bytes");
    CHECK(caret == 3, "redo leaves the caret at the end of the change");
    CHECK(xie_undo_apply(&u, &b, 1, &caret) == -1, "nothing left to redo");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* A run of keystrokes with no pause is one action (acceptance criterion 1), so
 * one Ctrl+Z takes the whole word back. */
static void test_undo_merge_typing(void)
{
    static const char typed[] = "abcdefghijklmnopqrst"; /* 20 characters */
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    for (size_t i = 0; i < sizeof(typed) - 1; i++) {
        undo_insert_n(&u, &b, b.len, typed + i, 1, 1000 + (unsigned long long)i * 30);
    }
    CHECK(buf_is(&b, typed), "twenty keystrokes landed");

    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 1, "twenty keystrokes within the window are one action");
    CHECK(redoable == 0, "nothing to redo while typing forward");

    size_t caret = 999;
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == 0, "one undo for the run");
    CHECK(buf_is(&b, ""), "one undo returns to the start");
    CHECK(caret == 0, "the caret lands at the start of the change");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

static void test_undo_merge_window(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    /* A pause longer than the window starts a new action. */
    undo_insert(&u, &b, 0, "ab", 1000);
    undo_insert(&u, &b, 2, "cd", 1000 + XIE_UNDO_MERGE_MS + 1);
    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "a pause longer than the window splits the action");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo the second run");
    CHECK(buf_is(&b, "ab"), "the first run survives the split");
    xie_buf_free(&b);
    xie_undo_free(&u);

    /* Exactly at the window is still the same action: the boundary is inclusive. */
    xie_undo_init(&u);
    xie_buf_init(&b);
    undo_insert(&u, &b, 0, "ab", 1000);
    undo_insert(&u, &b, 2, "cd", 1000 + XIE_UNDO_MERGE_MS);
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 1, "the merge window is inclusive");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo the merged run");
    CHECK(buf_is(&b, ""), "an edit at the window edge merged");
    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* A newline is its own action, and nothing merges across it: undo after Enter
 * must not take the previous line with it. */
static void test_undo_newline_splits(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "ab", 1000);
    undo_insert(&u, &b, 2, "\n", 1010);
    undo_insert(&u, &b, 3, "cd", 1020);

    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 3, "text, Enter and text are three actions");

    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo the text after Enter");
    CHECK(buf_is(&b, "ab\n"), "the newline stays");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo the newline");
    CHECK(buf_is(&b, "ab"), "the line before Enter stays");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo the first run");
    CHECK(buf_is(&b, ""), "the first run goes last");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* Deleting a newline is its own action too (backspace over the line break). */
static void test_undo_deleting_newline_splits(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    xie_buf_set(&b, "ab\n", 3);
    undo_delete(&u, &b, 2, 1, 1000); /* the \n */
    undo_delete(&u, &b, 1, 1, 1010); /* b */
    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "backspacing a newline does not merge with text");
    CHECK(buf_is(&b, "a"), "the deletes landed");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

static void test_undo_break_splits(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "ab", 1000);
    xie_undo_break(&u);
    undo_insert(&u, &b, 2, "cd", 1010);

    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "an explicit break splits the action");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo after the break");
    CHECK(buf_is(&b, "ab"), "only the post-break edit is undone");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* Backspace deletes to the left and Delete deletes to the right; both runs fold
 * into one action, and undo puts the bytes back in the right order. */
static void test_undo_merge_deletes(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    xie_buf_set(&b, "abcd", 4);
    undo_delete(&u, &b, 3, 1, 1000); /* backspace d */
    undo_delete(&u, &b, 2, 1, 1010); /* backspace c */
    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 1, "two backspaces are one action");
    CHECK(buf_is(&b, "ab"), "both characters are gone");
    size_t caret = 999;
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == 0, "undo the backspace run");
    CHECK(buf_is(&b, "abcd"), "undo restores the characters in order");
    CHECK(caret == 4, "the caret lands after the restored text");
    xie_buf_free(&b);
    xie_undo_free(&u);

    xie_undo_init(&u);
    xie_buf_init(&b);
    xie_buf_set(&b, "abcd", 4);
    undo_delete(&u, &b, 1, 1, 1000); /* Delete b */
    undo_delete(&u, &b, 1, 1, 1010); /* Delete c */
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 1, "two Delete presses are one action");
    CHECK(buf_is(&b, "ad"), "both characters are gone");
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == 0, "undo the Delete run");
    CHECK(buf_is(&b, "abcd"), "undo restores the characters in order");
    CHECK(caret == 3, "the caret lands after the restored text");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* Only the same kind of edit merges: typing over a selection (a replace) and
 * moving the caret both start a new action. */
static void test_undo_merge_kinds(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    /* insert then delete of that same character */
    undo_insert(&u, &b, 0, "a", 1000);
    undo_delete(&u, &b, 0, 1, 1010);
    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "an insert and a delete do not merge");
    CHECK(buf_is(&b, ""), "the delete landed");
    xie_buf_free(&b);
    xie_undo_free(&u);

    /* a caret move: the second insert is not at the end of the first */
    xie_undo_init(&u);
    xie_buf_init(&b);
    undo_insert(&u, &b, 0, "a", 1000);
    undo_insert(&u, &b, 0, "b", 1010);
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "non-adjacent inserts do not merge");
    CHECK(buf_is(&b, "ba"), "the second insert landed at the caret");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* The save point is what makes the title's " *" disappear and come back
 * (acceptance criterion 2), so it is a property of the history, not of a byte
 * comparison against the disk. */
static void test_undo_save_point(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "ab", 1000);
    xie_undo_mark_saved(&u);
    CHECK(xie_undo_clean(&u), "a successful write is the clean position");
    CHECK(buf_is(&b, "ab"), "the saved text is what was typed");

    /* Well inside the merge window, but a save is a boundary: if this merged
     * into the saved action, the document would look clean after typing. */
    undo_insert(&u, &b, 2, "cd", 1010);
    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "typing after a save is its own action");
    CHECK(!xie_undo_clean(&u), "typing after a save is dirty");

    size_t caret = 999;
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == 0, "undo back to the save point");
    CHECK(buf_is(&b, "ab"), "the post-save text is gone");
    CHECK(xie_undo_clean(&u), "undoing to the save point makes it clean again");
    CHECK(caret == 2, "the caret lands at the boundary of the undone text");

    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo one step past the save");
    CHECK(buf_is(&b, ""), "the saved text itself is undone");
    CHECK(!xie_undo_clean(&u), "below the save point the document is dirty again");

    CHECK(xie_undo_apply(&u, &b, 1, &caret) == 0, "redo back to the save point");
    CHECK(xie_undo_clean(&u), "the save point is clean in both directions");
    CHECK(caret == 2, "redo lands at the end of the restored text");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* The save point is an action identity, not a cursor index: after the saved
 * action is thrown away by a new edit, standing at the same index must not
 * claim to be clean. */
static void test_undo_save_point_identity(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "ab", 1000); /* action 1 */
    xie_undo_mark_saved(&u);            /* save point = action 1 */
    undo_insert(&u, &b, 2, "cd", 1010); /* action 2 */
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo action 2");
    CHECK(xie_undo_clean(&u), "at the save point");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo action 1");
    CHECK(!xie_undo_clean(&u), "below the save point");

    /* A new edit here truncates the redo branch, so action 2 is gone and the
     * cursor will pass through the same index again. */
    undo_insert(&u, &b, 0, "XY", 1020);
    CHECK(xie_undo_apply(&u, &b, 1, NULL) == -1, "the redo branch was truncated");

    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 1 && redoable == 0, "the new edit is the only action");
    CHECK(!xie_undo_clean(&u), "the same index is not the same saved state");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* Redo walks every undone action back, in order, to the newest state. */
static void test_undo_redo_to_latest(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "one", 1000);
    xie_undo_break(&u);
    undo_insert(&u, &b, 3, " two", 1010);
    xie_undo_break(&u);
    undo_insert(&u, &b, 7, " three", 1020);

    size_t caret = 0;
    while (xie_undo_apply(&u, &b, 0, &caret) == 0) {
    }
    CHECK(buf_is(&b, ""), "undoing everything reaches the empty start");
    CHECK(caret == 0, "the caret is at the start of the document");

    while (xie_undo_apply(&u, &b, 1, &caret) == 0) {
    }
    CHECK(buf_is(&b, "one two three"), "redo returns to the latest state");
    CHECK(caret == 13, "redo leaves the caret at the end of the last change");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

static void test_undo_reset(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);

    undo_insert(&u, &b, 0, "draft", 1000);
    xie_undo_reset(&u); /* another file was loaded */
    CHECK(xie_undo_clean(&u), "a reset history is at its save point");

    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 0 && redoable == 0, "reset keeps no actions");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == -1, "nothing to undo after a reset");

    /* The next document's history starts clean and empty, and its first edit
     * is a normal action. */
    undo_insert(&u, &b, 0, "next", 1010);
    CHECK(!xie_undo_clean(&u), "the next document's first edit is dirty");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "and it can be undone");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* Acceptance criterion 5: a long random walk of edits, undone all the way back,
 * must reproduce the starting bytes exactly —not "equal text", the same bytes.
 * A fixed-seed xorshift keeps a failure reproducible; the clock jumps so the
 * run exercises both merging and splitting. */
static unsigned int fuzz_next(unsigned int *s)
{
    unsigned int x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void test_undo_fuzz(void)
{
    static const char seed_text[] = "# Title\n"
                                    "\n"
                                    "A paragraph with \xE4\xB8\xAD\xE6\x96\x87 text.\n"
                                    "\n"
                                    "- one\n"
                                    "- two\n"
                                    "\n"
                                    "> quote\n";
    const size_t seed_len = sizeof(seed_text) - 1;

    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);
    xie_buf_set(&b, seed_text, seed_len);

    char *initial = (char *)malloc(seed_len + 1);
    char *latest = NULL;
    if (!initial) {
        CHECK(0, "alloc the initial copy");
        xie_buf_free(&b);
        xie_undo_free(&u);
        return;
    }
    memcpy(initial, seed_text, seed_len);
    initial[seed_len] = 0;

    static const char alphabet[] = "abcXYZ 09#-\n";
    unsigned int rng = 0x9E3779B9u;
    unsigned long long now = 1000;
    const size_t edits = 10000;

    for (size_t i = 0; i < edits; i++) {
        unsigned int r = fuzz_next(&rng);

        /* Slow down sometimes and speed up sometimes, so consecutive edits
         * both fall inside the 500 ms window and outside it. */
        now += ((r >> 24) % 11 == 0) ? XIE_UNDO_MERGE_MS + 1 : (r % 40);

        int do_insert = (r & 1u) != 0 || b.len == 0;

        /* Half the edits continue at the caret (typing forward, backspace),
         * which is what makes merged runs happen; the rest land anywhere so a
         * bad merge cannot hide behind an orderly walk. */
        size_t pos;
        if (r & 2u)
            pos = do_insert ? b.len : (b.len ? b.len - 1 : 0);
        else
            pos = b.len ? (size_t)((r >> 8) % (b.len + 1)) : 0;

        if (do_insert) {
            char add[8];
            size_t n = 1 + (size_t)((r >> 16) % (sizeof(add) - 1));
            for (size_t k = 0; k < n; k++) {
                add[k] = alphabet[(r >> (k % 16)) % (sizeof(alphabet) - 1)];
            }
            undo_insert_n(&u, &b, pos, add, n, now);
        } else {
            size_t n = 1;
            if (!(r & 2u)) {
                n = 1 + (size_t)((r >> 16) % 8);
                if (n > b.len - pos) n = b.len - pos;
            }
            if (n) undo_delete(&u, &b, pos, n, now);
        }
    }

    latest = (char *)malloc(b.len + 1);
    if (!latest) {
        CHECK(0, "alloc the final copy");
        free(initial);
        xie_buf_free(&b);
        xie_undo_free(&u);
        return;
    }
    if (b.len) memcpy(latest, b.data, b.len);
    latest[b.len] = 0;
    size_t latest_len = b.len;

    /* Undo the whole walk. The comparison is byte for byte against the copy
     * taken before the first edit, which is the acceptance criterion. */
    size_t caret = 0;
    size_t undone = 0;
    while (xie_undo_apply(&u, &b, 0, &caret) == 0) undone++;

    CHECK(undone > 1, "the random walk produced more than one action");
    CHECK(undone < edits, "some of the walk's edits merged into shared actions");
    CHECK(undone <= edits, "undo steps cannot exceed the edit count");
    CHECK(b.len == seed_len, "undo back to the origin has the original length");
    CHECK(b.len == seed_len && memcmp(b.data ? b.data : "", initial, seed_len) == 0,
          "undo back to the origin is byte-identical");

    /* And forward again, so redo is held to the same standard. */
    while (xie_undo_apply(&u, &b, 1, &caret) == 0) {
    }
    CHECK(b.len == latest_len, "redo returns to the latest length");
    CHECK(b.len == latest_len && memcmp(b.data ? b.data : "", latest, latest_len) == 0,
          "redo returns to the latest bytes");

    free(latest);
    free(initial);
    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* A replace (typing over a selection) is one action, and it never merges with
 * the next edit even when that edit is adjacent and inside the window. */
static void test_undo_replace(void)
{
    xie_undo u;
    xie_undo_init(&u);
    xie_buffer b;
    xie_buf_init(&b);
    xie_buf_set(&b, "abcdef", 6);

    xie_undo_record(&u, 2, "cd", 2, "XY", 2, 1000);
    xie_buf_delete(&b, 2, 2);
    xie_buf_insert(&b, 2, "XY", 2);
    CHECK(buf_is(&b, "abXYef"), "the replace landed");

    size_t caret = 999;
    CHECK(xie_undo_apply(&u, &b, 0, &caret) == 0, "a replace can be undone");
    CHECK(buf_is(&b, "abcdef"), "undo restores the replaced bytes");
    CHECK(caret == 4, "the caret lands after the restored text");

    CHECK(xie_undo_apply(&u, &b, 1, &caret) == 0, "a replace can be redone");
    CHECK(buf_is(&b, "abXYef"), "redo puts the replacement back");

    /* An adjacent insert within the window must not fold into the replace. */
    xie_undo_record(&u, 4, NULL, 0, "Z", 1, 1010);
    xie_buf_insert(&b, 4, "Z", 1);
    size_t undoable = 0, redoable = 0;
    xie_undo_depth(&u, &undoable, &redoable);
    CHECK(undoable == 2, "a replace and an insert do not merge");
    CHECK(xie_undo_apply(&u, &b, 0, NULL) == 0, "undo the insert");
    CHECK(buf_is(&b, "abXYef"), "the replace survives");

    xie_buf_free(&b);
    xie_undo_free(&u);
}

/* ------------------------------------------------------------- link index */

/* Parse `text` as the note at `rel` and put it in `index`. */
static int index_add(xie_index *index, const wchar_t *rel, const char *text)
{
    xie_index_note note;
    xie_index_note_init(&note);
    if (xie_index_parse(&note, rel, text, strlen(text)) != 0) {
        xie_index_note_free(&note);
        return -1;
    }
    if (xie_index_put(index, &note) != 0) {
        xie_index_note_free(&note);
        return -1;
    }
    return 0;
}

/* Parse one text and check how many links it has, then free the note. */
static size_t index_link_count(const char *text)
{
    xie_index_note note;
    xie_index_note_init(&note);
    size_t n = (size_t)-1;
    if (xie_index_parse(&note, L"a.md", text, strlen(text)) == 0) n = note.nlinks;
    xie_index_note_free(&note);
    return n;
}

static void test_index_parse(void)
{
    /* "see [[alpha]] and [[Beta]]\n": offsets and the context line come from
     * the bytes, not from a re-guessed position. */
    static const char two[] = "see [[alpha]] and [[Beta]]\n";
    xie_index_note note;
    xie_index_note_init(&note);
    CHECK(xie_index_parse(&note, L"dir\\a.md", two, sizeof(two) - 1) == 0, "parse two links");
    CHECK(note.nlinks == 2, "two links on one line");
    CHECK(note.path && wcscmp(note.path, L"dir\\a.md") == 0, "the note keeps its path");
    if (note.nlinks == 2) {
        CHECK(wcscmp(note.links[0].key, L"alpha") == 0, "first key");
        CHECK(note.links[0].offset == 4, "first link offset");
        CHECK(note.links[0].line_start == 0, "first link starts on line 0");
        CHECK(note.links[0].line_len == 26, "first context line excludes the newline");
        CHECK(wcscmp(note.links[1].key, L"Beta") == 0, "the key keeps its case");
        CHECK(note.links[1].offset == 18, "second link offset");
        CHECK(note.links[1].line_start == 0, "both links share the line");
    }
    xie_index_note_free(&note);

    /* Line spans follow the newlines. */
    static const char lines[] = "intro\n[[a]] tail\nend [[b]]\n";
    xie_index_note_init(&note);
    CHECK(xie_index_parse(&note, L"a.md", lines, sizeof(lines) - 1) == 0, "parse lines");
    CHECK(note.nlinks == 2, "one link on each of two lines");
    if (note.nlinks == 2) {
        CHECK(note.links[0].offset == 6, "a link after a newline");
        CHECK(note.links[0].line_start == 6, "its line starts after the newline");
        CHECK(note.links[0].line_len == 10, "its context line is the second one");
        CHECK(note.links[1].line_start == 17, "the third line starts after the second newline");
        CHECK(note.links[1].line_len == 9, "the third line's span");
    }
    xie_index_note_free(&note);

    /* A CRLF file is decoded before it reaches the index, but a stray CR must
     * still not leak into the context line. */
    static const char crlf[] = "one\r\ntwo [[x]]\r\n";
    xie_index_note_init(&note);
    CHECK(xie_index_parse(&note, L"a.md", crlf, sizeof(crlf) - 1) == 0, "parse a stray CR");
    CHECK(note.nlinks == 1, "a link after a stray CR is still a link");
    if (note.nlinks == 1) CHECK(note.links[0].line_len == 9, "the context line drops the CR");
    xie_index_note_free(&note);

    /* What is not a link: aliases, anchors, empty keys, an unclosed link, a
     * link that spans a line, and a key with a bracket inside. */
    CHECK(index_link_count("[[a|b]]") == 0, "an alias is not a link");
    CHECK(index_link_count("[[a#h]]") == 0, "an anchor is not a link");
    CHECK(index_link_count("[[]]") == 0, "an empty key is not a link");
    CHECK(index_link_count("[[   ]]") == 0, "a blank key is not a link");
    CHECK(index_link_count("[[a\nb]]") == 0, "a link may not span a line");
    CHECK(index_link_count("[[ unclosed") == 0, "an unclosed link is text");
    CHECK(index_link_count("[[a]b]]") == 0, "a bracket inside the key is not a link");
    CHECK(index_link_count("[[a]]b]]") == 1, "the first closing bracket ends the link");
    CHECK(index_link_count("[[[[a]]]]") == 1, "the inner link of a nested bracket run");
    CHECK(index_link_count("[[a]][[b]]") == 2, "adjacent links both count");

    /* Code is not a link: a sample may well contain brackets. */
    CHECK(index_link_count("`[[a]]`") == 0, "an inline code span holds no link");
    CHECK(index_link_count("`a` [[b]]") == 1, "a link after an inline span is a link");
    CHECK(index_link_count("x `a` y [[b]] `c`") == 1, "the span does not leak past its close");
    CHECK(index_link_count("```\n[[a]]\n```\n") == 0, "a fenced block holds no link");
    CHECK(index_link_count("~~~\n[[a]]\n~~~\n") == 0, "a tilde fence holds no link");
    CHECK(index_link_count("```\n[[a]]\n") == 0, "an unclosed fence holds no link");
    CHECK(index_link_count("```\nx\n```\n[[a]]\n") == 1, "a link after a fence is a link");
    CHECK(index_link_count("  ```\n[[a]]\n  ```\n[[b]]\n") == 1,
          "an indented fence still opens a block");

    /* Keys are trimmed, and the trimmed bytes are the key. */
    static const char padded[] = "x [[ y ]] z";
    xie_index_note_init(&note);
    CHECK(xie_index_parse(&note, L"a.md", padded, sizeof(padded) - 1) == 0, "parse a padded key");
    CHECK(note.nlinks == 1 && note.links[0].key && wcscmp(note.links[0].key, L"y") == 0,
          "a key is trimmed");
    CHECK(note.nlinks == 1 && note.links[0].offset == 2, "the link offset keeps the brackets");
    xie_index_note_free(&note);

    /* A UTF-8 key decodes to UTF-16 (the same text the panel draws). */
    static const char chinese[] = "[[ \xE4\xB8\xAD\xE6\x96\x87 ]]";
    xie_index_note_init(&note);
    CHECK(xie_index_parse(&note, L"a.md", chinese, sizeof(chinese) - 1) == 0,
          "parse a Chinese key");
    CHECK(note.nlinks == 1 && wcscmp(note.links[0].key, L"\u4E2D\u6587") == 0,
          "a UTF-8 key becomes UTF-16");
    xie_index_note_free(&note);

    /* An absurdly long key can never name a file, so it is not indexed. */
    {
        size_t n = XIE_INDEX_KEY_MAX + 4;
        char *long_key = (char *)malloc(n + 5);
        CHECK(long_key != NULL, "allocate a long key");
        if (long_key) {
            memcpy(long_key, "[[", 2);
            memset(long_key + 2, 'a', n);
            memcpy(long_key + 2 + n, "]]", 2);
            long_key[2 + n + 2] = 0;
            CHECK(index_link_count(long_key) == 0, "an over-long key is not a link");
            free(long_key);
        }
    }

    /* An empty note is a note with no links, not an error. */
    xie_index_note_init(&note);
    CHECK(xie_index_parse(&note, L"empty.md", "", 0) == 0, "parse empty text");
    CHECK(note.nlinks == 0 && note.path != NULL, "an empty note still has a path");
    xie_index_note_free(&note);
}

static void test_index_keys(void)
{
    size_t len = 0;
    const wchar_t *key = xie_index_key_of_path(L"dir\\My Note.md", &len);
    CHECK(key && len == 7, "the key drops the .md suffix");
    CHECK(key && wcsncmp(key, L"My Note", 7) == 0, "the key is the file name");
    key = xie_index_key_of_path(L"a.MD", &len);
    CHECK(key && len == 1, "the .md suffix is ASCII case-insensitive");
    key = xie_index_key_of_path(L"dir\\sub\\x.md", &len);
    CHECK(key && len == 1 && key[0] == L'x', "the key is the last component");
    key = xie_index_key_of_path(L".hidden.md", &len);
    CHECK(key && len == 7, "a hidden file's key is its whole name");
    CHECK(xie_index_key_of_path(L"notes.txt", &len) == NULL, "a non-md path has no key");
    CHECK(xie_index_key_of_path(L".md", &len) == NULL, "a bare .md has no key");
    CHECK(xie_index_key_of_path(L"", &len) == NULL, "an empty path has no key");
    CHECK(xie_index_key_of_path(NULL, &len) == NULL, "a null path has no key");

    /* The one key comparison: resolution and the panel's scans share it. */
    CHECK(xie_index_key_matches(L"b", L"B", 1), "keys compare ASCII case-insensitively");
    CHECK(xie_index_key_matches(L"Beta", L"beta", 4), "a longer key matches too");
    CHECK(!xie_index_key_matches(L"b", L"bb", 2), "a key is not a prefix");
    CHECK(!xie_index_key_matches(L"bb", L"b", 1), "a prefix is not the key");
    CHECK(!xie_index_key_matches(L"a", L"b", 1), "different keys do not match");
    CHECK(xie_index_key_matches(L"\u4E2D\u6587", L"\u4E2D\u6587", 2),
          "non-ASCII compares by code unit");
    CHECK(!xie_index_key_matches(L"\u4E2D\u6587", L"\u4E2D", 1), "a sliced CJK key is not equal");
    CHECK(!xie_index_key_matches(NULL, L"a", 1), "a null key matches nothing");
    CHECK(!xie_index_key_matches(L"a", NULL, 1), "a null slice matches nothing");
}

static void test_index_targets(void)
{
    xie_index index;
    xie_index_init(&index);

    CHECK(index_add(&index, L"a.md", "[[b]] [[B]] [[missing]]\n") == 0, "add a.md");
    CHECK(index_add(&index, L"dir\\b.md", "no links\n") == 0, "add dir\\b.md");
    CHECK(xie_index_count(&index) == 2, "two notes in the index");

    const xie_index_note *target = NULL;
    CHECK(xie_index_targets(&index, L"b", &target) == 1, "a key resolves to one file");
    CHECK(target && wcscmp(target->path, L"dir\\b.md") == 0, "the target is that file");
    CHECK(xie_index_targets(&index, L"B", &target) == 1, "resolution is case-insensitive");
    CHECK(xie_index_targets(&index, L"nope", &target) == 0, "an absent key has no target");
    CHECK(target == NULL, "an absent key leaves the target empty");

    /* Same key in two files: a collision, and it resolves to nothing. */
    CHECK(index_add(&index, L"c1.md", "\n") == 0, "add c1.md");
    CHECK(index_add(&index, L"dir\\C2.md", "\n") == 0, "add dir\\C2.md");
    CHECK(xie_index_targets(&index, L"c1", &target) == 1, "c1 is unique");
    CHECK(index_add(&index, L"c2.md", "\n") == 0, "add a second c2.md");
    CHECK(xie_index_targets(&index, L"c2", &target) == 2, "two files own the key");
    CHECK(target == NULL, "a collision resolves to nothing");

    /* Re-reading a file replaces its links instead of appending them. */
    CHECK(index_add(&index, L"a.md", "[[only]]\n") == 0, "replace a.md");
    const xie_index_note *a = xie_index_find(&index, L"a.md");
    CHECK(a && a->nlinks == 1 && wcscmp(a->links[0].key, L"only") == 0, "the note was replaced");
    CHECK(xie_index_find(&index, L"A.MD") == a, "paths compare ASCII case-insensitively");
    CHECK(xie_index_find(&index, L"absent.md") == NULL, "an absent path is not found");

    /* Removing a colliding file resolves the key again. */
    CHECK(xie_index_remove(&index, L"c2.md") == 1, "remove the duplicate");
    CHECK(xie_index_targets(&index, L"c2", &target) == 1, "the key resolves after the removal");
    CHECK(target && wcscmp(target->path, L"dir\\C2.md") == 0, "the remaining file is the target");
    CHECK(xie_index_remove(&index, L"c2.md") == 0, "removing it twice is not a removal");

    /* Clear empties the index but keeps it usable. */
    xie_index_clear(&index);
    CHECK(xie_index_count(&index) == 0, "clear empties the index");
    CHECK(index_add(&index, L"after.md", "[[x]]\n") == 0, "the index works after a clear");
    xie_index_free(&index);
}

/* SPEC §7: the incrementally maintained index must equal one rebuilt from the
 * same final texts. A stale link left behind by put/remove only shows up in a
 * comparison like this, never in a single put. */
static void test_index_incremental_matches_rebuild(void)
{
    static const wchar_t *paths[] = {L"a.md", L"b.md", L"dir\\a.md", L"e.md", L"target.md"};
    static const char *texts[] = {
        "one [[a]] two [[target]]\n",
        "[[b]] and [[a]]\n",
        "[[target]]\n",
        "[[missing]] [[a]]\n",
        "",
    };
    const size_t n = sizeof(paths) / sizeof(paths[0]);
    const size_t ntexts = sizeof(texts) / sizeof(texts[0]);

    xie_index incremental;
    xie_index_init(&incremental);
    const char *current[sizeof(paths) / sizeof(paths[0])] = {NULL, NULL, NULL, NULL, NULL};

    /* A fixed pseudo-random sequence: the same order every run, so a failure
     * is reproducible. */
    unsigned seed = 2463534242u;
    int parsed = 1;
    for (int step = 0; step < 200; step++) {
        seed = seed * 1103515245u + 12345u;
        size_t slot = (seed >> 16) % n;
        seed = seed * 1103515245u + 12345u;
        size_t version = (seed >> 16) % ntexts;
        current[slot] = texts[version];

        xie_index_note note;
        xie_index_note_init(&note);
        if (xie_index_parse(&note, paths[slot], current[slot], strlen(current[slot])) != 0 ||
            xie_index_put(&incremental, &note) != 0) {
            parsed = 0;
        }
        xie_index_note_free(&note);
        if (!parsed) break;
    }
    CHECK(parsed, "every incremental update applied");

    xie_index rebuilt;
    xie_index_init(&rebuilt);
    for (size_t i = 0; parsed && i < n; i++) {
        if (!current[i]) continue;
        xie_index_note note;
        xie_index_note_init(&note);
        if (xie_index_parse(&note, paths[i], current[i], strlen(current[i])) != 0 ||
            xie_index_put(&rebuilt, &note) != 0) {
            parsed = 0;
        }
        xie_index_note_free(&note);
    }
    if (parsed) {
        CHECK(xie_index_count(&incremental) == xie_index_count(&rebuilt),
              "the incremental index has the same files");

        for (size_t i = 0; i < n; i++) {
            const xie_index_note *a = xie_index_find(&incremental, paths[i]);
            const xie_index_note *b = xie_index_find(&rebuilt, paths[i]);
            CHECK((a == NULL) == (b == NULL), "a file is present in both or neither");
            if (!a || !b) continue;
            CHECK(a->nlinks == b->nlinks, "the same number of links");
            for (size_t k = 0; k < a->nlinks && k < b->nlinks; k++) {
                CHECK(wcscmp(a->links[k].key, b->links[k].key) == 0, "the same link key");
                CHECK(a->links[k].offset == b->links[k].offset, "the same link offset");
                CHECK(a->links[k].line_start == b->links[k].line_start, "the same context line");
                CHECK(a->links[k].line_len == b->links[k].line_len, "the same line length");
            }
        }

        /* Resolution is the same, including the collision on "a". */
        static const wchar_t *keys[] = {L"a", L"b", L"target", L"missing", L"e"};
        for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
            const xie_index_note *ta = NULL;
            const xie_index_note *tb = NULL;
            size_t ca = xie_index_targets(&incremental, keys[i], &ta);
            size_t cb = xie_index_targets(&rebuilt, keys[i], &tb);
            CHECK(ca == cb, "the same target count");
            CHECK((ta == NULL) == (tb == NULL), "the same resolution");
            if (ta && tb) CHECK(wcscmp(ta->path, tb->path) == 0, "the same target file");
        }
    }

    xie_index_free(&incremental);
    xie_index_free(&rebuilt);
}

/* ------------------------------------------------------------- fuzz harness */

/* SPEC §3/§7: the headless fuzz runs for a wall-clock budget and re-asserts the
 * three invariants the spec names on every pass: the block table tiles the
 * text, undo returns to the origin byte for byte, and the incrementally
 * maintained link index equals a rebuild from the same texts. It is not
 * "random input until it crashes": a crash is cheap to find, a table that is
 * subtly no longer contiguous is not.
 *
 * Leaks are part of the acceptance criterion ("10 minutes without leaking"), so
 * the process samples its own private bytes and fails when the post-warm-up
 * envelope grows past the budget. The fuzz state itself is bounded (text is
 * capped, undo history is reset after each checked cycle, the index holds a
 * fixed set of notes), which is what makes "flat memory" a property of the core
 * rather than of the harness. */

#define FUZZ_TEXT_MAX (64u * 1024u)
#define FUZZ_TEXT_MIN (48u * 1024u)
#define FUZZ_BLOCK_EVERY 64
#define FUZZ_UNDO_BATCH 100
#define FUZZ_INDEX_EVERY 8
#define FUZZ_INDEX_REBUILD_EVERY 64
#define FUZZ_LEAK_BUDGET_BYTES (8ull * 1024ull * 1024ull)
#define FUZZ_WARMUP_MS 3000ull
#define FUZZ_NOTES 8
#define FUZZ_NOTE_TEXT_MAX 512

typedef struct {
    unsigned int rng;
    unsigned long long now; /* the merge-window clock; the fuzz decides time */
    size_t iterations;
    size_t block_checks;
    size_t undo_cycles;
    size_t index_rebuilds;
    size_t edits;
} fuzz_state;

static const wchar_t *const fuzz_paths[FUZZ_NOTES] = {
    L"a.md",    L"b.md",         L"dir\\a.md",       L"dir\\b.md",
    L"note.md", L"sub\\note.md", L"\u4E2D\u6587.md", L"target.md",
};

/* Two keys are owned by two files on purpose: the collision rule is part of
 * what the incremental index has to reproduce. */
static const wchar_t *const fuzz_keys[] = {L"a",      L"b", L"note", L"target", L"\u4E2D\u6587",
                                           L"missing"};

static const char *fuzz_chunk(unsigned int r)
{
    static const char *const chunks[] = {
        "a",
        "xyz",
        " ",
        "\n",
        "\n\n",
        "# heading\n",
        "## h2\n",
        "> quote\n",
        "- item\n",
        "1. first\n",
        "```\ncode\n```\n",
        "| a | b |\n|---|---|\n| 1 | 2 |\n",
        "---\n",
        "**bold**",
        "`span`",
        "[[a]]",
        "[[note]]",
        "\xE4\xB8\xAD\xE6\x96\x87",
        "text\n",
        "  indented\n",
        "> - quoted list\n",
        "~~~\ncode\n~~~\n",
        "\t- tab list\n",
    };
    return chunks[r % (sizeof(chunks) / sizeof(chunks[0]))];
}

/* One random edit, recorded in the history before it mutates the buffer, with
 * a clock that both merges runs and splits them. Returns 0 on success. */
static int fuzz_edit(fuzz_state *s, xie_undo *u, xie_buffer *b)
{
    unsigned int r = fuzz_next(&s->rng);
    s->now += (r % 11 == 0) ? (XIE_UNDO_MERGE_MS + 1) : (r % 60);

    /* Keep the document in a band where the block table is worth checking.
     * The ceiling reserves a chunk of headroom: an insert is allowed from
     * below it but must never push the buffer past FUZZ_TEXT_MAX, because the
     * undo cycle copies the buffer into a FUZZ_TEXT_MAX + 64 byte snapshot. */
    if (b->len + 64 >= FUZZ_TEXT_MAX) {
        const size_t n = 8192;
        size_t pos = (r >> 8) % (b->len - n + 1);
        if (xie_undo_record(u, pos, b->data + pos, n, NULL, 0, s->now) != 0) return -1;
        return xie_buf_delete(b, pos, n);
    }

    if (b->len < FUZZ_TEXT_MIN || (r & 3u) == 0) {
        const char *chunk = fuzz_chunk(r >> 4);
        size_t n = strlen(chunk);
        size_t pos = b->len ? (size_t)(r >> 8) % (b->len + 1) : 0;
        if (xie_undo_record(u, pos, NULL, 0, chunk, n, s->now) != 0) return -1;
        return xie_buf_insert(b, pos, chunk, n);
    }

    size_t n = 1 + (size_t)((r >> 16) % 4096);
    if (n > b->len) n = b->len;
    size_t pos = (size_t)(r >> 8) % (b->len - n + 1);
    if (xie_undo_record(u, pos, b->data + pos, n, NULL, 0, s->now) != 0) return -1;
    return xie_buf_delete(b, pos, n);
}

static int fuzz_private_bytes(unsigned long long *out)
{
    PROCESS_MEMORY_COUNTERS_EX counters;
    ZeroMemory(&counters, sizeof(counters));
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&counters,
                              sizeof(counters))) {
        return -1;
    }
    *out = (unsigned long long)counters.PrivateUsage;
    return 0;
}

static unsigned long long fuzz_handle_count(void)
{
    DWORD n = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &n) ? (unsigned long long)n : 0;
}

static int fuzz_bytes_are(const xie_buffer *b, const char *want, size_t want_len)
{
    if (b->len != want_len) return 0;
    return want_len == 0 || memcmp(b->data, want, want_len) == 0;
}

/* Snapshot the buffer for the undo-cycle comparison. The capacity check is a
 * fuzz invariant, not a formality: a cap rule that let an insert overshoot the
 * snapshot would turn the memcpy into a heap overflow (the first version had
 * exactly that bug and the review caught it). */
static int fuzz_snapshot(char *dst, size_t cap, const xie_buffer *b, size_t *out_len)
{
    if (b->len >= cap) {
        printf("fuzz FAIL: buffer %zu bytes does not fit a %zu-byte snapshot\n", b->len, cap);
        return -1;
    }
    *out_len = b->len;
    memcpy(dst, b->data ? b->data : "", b->len);
    return 0;
}

/* The block-table and display-model invariants (SPEC §7). Returns 0 when the
 * text still tiles cleanly. */
static int fuzz_check_text(const char *text, size_t len)
{
    xie_blocks blocks;
    xie_blocks_init(&blocks);
    if (xie_blocks_build(&blocks, text, len) != 0) {
        printf("fuzz FAIL: block build failed at len %zu\n", len);
        xie_blocks_free(&blocks);
        return 1;
    }

    int ok = 1;
    if (len > 0 && blocks.count == 0) ok = 0;
    if (len == 0 && blocks.count != 0) ok = 0;
    if (ok && blocks.count > 0) {
        if (blocks.items[0].start != 0 || blocks.items[blocks.count - 1].end != len) ok = 0;
        for (size_t i = 0; ok && i < blocks.count; i++) {
            if (blocks.items[i].end <= blocks.items[i].start) ok = 0;
            if (i + 1 < blocks.count) {
                if (blocks.items[i + 1].start != blocks.items[i].end) ok = 0;
                if (blocks.items[i + 1].first_line != blocks.items[i].last_line + 1) ok = 0;
            }
        }
    }
    if (!ok) {
        printf("fuzz FAIL: block table does not tile the text (len %zu, %zu blocks)\n", len,
               blocks.count);
        xie_blocks_free(&blocks);
        return 1;
    }

    xie_display display;
    xie_display_init(&display);
    if (xie_display_build(&display, text, len, &blocks) != 0) {
        printf("fuzz FAIL: display build failed at len %zu\n", len);
        xie_display_free(&display);
        xie_blocks_free(&blocks);
        return 1;
    }
    if (display.count != blocks.count) ok = 0;

    for (size_t i = 0; ok && i < display.count; i++) {
        const xie_display_block *blk = xie_display_ready(&display, i);
        if (!blk) {
            ok = 0;
            break;
        }
        /* One display block per source block, same source range: the preview
         * uses the index as a scroll anchor (ADR-0012). */
        if (blk->src_start != blocks.items[i].start || blk->src_end != blocks.items[i].end) ok = 0;
        for (size_t r = 0; ok && r < blk->nrows; r++) {
            if (blk->rows[r].src_start < blk->src_start) ok = 0;
            if (blk->rows[r].src_end > blk->src_end) ok = 0;
            if (blk->rows[r].src_start > blk->rows[r].src_end) ok = 0;
        }
    }
    if (!ok) {
        printf("fuzz FAIL: display model disagrees with the block table (len %zu, %zu/%zu)\n", len,
               display.count, blocks.count);
    }

    xie_display_free(&display);
    xie_blocks_free(&blocks);
    return ok ? 0 : 1;
}

/* A random note body for the index side of the fuzz: links, keys that collide,
 * code that must not count, and text around them. */
static size_t fuzz_note_text(char *out, size_t cap, unsigned int r)
{
    static const char *const parts[] = {
        "see [[a]] ",
        "and [[B]] ",
        "[[note]] ",
        "[[target]] ",
        "[[\xE4\xB8\xAD\xE6\x96\x87]] ",
        "[[missing]] ",
        "`[[a]]` ",
        "```\n[[a]]\n```\n",
        "plain text ",
        "[[a|b]] ",
        "[[ a ]] ",
        "\n",
        "## heading ",
        "- item ",
        "> quote ",
    };
    size_t n = 0;
    int count = 1 + (int)((r >> 3) % 5);
    for (int k = 0; k < count; k++) {
        const char *p = parts[(r >> ((k * 3) % 16)) % (sizeof(parts) / sizeof(parts[0]))];
        size_t m = strlen(p);
        if (n + m >= cap) break;
        memcpy(out + n, p, m);
        n += m;
    }
    out[n] = 0;
    return n;
}

/* Incremental index == rebuild from the same final texts (SPEC §7). */
static int fuzz_index_same(const xie_index *a, const xie_index *b)
{
    if (xie_index_count(a) != xie_index_count(b)) return 0;

    for (size_t i = 0; i < FUZZ_NOTES; i++) {
        const xie_index_note *na = xie_index_find(a, fuzz_paths[i]);
        const xie_index_note *nb = xie_index_find(b, fuzz_paths[i]);
        if ((na == NULL) != (nb == NULL)) return 0;
        if (!na || !nb) continue;
        if (na->nlinks != nb->nlinks) return 0;
        for (size_t k = 0; k < na->nlinks; k++) {
            if (wcscmp(na->links[k].key, nb->links[k].key) != 0) return 0;
            if (na->links[k].offset != nb->links[k].offset) return 0;
            if (na->links[k].line_start != nb->links[k].line_start) return 0;
            if (na->links[k].line_len != nb->links[k].line_len) return 0;
        }
    }

    for (size_t i = 0; i < sizeof(fuzz_keys) / sizeof(fuzz_keys[0]); i++) {
        const xie_index_note *ta = NULL;
        const xie_index_note *tb = NULL;
        size_t ca = xie_index_targets(a, fuzz_keys[i], &ta);
        size_t cb = xie_index_targets(b, fuzz_keys[i], &tb);
        if (ca != cb) return 0;
        if ((ta == NULL) != (tb == NULL)) return 0;
        if (ta && tb && wcscmp(ta->path, tb->path) != 0) return 0;
    }
    return 1;
}

static int fuzz_index_put(xie_index *index, const wchar_t *path, const char *text, size_t len)
{
    xie_index_note note;
    xie_index_note_init(&note);
    if (xie_index_parse(&note, path, text, len) != 0) {
        xie_index_note_free(&note);
        return -1;
    }
    if (xie_index_put(index, &note) != 0) {
        xie_index_note_free(&note);
        return -1;
    }
    return 0;
}

static int fuzz_index_rebuild(const xie_index *incremental,
                              char texts[FUZZ_NOTES][FUZZ_NOTE_TEXT_MAX], const size_t *lens)
{
    xie_index rebuilt;
    xie_index_init(&rebuilt);
    for (size_t i = 0; i < FUZZ_NOTES; i++) {
        if (fuzz_index_put(&rebuilt, fuzz_paths[i], texts[i], lens[i]) != 0) {
            xie_index_free(&rebuilt);
            return -1;
        }
    }
    int same = fuzz_index_same(incremental, &rebuilt);
    if (!same) printf("fuzz FAIL: incremental index differs from a full rebuild\n");
    xie_index_free(&rebuilt);
    return same ? 0 : 1;
}

static void fuzz_format_mb(unsigned long long bytes, char *out, size_t cap)
{
    _snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    out[cap - 1] = 0;
}

/* The fuzz entry point. `seconds` is the wall-clock budget (600 for the
 * acceptance run, 30 for the commit gate). Returns 0 when the whole run held
 * every invariant and the memory envelope stayed flat. */
static int test_fuzz(double seconds)
{
    static const char seed_text[] = "# fuzz\n"
                                    "\n"
                                    "A paragraph with \xE4\xB8\xAD\xE6\x96\x87 text and [[a]].\n"
                                    "\n"
                                    "- one\n"
                                    "- two\n"
                                    "\n"
                                    "> quote\n"
                                    "\n"
                                    "```\n"
                                    "code [[note]]\n"
                                    "```\n"
                                    "\n"
                                    "| a | b |\n"
                                    "|---|---|\n"
                                    "| 1 | 2 |\n"
                                    "\n"
                                    "---\n";

    fuzz_state s;
    ZeroMemory(&s, sizeof(s));
    s.rng = 0x9E3779B9u ^ (unsigned int)GetCurrentProcessId();
    s.now = 1000;

    xie_buffer buffer;
    xie_buf_init(&buffer);
    if (xie_buf_set(&buffer, seed_text, sizeof(seed_text) - 1) != 0) return 1;
    xie_undo undo;
    xie_undo_init(&undo);

    char texts[FUZZ_NOTES][FUZZ_NOTE_TEXT_MAX];
    size_t lens[FUZZ_NOTES];
    xie_index incremental;
    xie_index_init(&incremental);
    for (size_t i = 0; i < FUZZ_NOTES; i++) {
        lens[i] = fuzz_note_text(texts[i], FUZZ_NOTE_TEXT_MAX, fuzz_next(&s.rng));
        if (fuzz_index_put(&incremental, fuzz_paths[i], texts[i], lens[i]) != 0) {
            printf("fuzz FAIL: could not seed the index\n");
            xie_index_free(&incremental);
            xie_undo_free(&undo);
            xie_buf_free(&buffer);
            return 1;
        }
    }

    /* The origin of the current undo cycle. Bounded by FUZZ_TEXT_MAX; the
     * extra 64 bytes are defence in depth against a future edit rule that
     * overshoots by one chunk. */
    char *origin = (char *)malloc(FUZZ_TEXT_MAX + 64);
    if (!origin) {
        printf("fuzz FAIL: out of memory\n");
        xie_index_free(&incremental);
        xie_undo_free(&undo);
        xie_buf_free(&buffer);
        return 1;
    }
    size_t origin_len = 0;
    if (fuzz_snapshot(origin, FUZZ_TEXT_MAX + 64, &buffer, &origin_len) != 0) {
        xie_index_free(&incremental);
        xie_undo_free(&undo);
        xie_buf_free(&buffer);
        free(origin);
        return 1;
    }

    char baseline_text[32], max_text[32], final_text[32];
    unsigned long long baseline = 0, max_private = 0, final_private = 0;
    unsigned long long handles_before = fuzz_handle_count();
    unsigned long long handles_warm = 0;
    unsigned long long handles_after = handles_before;
    size_t edits_in_cycle = 0;

    LARGE_INTEGER freq, t0;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    double next_sample = 0.0;
    double next_report = 5.0;
    double next_heap_check = 5.0;

    int rc = 0;
    printf("fuzz: %.0f s budget, seed 0x%08x\n", seconds, s.rng);
    fflush(stdout);

    for (;;) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        double elapsed = (double)(now.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
        if (elapsed >= seconds) break;

        if (fuzz_edit(&s, &undo, &buffer) != 0) {
            printf("fuzz FAIL: edit %zu could not be recorded\n", s.edits);
            rc = 1;
            break;
        }
        s.edits++;

        if (s.iterations % FUZZ_BLOCK_EVERY == 0) {
            if (fuzz_check_text(buffer.data ? buffer.data : "", buffer.len) != 0) {
                rc = 1;
                break;
            }
            s.block_checks++;
        }

        if (s.iterations % FUZZ_INDEX_EVERY == 0) {
            size_t slot = (size_t)(fuzz_next(&s.rng) >> 8) % FUZZ_NOTES;
            lens[slot] = fuzz_note_text(texts[slot], FUZZ_NOTE_TEXT_MAX, fuzz_next(&s.rng));
            if (fuzz_index_put(&incremental, fuzz_paths[slot], texts[slot], lens[slot]) != 0) {
                printf("fuzz FAIL: incremental index update %zu failed\n", s.iterations);
                rc = 1;
                break;
            }
        }
        if (s.iterations % FUZZ_INDEX_REBUILD_EVERY == 0) {
            int same = fuzz_index_rebuild(&incremental, texts, lens);
            if (same != 0) {
                rc = 1;
                break;
            }
            s.index_rebuilds++;
        }

        /* Undo back to the cycle's origin, then redo to where we were: the
         * two directions are held to the same standard. A reset afterwards
         * bounds the history, so a leak cannot hide behind "the history is
         * supposed to grow". */
        edits_in_cycle++;
        if (edits_in_cycle >= FUZZ_UNDO_BATCH) {
            char *latest = (char *)malloc(FUZZ_TEXT_MAX + 64);
            if (!latest) {
                printf("fuzz FAIL: out of memory for the redo copy\n");
                rc = 1;
                break;
            }
            size_t latest_len = 0;
            if (fuzz_snapshot(latest, FUZZ_TEXT_MAX + 64, &buffer, &latest_len) != 0) {
                free(latest);
                rc = 1;
                break;
            }

            size_t undone = 0;
            while (xie_undo_apply(&undo, &buffer, 0, NULL) == 0) undone++;
            if (!fuzz_bytes_are(&buffer, origin, origin_len)) {
                printf(
                    "fuzz FAIL: undo to the origin is not byte-identical (%zu edits, %zu undone)\n",
                    edits_in_cycle, undone);
                free(latest);
                rc = 1;
                break;
            }
            while (xie_undo_apply(&undo, &buffer, 1, NULL) == 0) {
            }
            if (!fuzz_bytes_are(&buffer, latest, latest_len)) {
                printf("fuzz FAIL: redo to the latest state is not byte-identical\n");
                free(latest);
                rc = 1;
                break;
            }
            free(latest);
            xie_undo_reset(&undo);
            s.undo_cycles++;

            origin_len = 0;
            if (fuzz_snapshot(origin, FUZZ_TEXT_MAX + 64, &buffer, &origin_len) != 0) {
                rc = 1;
                break;
            }
            edits_in_cycle = 0;
        }

        s.iterations++;

        if (elapsed >= next_sample) {
            unsigned long long bytes = 0;
            if (fuzz_private_bytes(&bytes) != 0) {
                printf("fuzz FAIL: could not read process memory\n");
                rc = 1;
                break;
            }
            final_private = bytes;
            /* The first three seconds are warm-up: heaps and the CRT settle
             * from a cold start. Only the envelope after that is the leak
             * signal, and the handle baseline is taken at the same moment. */
            if (elapsed * 1000.0 >= (double)FUZZ_WARMUP_MS) {
                if (baseline == 0) {
                    baseline = bytes;
                    handles_warm = fuzz_handle_count();
                }
                if (bytes > max_private) max_private = bytes;
            }
            next_sample = elapsed + 0.25;
        }

        if (elapsed >= next_heap_check) {
            /* Best effort: a small overrun can land in the next block's slack
             * and a large one aborts the process before this prints (a crash
             * is still a failing exit code). This catches the overruns that
             * corrupt the heap in place. */
            if (!HeapValidate(GetProcessHeap(), 0, NULL)) {
                printf("fuzz FAIL: the process heap is corrupt after %zu edits\n", s.edits);
                rc = 1;
                break;
            }
            next_heap_check = elapsed + 5.0;
        }

        if (elapsed >= next_report) {
            fuzz_format_mb(final_private, final_text, sizeof(final_text));
            printf("fuzz: %.0f s, %zu edits, %zu block checks, %zu undo cycles, private %s\n",
                   elapsed, s.edits, s.block_checks, s.undo_cycles, final_text);
            fflush(stdout);
            next_report += 5.0;
        }
    }

    if (rc == 0) {
        /* One last check on the final text, plus the undo cycle that is in
         * progress: the budget can end mid-cycle, and the origin promise must
         * hold for the edits made so far. */
        if (fuzz_check_text(buffer.data ? buffer.data : "", buffer.len) != 0) rc = 1;
        if (rc == 0 && edits_in_cycle > 0) {
            size_t undone = 0;
            while (xie_undo_apply(&undo, &buffer, 0, NULL) == 0) undone++;
            if (!fuzz_bytes_are(&buffer, origin, origin_len)) {
                printf("fuzz FAIL: the final partial cycle does not undo to its origin "
                       "(%zu edits, %zu undone)\n",
                       edits_in_cycle, undone);
                rc = 1;
            } else {
                s.undo_cycles++;
            }
        }
    }

    /* The last interval between checks (and every run shorter than 5 s) gets
     * one walk too, so the final state is covered. */
    if (rc == 0 && !HeapValidate(GetProcessHeap(), 0, NULL)) {
        printf("fuzz FAIL: the process heap is corrupt at the end of the run\n");
        rc = 1;
    }

    free(origin);

    handles_after = fuzz_handle_count();

    if (rc == 0) {
        if (baseline == 0 || max_private == 0 || handles_warm == 0) {
            printf("fuzz FAIL: the run was too short to sample memory after warm-up\n");
            rc = 1;
        } else if (max_private - baseline > FUZZ_LEAK_BUDGET_BYTES) {
            rc = 1;
        } else if (handles_after > handles_warm + 4) {
            rc = 1;
        }
    }

    if (rc == 0) {
        fuzz_format_mb(baseline, baseline_text, sizeof(baseline_text));
        fuzz_format_mb(max_private, max_text, sizeof(max_text));
        fuzz_format_mb(final_private, final_text, sizeof(final_text));
        printf("fuzz: %zu edits, %zu block checks, %zu undo cycles, %zu index rebuilds\n", s.edits,
               s.block_checks, s.undo_cycles, s.index_rebuilds);
        printf("fuzz: private baseline %s, peak %s, final %s; handles %llu -> %llu (warm %llu)\n",
               baseline_text, max_text, final_text, handles_before, handles_after, handles_warm);
        printf("fuzz OK\n");
    } else if (baseline != 0) {
        fuzz_format_mb(baseline, baseline_text, sizeof(baseline_text));
        fuzz_format_mb(max_private, max_text, sizeof(max_text));
        fuzz_format_mb(final_private, final_text, sizeof(final_text));
        printf("fuzz FAIL: memory baseline %s, peak %s, final %s (budget %llu MB growth), "
               "handles %llu -> %llu (warm %llu)\n",
               baseline_text, max_text, final_text,
               (unsigned long long)(FUZZ_LEAK_BUDGET_BYTES / (1024ull * 1024ull)), handles_before,
               handles_after, handles_warm);
    }

    xie_index_free(&incremental);
    xie_undo_free(&undo);
    xie_buf_free(&buffer);
    return rc;
}

int main(int argc, char **argv)
{
    /* `test_core --fuzz [seconds]` is the headless fuzz (SPEC §7). No argument
     * means the ten-minute acceptance run. */
    if (argc >= 2 && strcmp(argv[1], "--fuzz") == 0) {
        double seconds = 600.0;
        if (argc >= 3) {
            char *end = NULL;
            double value = strtod(argv[2], &end);
            if (end && *end == 0 && value > 0.0) seconds = value;
        }
        return test_fuzz(seconds);
    }

    test_kinds();
    test_heading_levels();
    test_list_marker();
    test_row_markers();
    test_display_model();
    test_display_edges();
    test_display_inline_runs();
    test_display_hashes();
    test_block_at_line();
    test_grouping();
    test_coverage_samples();
    test_parse_budget();
    test_vault_names();
    test_vault_allowed();
    test_vault_inside();
    test_vault_tree();
    test_vault_sort();
    test_vault_budget();
    test_vault_long_path();
    test_file_decode();
    test_file_encode();
    test_file_round_trip();
    test_file_round_trip_limits();
    test_buffer_normalize_eol();
    test_open_budget();
    test_doc_dirty();
    test_doc_conflict();
    test_doc_reload();
    test_doc_absent_disk();
    test_doc_title();
    test_undo_one_edit();
    test_undo_replace();
    test_undo_merge_typing();
    test_undo_merge_window();
    test_undo_newline_splits();
    test_undo_deleting_newline_splits();
    test_undo_break_splits();
    test_undo_merge_deletes();
    test_undo_merge_kinds();
    test_undo_save_point();
    test_undo_save_point_identity();
    test_undo_redo_to_latest();
    test_undo_reset();
    test_undo_fuzz();
    test_index_parse();
    test_index_keys();
    test_index_targets();
    test_index_incremental_matches_rebuild();

    if (g_failures) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("test_core OK\n");
    return 0;
}
