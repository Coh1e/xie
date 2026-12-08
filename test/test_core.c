/* Headless checks for the pure-C core: block table invariants and behaviour.
 * Console program: exit code 0 = all passed. No Windows UI, no DWrite. */
#include "core/blocks.h"
#include "core/buffer.h"
#include "core/document.h"
#include "core/fileio.h"

#include <stdio.h>
#include <stdlib.h>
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

/* ------------------------------------------------------------ file io */

/* Decode a literal file image and compare against the expected buffer text.
 * The expected text is a byte literal, not a string literal: the buffer keeps
 * every byte it was given except BOM and \r, including NULs. */
static void check_decode(const char *bytes, size_t n, xie_eol want_eol,
                         const char *want_text, size_t want_len, const char *label)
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
static void check_decode_str(const char *bytes, size_t n, xie_eol want_eol,
                             const char *want_text, const char *label)
{
    check_decode(bytes, n, want_eol, want_text, strlen(want_text), label);
}

static void test_file_decode(void)
{
    /* A BOM is file-container detail: it must not reach the buffer, or the
     * caret gets a zero-width character in front of it and Home needs two
     * presses. */
    check_decode_str("\xEF\xBB\xBF# Title\n", 11, XIE_EOL_LF, "# Title\n",
                     "bom is stripped");
    /* A BOM-only file is the empty document. */
    check_decode_str("\xEF\xBB\xBF", 3, XIE_EOL_LF, "", "bom-only file is empty");
    /* No BOM, no worries. */
    check_decode_str("# Title\n", 8, XIE_EOL_LF, "# Title\n", "plain utf-8, no bom");
    /* A leading U+FEFF that is not the first three bytes is real text. */
    check_decode_str("a\xEF\xBB\xBF", 4, XIE_EOL_LF, "a\xEF\xBB\xBF",
                     "inner U+FEFF is text");

    /* Dominant newline = the one that is not there: the buffer drops all \r. */
    check_decode_str("a\r\nb\r\nc\r\n", 9, XIE_EOL_CRLF, "a\nb\nc\n",
                     "crlf file is recorded as crlf");
    check_decode_str("a\nb\nc\n", 6, XIE_EOL_LF, "a\nb\nc\n", "lf file is recorded as lf");

    /* Mixed styles take the first newline that appears, not the majority, and
     * the file is unified to that style (GLOSSARY: 琛屽熬椋庢牸). Every CRLF in the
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
        if (bom) { src += 3; n -= 3; }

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
    for (size_t k = 0; k + 1 < n; k++) if (big[k] == '\r' && big[k + 1] == '\n') crlf++;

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
    xie_doc_touch(doc);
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
    CHECK(xie_doc_save_decision(&doc, disk_observe(&d), XIE_CONFLICT_CANCEL)
              == XIE_SAVE_WRITTEN,
          "an unchanged disk is not a conflict");

    /* After a successful write the disk holds exactly these 5 bytes. */
    fake_disk written;
    disk_set(&written, "more\n");
    xie_doc_saved(&doc, disk_observe(&written), 0);
    CHECK(!xie_doc_dirty(&doc), "a successful save clears dirty");

    /* Ctrl+S twice running is the common case and must not self-conflict. */
    fake_disk after;
    disk_set(&after, "more\n");
    CHECK(xie_doc_save_decision(&doc, disk_observe(&after), XIE_CONFLICT_CANCEL)
              == XIE_SAVE_WRITTEN,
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
    CHECK(xie_doc_save_decision(&doc, disk_observe(&d), XIE_CONFLICT_CANCEL)
              == XIE_SAVE_CONFLICT,
          "external change is a conflict");
    CHECK(xie_doc_dirty(&doc), "cancel leaves the document dirty");

    /* Overwrite: the caller wrote the editor's bytes; the new baseline is
     * what we wrote, not what was there before. */
    fake_disk after_write;
    disk_set(&after_write, "a\nb\n");
    xie_doc_saved(&doc, disk_observe(&after_write), 0);
    CHECK(!xie_doc_dirty(&doc), "overwrite clears dirty");
    CHECK(xie_doc_save_decision(&doc, disk_observe(&after_write), XIE_CONFLICT_CANCEL)
              == XIE_SAVE_WRITTEN,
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
    CHECK(xie_doc_save_decision(&doc, disk_observe(&d), XIE_CONFLICT_CANCEL)
              == XIE_SAVE_WRITTEN,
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
    CHECK(xie_doc_save_decision(&doc, (xie_disk_state){ 0, 0, 0 }, XIE_CONFLICT_CANCEL)
              == XIE_SAVE_CONFLICT,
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

int main(void)
{
    test_kinds();
    test_grouping();
    test_coverage_samples();
    test_parse_budget();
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

    if (g_failures) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("test_core OK\n");
    return 0;
}
