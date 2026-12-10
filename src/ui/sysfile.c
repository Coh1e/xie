/* WIN32_LEAN_AND_MEAN keeps the common dialogs out of windows.h, so they are
 * included here, and their prerequisites come first: mingw's commdlg.h declares
 * IPrintDialogCallback through WIDL-generated headers that only type-check once
 * objidl.h has been seen. This must happen BEFORE sysfile.h, whose compat.h
 * pulls in d2d1.h -> unknwn.h and leaves commdlg.h broken if it comes later.
 * Same family of trap as ADR-0001's COBJMACROS rule. */
#include <objbase.h>
#include <objidl.h>
#include <commdlg.h>
#include <shellapi.h>

#include "sysfile.h"

#include <stdlib.h>
#include <string.h>

#define XIE_READ_CHUNK (64 * 1024)

/* comdlg32 on recent Windows is version 6; OFN_EXPLORER asks for the shell's
 * common dialog rather than the Windows 3.1 list box. */
#define XIE_OFN_FLAGS                                                                              \
    (OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR)

int xie_sys_open_dialog(HWND owner, WCHAR *path, size_t cap)
{
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Markdown (*.md)\0*.md\0Text (*.txt)\0*.txt\0All files\0*.*\0\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = (DWORD)cap;
    ofn.lpstrTitle = L"\x6253\x5F00"; /* 打开 */
    ofn.Flags = XIE_OFN_FLAGS;
    path[0] = 0;
    return GetOpenFileNameW(&ofn) ? 1 : 0;
}

int xie_sys_save_dialog(HWND owner, WCHAR *path, size_t cap)
{
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Markdown (*.md)\0*.md\0All files\0*.*\0\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = (DWORD)cap;
    ofn.lpstrTitle = L"\x53E6\x5B58\x4E3A"; /* 另存为 */
    ofn.lpstrDefExt = L"md";
    ofn.Flags =
        OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    path[0] = 0;
    return GetSaveFileNameW(&ofn) ? 1 : 0;
}

/* The shell folder picker lives in shlobj.h, whose mingw declarations only
 * compile in a special COM include order (ADR-0001). Declaring the two flat
 * entry points we use is smaller than importing that trap into every TU. */
typedef void *XIE_PIDLIST;

/* Exact layout of BROWSEINFOW from shlobj.h (which we cannot include here);
 * changing this struct without changing the Win32 one is a runtime crash. */
typedef struct {
    HWND hwndOwner;
    void *pidlRoot;
    LPWSTR pszDisplayName;
    LPCWSTR lpszTitle;
    UINT ulFlags;
    void *lpfn;
    LPARAM lParam;
    int iImage;
} XIE_BROWSEINFOW;

/* BIF_* values from shlobj.h, named here instead of importing the header's COM
 * trap. */
#define XIE_BIF_RETURNONLYFSDIRS 0x00000001
#define XIE_BIF_EDITBOX 0x00000010
#define XIE_BIF_NEWDIALOGSTYLE 0x00000040

extern XIE_PIDLIST WINAPI SHBrowseForFolderW(XIE_BROWSEINFOW *bi);
extern BOOL WINAPI SHGetPathFromIDListW(XIE_PIDLIST pidl, LPWSTR path);

int xie_sys_pick_folder(HWND owner, WCHAR *path, size_t cap)
{
    if (!path || cap == 0) return 0;
    path[0] = 0;

    WCHAR display[MAX_PATH];
    XIE_BROWSEINFOW bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.hwndOwner = owner;
    bi.pszDisplayName = display;
    bi.lpszTitle = L"\x9009\x62E9\x7B14\x8BB0\x6839"; /* 选择笔记根 */
    bi.ulFlags = XIE_BIF_RETURNONLYFSDIRS | XIE_BIF_EDITBOX | XIE_BIF_NEWDIALOGSTYLE;

    XIE_PIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return 0;

    BOOL ok = SHGetPathFromIDListW(pidl, path);
    CoTaskMemFree(pidl);
    if (!ok) path[0] = 0;
    return ok ? 1 : 0;
}

int xie_sys_show_in_explorer(const WCHAR *path, int is_dir)
{
    if (!path || !*path) return -1;
    WCHAR args[XIE_PATH_MAX + 32];
    int n;
    if (is_dir) {
        n = _snwprintf(args, XIE_PATH_MAX + 32, L"\"%ls\"", path);
    } else {
        n = _snwprintf(args, XIE_PATH_MAX + 32, L"/select,\"%ls\"", path);
    }
    args[XIE_PATH_MAX + 31] = 0;
    if (n <= 0 || (size_t)n >= XIE_PATH_MAX + 32) return -1;

    HINSTANCE r = ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
    return ((INT_PTR)r > 32) ? 0 : -1;
}

