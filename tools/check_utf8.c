/* xie_utf8_check — every text file in the working tree must be valid UTF-8.
 *
 * A PowerShell Get-Content/Set-Content round trip on Windows PowerShell 5.1
 * reads with the ANSI code page and writes it back; that truncated a UTF-8 em
 * dash into E2 80 3F and ate a newline (ticket #2). An editor that substitutes
 * invalid bytes hides the damage, so check the bytes.
 *
 * Usage: check_utf8 <root>
 * Built and run by the utf8-check CMake target, so the commit gate checks it
 * without a script. */
#include "tool.h"

static const wchar_t *g_root;
static int g_bad;
static int g_checked;

static int is_binary_ext(const wchar_t *path)
{
    static const wchar_t *const exts[] = {
        L".png",  L".jpg", L".jpeg", L".gif", L".ico", L".bmp", L".tif",
        L".tiff", L".exe", L".dll",  L".obj", L".lib", L".o",   L".a",
        L".bin",  L".pyc", L".zip",  L".7z",  L".gz",  L".zst", L".pdf",
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (xie_tool_has_ext(path, exts[i])) return 1;
    }
    return 0;
}

static int skip_dir(const wchar_t *name)
{
    if (_wcsicmp(name, L".git") == 0) return 1;
    if (_wcsnicmp(name, L"build", 5) == 0) return 1; /* build*, build-check */
    return 0;
}

/* Strict UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF. */
static int valid_utf8(const unsigned char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        if (c < 0x80) {
            i++;
            continue;
        }

        size_t len;
        unsigned int cp;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07u;
        } else {
            return 0;
        }

        if (i + len > n) return 0;
        for (size_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + k] & 0x3Fu);
        }

        if (len == 2 && cp < 0x80u) return 0;
        if (len == 3 && cp < 0x800u) return 0;
        if (len == 4 && cp < 0x10000u) return 0;
        if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;
        if (cp > 0x10FFFFu) return 0;
        i += len;
    }
    return 1;
}

static void on_file(const wchar_t *path)
{
    if (is_binary_ext(path)) return;

    unsigned char *buf = NULL;
    size_t len = 0;
    if (xie_tool_read(path, &buf, &len) != 0) {
        g_bad++;
        wprintf(L"cannot read: %ls\n", path + wcslen(g_root) + 1);
        return;
    }

    g_checked++;
    if (!valid_utf8(buf, len)) {
        g_bad++;
        wprintf(L"not utf-8: %ls\n", path + wcslen(g_root) + 1);
    }
    free(buf);
}

int main(int argc, char **argv)
{
    wchar_t root[1024];
    if (argc < 2 || xie_tool_root(argv[1], root, 1024) != 0) {
        fprintf(stderr, "usage: check_utf8 <root>\n");
        return 2;
    }

    g_root = root;
    xie_tool_walk(root, skip_dir, on_file);

    if (g_bad > 0) {
        wprintf(L"%d file(s) are not valid UTF-8\n", g_bad);
        return 1;
    }
    wprintf(L"utf-8: %d text file(s) OK\n", g_checked);
    return 0;
}
