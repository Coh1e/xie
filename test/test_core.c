/* Headless checks for the pure-C core: block table invariants and behaviour.
 * Console program: exit code 0 = all passed. No Windows UI, no DWrite. */
#include "core/blocks.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_failures;

#define CHECK(cond, what)                                            \
    do {                                                             \
        if (!(cond)) {                                               \
            printf("FAIL  %s  (%s:%d)\n", what, __FILE__, __LINE__); \
            g_failures++;                                            \
        }                                                            \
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
    const char *doc =
        "# Title\n"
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

int main(void)
{
    test_kinds();
    test_grouping();
    test_coverage_samples();
    test_parse_budget();

    if (g_failures) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("test_core OK\n");
    return 0;
}