int xie_sys_read(const WCHAR *path, char **bytes, size_t *len, DWORD *err)
{
    *bytes = NULL;
    *len = 0;
    if (err) *err = 0;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = GetLastError();
        return -1;
    }

    /* Grow by chunks rather than trusting GetFileSize: a file can grow while
     * we read it, and a 0-byte size would otherwise mean a 0-byte buffer. */
    size_t cap = XIE_READ_CHUNK, n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        CloseHandle(h);
        if (err) *err = ERROR_NOT_ENOUGH_MEMORY;
        return -1;
    }

    for (;;) {
        if (n + XIE_READ_CHUNK + 1 > cap) {
            size_t next = cap * 2;
            char *p = (char *)realloc(buf, next);
            if (!p) {
                free(buf);
                CloseHandle(h);
                if (err) *err = ERROR_NOT_ENOUGH_MEMORY;
                return -1;
            }
            buf = p;
            cap = next;
        }
        DWORD want = (DWORD)XIE_READ_CHUNK; /* DWORD read count: one chunk each */
        DWORD got = 0;
        if (!ReadFile(h, buf + n, want, &got, NULL)) {
            DWORD e = GetLastError();
            free(buf);
            CloseHandle(h);
            if (err) *err = e;
            return -1;
        }
        if (got == 0) break;
        n += got;
    }

    CloseHandle(h);
    buf[n] = 0;
    *bytes = buf;
    *len = n;
    return 0;
}

void xie_sys_observe(const WCHAR *path, xie_disk_state *state)
{
    state->exists = 0;
    state->len = 0;
    state->fingerprint = 0;

    char *bytes = NULL;
    size_t n = 0;
    DWORD err = 0;
    if (xie_sys_read(path, &bytes, &n, &err) != 0) return;

    state->exists = 1;
    state->len = n;
    state->fingerprint = xie_doc_fingerprint(bytes, n);
    free(bytes);
}

/* The temporary name is "<path>.xie-tmp-<pid>-<tick>", in the same directory.
 * A stale temporary from a crashed run is overwritten, never picked up: its
 * name changes every run. */
static int make_temp_name(const WCHAR *path, WCHAR *out, size_t cap)
{
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    int n = _snwprintf(out, cap, L"%ls.xie-tmp-%lu-%llx", path,
                       (unsigned long)GetCurrentProcessId(), (unsigned long long)tick.QuadPart);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int xie_sys_write_atomic(const WCHAR *path, const char *bytes, size_t n, DWORD *err)
{
    if (err) *err = 0;

    WCHAR tmp[XIE_PATH_MAX];
    if (make_temp_name(path, tmp, XIE_PATH_MAX) != 0) {
        if (err) *err = ERROR_BUFFER_OVERFLOW;
        return -1;
    }

    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = GetLastError();
        return -1;
    }

    /* WriteFile takes a DWORD count; 1 MB documents are far below that, but
     * loop anyway so a huge file cannot silently truncate. */
    size_t off = 0;
    while (off < n) {
        size_t left = n - off;
        DWORD want = left > 0x10000000u ? 0x10000000u : (DWORD)left;
        DWORD put = 0;
        if (!WriteFile(h, bytes + off, want, &put, NULL) || put != want) {
            DWORD e = GetLastError();
            CloseHandle(h);
            DeleteFileW(tmp);
            if (err) *err = e ? e : ERROR_WRITE_FAULT;
            return -1;
        }
        off += put;
    }

    /* FlushFileBuffers before the replace: WRITE_THROUGH covers the write but
     * the rename has to see the data on disk, or a power cut renames an empty
     * file over the good one. */
    if (!FlushFileBuffers(h)) {
        DWORD e = GetLastError();
        CloseHandle(h);
        DeleteFileW(tmp);
        if (err) *err = e;
        return -1;
    }
    CloseHandle(h);

    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD e = GetLastError();
        DeleteFileW(tmp);
        if (err) *err = e;
        return -1;
    }
    return 0;
}

const WCHAR *xie_sys_base_name(const WCHAR *path)
{
    if (!path) return L"";
    const WCHAR *base = path;
    for (const WCHAR *p = path; *p; p++) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    return base;
}

int xie_sys_is_temp_name(const WCHAR *path)
{
    if (!path) return 0;
    return wcsstr(xie_sys_base_name(path), L".xie-tmp-") != NULL;
}
