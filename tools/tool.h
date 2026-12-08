/* Small helpers shared by the dev tools in tools/. Not part of the editor:
 * these run at build/commit time, so Windows is fine here. */
#ifndef XIE_TOOLS_TOOL_H
#define XIE_TOOLS_TOOL_H

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef int (*xie_tool_skip_dir)(const wchar_t *name);
typedef void (*xie_tool_file)(const wchar_t *path);

/* Walk dir recursively. skip_dir may be NULL; on_file runs for every regular
 * file. Paths are wide because Windows APIs are; the tools print them as-is. */
static void xie_tool_walk(const wchar_t *dir, xie_tool_skip_dir skip_dir, xie_tool_file on_file)
{
    wchar_t pattern[1024];
    _snwprintf(pattern, 1024, L"%ls/*", dir);
    pattern[1023] = 0;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }

        wchar_t path[1024];
        _snwprintf(path, 1024, L"%ls/%ls", dir, fd.cFileName);
        path[1023] = 0;

        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!skip_dir || !skip_dir(fd.cFileName)) xie_tool_walk(path, skip_dir, on_file);
        } else if (on_file) {
            on_file(path);
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

/* Read a whole file into a malloc'd buffer (NUL terminated). Returns 0 on
 * success; the caller frees *out. */
static int xie_tool_read(const wchar_t *path, unsigned char **out, size_t *out_len)
{
    FILE *f = _wfopen(path, L"rb");
    if (!f) return -1;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long size = ftell(f);
    if (size < 0) {
        fclose(f);
        return -1;
    }
    rewind(f);

    unsigned char *buf = (unsigned char *)malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size) {
        free(buf);
        return -1;
    }

    buf[got] = 0;
    *out = buf;
    *out_len = got;
    return 0;
}

/* Convert argv[1] to a wide path with trailing separators removed. */
static int xie_tool_root(const char *arg, wchar_t *out, size_t cap)
{
    if (!arg || cap == 0) return -1;
    if (MultiByteToWideChar(CP_UTF8, 0, arg, -1, out, (int)cap) <= 0) return -1;

    size_t n = wcslen(out);
    while (n > 0 && (out[n - 1] == L'/' || out[n - 1] == L'\\')) out[--n] = 0;
    return 0;
}

/* Case-insensitive "does path end with ext". */
static int xie_tool_has_ext(const wchar_t *path, const wchar_t *ext)
{
    size_t n = wcslen(path);
    size_t e = wcslen(ext);
    if (n < e) return 0;
    return _wcsicmp(path + n - e, ext) == 0;
}

#endif /* XIE_TOOLS_TOOL_H */
