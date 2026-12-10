/* M1 host: Win32 window + Direct2D + DirectWrite, hosting xie_editor.
 * Owns devices, DPI conversion, the IME plumbing and the message-to-command
 * translation; all document state lives in xie_editor (ADR-0003). */
#include "compat.h"
#include "com_guids.h"
#include "editor.h"
#include "panels.h"
#include "preview.h"
#include "settings.h"
#include "sysfile.h"
#include "tree.h"
#include "window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windowsx.h>
#include <wincodec.h>
#include <psapi.h>

#define XIE_CLASS_NAME L"XieMainWindow"
#define XIE_SIDEBAR_W 240.0f
#define XIE_PANEL_H 220.0f
#define XIE_TEXT_X 40.0f
#define XIE_TEXT_Y 32.0f
#define XIE_CONTENT_X (XIE_SIDEBAR_W + XIE_TEXT_X)
#define XIE_TIMER_CARET 1
#define XIE_WM_CHOOSE_VAULT (WM_APP + 12)
#define XIE_SMOKE_TREE_TIMEOUT 10000 /* safety net only; latency is --bench's job */
#define XIE_IDC_ARROW 32512          /* MAKEINTRESOURCEW(IDC_ARROW) */
#define XIE_IDC_IBEAM 32513          /* MAKEINTRESOURCEW(IDC_IBEAM) */

/* File-menu command ids. Recent entries occupy the next ten ids in list order,
 * so one dispatch handles them all (ticket #9). */
#define XIE_CMD_OPEN 100
#define XIE_CMD_SAVE 101
#define XIE_CMD_SAVE_AS 102
#define XIE_CMD_EXIT 103
#define XIE_CMD_RECENT_BASE 200
/* A separate id space: deriving it from the recent range would turn "clear"
 * into "open file 9" the day the cap grows (XIE_SETTINGS_RECENT_MAX). */
#define XIE_CMD_RECENT_CLEAR 300

/* The palette. File scope because --smoke's pixel probe asserts against the
 * same values the window draws with; k_bg is the clear colour. */
static const D2D1_COLOR_F k_bg = {0.98f, 0.98f, 0.97f, 1.0f};
static const D2D1_COLOR_F k_text = {0.14f, 0.14f, 0.16f, 1.0f};
static const D2D1_COLOR_F k_muted = {0.44f, 0.44f, 0.47f, 1.0f};
static const D2D1_COLOR_F k_sel = {0.72f, 0.82f, 0.96f, 1.0f};
static const D2D1_COLOR_F k_accent = {0.16f, 0.42f, 0.86f, 1.0f};
static const D2D1_COLOR_F k_code_bg = {0.93f, 0.93f, 0.91f, 1.0f};
static const D2D1_COLOR_F k_rule = {0.78f, 0.78f, 0.76f, 1.0f};

typedef struct {
    HINSTANCE inst;
    HWND hwnd;
    ID2D1Factory *d2d_factory;
    IDWriteFactory *dw_factory;
    ID2D1HwndRenderTarget *rt;
    xie_palette pal;
    IDWriteTextFormat *fmt_body;
    IDWriteTextFormat *fmt_debug;
    IDWriteTextFormat *fmt_tree;
    xie_editor ed;
    xie_preview pv;     /* read-only preview over the same text (ADR-0012) */
    int preview_on;     /* Ctrl+E: the middle area shows the preview, not source */
    xie_document doc;   /* the open file: path, style, dirty flag (ADR-0008) */
    xie_tree *tree;     /* vault sidebar; NULL in headless --smoke frames */
    xie_panels *panels; /* backlink panel + Ctrl+P (ADR-0014) */
    xie_settings settings;
    WCHAR settings_path[XIE_PATH_MAX];
    HMENU menu;   /* the File menu, rebuilt when the recent list changes */
    int headless; /* --smoke/--bench/--shot: no settings, no worker */
    int settings_error_shown;
    double open_ms; /* last open, up to the first paint (F12 overlay) */
    UINT dpi;
    float scale; /* dpi / 96: DIP -> client pixel */
    int dragging;
} App;

static App g;
static int g_debug;
static int g_ime_syncs;

/* DIP x is over the sidebar. One predicate for cursor, click, wheel and the
 * context menu: they used to disagree about negative x. */
static int app_sidebar_at(float dip_x)
{
    return dip_x >= 0.0f && dip_x < XIE_SIDEBAR_W;
}

/* Defined near the bench harness at the bottom; --bench calls it. */
static int xie_bench_open(IDWriteFactory *dw, IDWriteTextFormat *fmt);
static int xie_bench_frames(IDWriteFactory *dw, IDWriteTextFormat *fmt);
static int xie_bench_memory(IDWriteFactory *dw, IDWriteTextFormat *fmt);
static double xie_bench_cold_start(void);
static int xie_bench_vault(void);
static double open_now_ms(void);
static void app_error(LPCWSTR what, DWORD err);
static int app_save_settings(void);
/* Calibration offsets (DIPs) applied to the IME anchor while F12 is on:
 * Alt+arrows nudge it, Alt+0 resets. Lets us measure what the IME assumes
 * instead of guessing it. */
static int g_cand_dx;
static int g_cand_dy;

/* The first frame's text. It exercises every structurally styled block kind:
 * headings, a paragraph, a quote, a list, fenced code and a thematic break. */
static const char kSample[] =
    "# xie\n"
    "\n"
    "M2\xEF\xBC\x9A\xE5\x9D\x97\xE8\xA1\xA8\xE6\x8A\x8A\xE6\x96\x87\xE6\x9C\xAC"
    "\xE5\x88\x87\xE6\x88\x90\xE7\xBB\x93\xE6\x9E\x84\xEF\xBC\x8C\xE7\x9D\x80"
    "\xE8\x89\xB2\xE6\x8C\x89\xE5\x9D\x97\xE6\x9D\xA5\xE3\x80\x82\n"
    "\n"
    "## \xE6\xA0\x87\xE9\xA2\x98\xE5\xB1\x82\xE7\xBA\xA7\n"
    "\n"
    "\xE6\xAD\xA3\xE6\x96\x87\xE7\x94\xA8 Segoe UI 15\xEF\xBC\x8C\xE6\xA0\x87"
    "\xE9\xA2\x98\xE6\x9B\xB4\xE5\xA4\xA7\xE6\x9B\xB4\xE7\xB2\x97\xE3\x80\x82\n"
    "\n"
    "> \xE5\xBC\x95\xE7\x94\xA8\xE5\x9D\x97\xE5\xB7\xA6\xE4\xBE\xA7\xE6\x9C\x89"
    "\xE4\xB8\x80\xE6\x9D\xA1\xE7\xAB\x96\xE7\xBA\xBF\xE3\x80\x82\n"
    "\n"
    "- \xE5\x88\x97\xE8\xA1\xA8\xE9\xA1\xB9\xE4\xB8\x80\n"
    "- \xE5\x88\x97\xE8\xA1\xA8\xE9\xA1\xB9\xE4\xBA\x8C\n"
    "\n"
    "```c\n"
    "int x = 0;  /* \xE7\xAD\x89\xE5\xAE\xBD\xE5\xAD\x97\xE4\xBD\x93 + \xE5\xBA\x95"
    "\xE7\xBA\xB9 */\n"
    "```\n"
    "\n"
    "---\n";

/* ---------------------------------------------------------------- DPI */

typedef UINT(WINAPI *PfnGetDpiForWindow)(HWND);

static UINT app_query_dpi(HWND hwnd)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        FARPROC proc = GetProcAddress(user32, "GetDpiForWindow");
        if (proc) {
            PfnGetDpiForWindow fn;
            memcpy(&fn, &proc, sizeof(fn));
            UINT dpi = fn(hwnd);
            if (dpi) return dpi;
        }
    }
    return 96;
}

static void app_update_dpi(HWND hwnd)
{
    g.dpi = app_query_dpi(hwnd);
    g.scale = (float)g.dpi / 96.0f;
}

/* ---------------------------------------------------------------- devices */

static void app_make_palette(ID2D1RenderTarget *rt, xie_palette *pal)
{
    ZeroMemory(pal, sizeof(*pal));
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &k_text, NULL, &pal->text);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &k_muted, NULL, &pal->muted);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &k_sel, NULL, &pal->sel);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &k_accent, NULL, &pal->accent);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &k_code_bg, NULL, &pal->code_bg);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &k_rule, NULL, &pal->rule);
}

static void app_release_palette(xie_palette *pal)
{
    if (pal->text) ID2D1SolidColorBrush_Release(pal->text);
    if (pal->muted) ID2D1SolidColorBrush_Release(pal->muted);
    if (pal->sel) ID2D1SolidColorBrush_Release(pal->sel);
    if (pal->accent) ID2D1SolidColorBrush_Release(pal->accent);
    if (pal->code_bg) ID2D1SolidColorBrush_Release(pal->code_bg);
    if (pal->rule) ID2D1SolidColorBrush_Release(pal->rule);
    ZeroMemory(pal, sizeof(*pal));
}

static void app_release_rt(void)
{
    app_release_palette(&g.pal);
    if (g.rt) {
        ID2D1HwndRenderTarget_Release(g.rt);
        g.rt = NULL;
    }
}

static void app_release_all(void)
{
    app_release_rt();
    xie_pv_free(&g.pv);
    xie_ed_free(&g.ed);
    xie_doc_free(&g.doc);
    if (g.fmt_body) {
        IDWriteTextFormat_Release(g.fmt_body);
        g.fmt_body = NULL;
    }
    if (g.fmt_debug) {
        IDWriteTextFormat_Release(g.fmt_debug);
        g.fmt_debug = NULL;
    }
    if (g.fmt_tree) {
        IDWriteTextFormat_Release(g.fmt_tree);
        g.fmt_tree = NULL;
    }
    if (g.dw_factory) {
        IDWriteFactory_Release(g.dw_factory);
        g.dw_factory = NULL;
    }
    if (g.d2d_factory) {
        ID2D1Factory_Release(g.d2d_factory);
        g.d2d_factory = NULL;
    }
}

static HRESULT app_create_devices(void)
{
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory, NULL,
                                   (void **)&g.d2d_factory);
    if (FAILED(hr)) return hr;

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &XIE_IID_IDWriteFactory,
                             (IUnknown **)&g.dw_factory);
    if (FAILED(hr)) return hr;

    hr = IDWriteFactory_CreateTextFormat(g.dw_factory, L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         15.0f, L"zh-CN", &g.fmt_body);
    if (FAILED(hr)) return hr;

    IDWriteTextFormat_SetLineSpacing(g.fmt_body, DWRITE_LINE_SPACING_METHOD_UNIFORM, 24.0f, 18.0f);

    IDWriteFactory_CreateTextFormat(g.dw_factory, L"Consolas", NULL, DWRITE_FONT_WEIGHT_NORMAL,
                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f,
                                    L"en-US", &g.fmt_debug);

    /* Sidebar rows: one line each, clipped, so no wrapping is allowed. */
    hr = IDWriteFactory_CreateTextFormat(g.dw_factory, L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         13.0f, L"zh-CN", &g.fmt_tree);
    if (FAILED(hr)) return hr;
    IDWriteTextFormat_SetWordWrapping(g.fmt_tree, DWRITE_WORD_WRAPPING_NO_WRAP);
    IDWriteTextFormat_SetLineSpacing(g.fmt_tree, DWRITE_LINE_SPACING_METHOD_UNIFORM, 18.0f, 14.0f);
    return S_OK;
}

static HRESULT app_ensure_rt(void)
{
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    D2D1_SIZE_U pixel_size;
    pixel_size.width = (UINT32)(rc.right - rc.left);
    pixel_size.height = (UINT32)(rc.bottom - rc.top);
    if (pixel_size.width == 0 || pixel_size.height == 0) return E_FAIL;

    if (g.rt) {
        ID2D1HwndRenderTarget_Resize(g.rt, &pixel_size);
        return S_OK;
    }

    D2D1_RENDER_TARGET_PROPERTIES rtp;
    rtp.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    rtp.pixelFormat.format = DXGI_FORMAT_UNKNOWN;
    rtp.pixelFormat.alphaMode = D2D1_ALPHA_MODE_UNKNOWN;
    rtp.dpiX = (float)g.dpi;
    rtp.dpiY = (float)g.dpi;
    rtp.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    rtp.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;

    D2D1_HWND_RENDER_TARGET_PROPERTIES htp;
    htp.hwnd = g.hwnd;
    htp.pixelSize = pixel_size;
    htp.presentOptions = D2D1_PRESENT_OPTIONS_NONE;

    HRESULT hr = ID2D1Factory_CreateHwndRenderTarget(g.d2d_factory, &rtp, &htp, &g.rt);
    if (FAILED(hr)) return hr;

    app_make_palette((ID2D1RenderTarget *)g.rt, &g.pal);
    return S_OK;
}

/* Viewport in DIPs: Direct2D lays out in DIPs, the client rect is in pixels. */
static void app_layout_viewport(void)
{
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    float client_w = (float)(rc.right - rc.left) / g.scale;
    float client_h = (float)(rc.bottom - rc.top) / g.scale;
    float w = client_w - XIE_CONTENT_X - XIE_TEXT_X;
    float h = client_h - XIE_TEXT_Y * 2.0f;
    if (w < 80.0f) w = 80.0f;
    if (h < 40.0f) h = 40.0f;

    if (g.ed.layout_width != w) {
        g.ed.layout_width = w;
    }
    xie_ed_viewport(&g.ed, w, h);
    xie_pv_viewport(&g.pv, w, h);

    if (g.tree) {
        float sidebar_h = client_h - XIE_PANEL_H;
        if (sidebar_h < 80.0f) sidebar_h = 80.0f;
        xie_tree_viewport(g.tree, XIE_SIDEBAR_W, sidebar_h);
    }
    xie_panels_viewport(g.panels, XIE_SIDEBAR_W, XIE_PANEL_H);
}

/* ------------------------------------------------------------- sidebar */

static void app_fill_rect(ID2D1RenderTarget *rt, float left, float top, float right, float bottom,
                          ID2D1Brush *brush)
{
    if (!brush || right <= left || bottom <= top) return;
    D2D1_RECT_F r;
    r.left = left;
    r.top = top;
    r.right = right;
    r.bottom = bottom;
    ID2D1RenderTarget_FillRectangle(rt, &r, brush);
}

/* One sidebar for the window and --shot: the two used to be a copied block and
 * drifted (the shot did not say "no root" at all). The bottom area belongs to
 * the backlink panel (src/ui/panels.c); window.c only places it. */
static void app_paint_sidebar(ID2D1RenderTarget *rt, const xie_palette *pal, xie_tree *tree,
                              xie_panels *panels, float client_h)
{
    app_fill_rect(rt, 0.0f, 0.0f, XIE_SIDEBAR_W, client_h, (ID2D1Brush *)pal->code_bg);
    if (tree) {
        xie_tree_paint(tree, rt, pal, g.fmt_tree, 0.0f, 0.0f, XIE_SIDEBAR_W,
                       client_h - XIE_PANEL_H);
    }
    xie_panels_paint(panels, rt, pal, g.fmt_tree, 0.0f, client_h - XIE_PANEL_H, XIE_SIDEBAR_W,
                     XIE_PANEL_H);
    app_fill_rect(rt, XIE_SIDEBAR_W, 0.0f, XIE_SIDEBAR_W + 1.0f, client_h, (ID2D1Brush *)pal->rule);
}

static void app_update_tree_current(void)
{
    if (g.tree) xie_tree_set_current(g.tree, g.doc.path);
    /* The backlink panel shows the same document; one call site so the two
     * cannot disagree about which file is open. */
    if (g.panels) xie_panels_set_current(g.panels, g.doc.path);
}

/* The collapse set is state the user made; persist it whenever a directory is
 * opened or closed. M5's settings work will extend this file, not replace it. */
static void app_save_tree_state(void)
{
    if (!g.tree) return;
    xie_settings_clear_collapsed(&g.settings);
    size_t n = xie_tree_collapsed_count(g.tree);
    for (size_t i = 0; i < n; i++) {
        const wchar_t *rel = xie_tree_collapsed_at(g.tree, i);
        if (rel) xie_settings_add_collapsed(&g.settings, rel);
    }
    app_save_settings();
}

/* Point the preview at what the source view is looking at. Used on first
 * toggle and after opening a file while the preview is visible. */
static void app_sync_preview_to_editor(void)
{
    size_t block_index = 0;
    float frac = 0.0f;
    xie_ed_view_anchor(&g.ed, &block_index, &frac);
    xie_pv_set_view_anchor(&g.pv, block_index, frac);
}

/* Ctrl+E: source <-> preview. The block anchor is the transfer currency, so
 * both views stay on the same source range (ADR-0012). */
static void app_toggle_preview(void)
{
    if (!g.preview_on) {
        size_t block_index = 0;
        float frac = 0.0f;
        xie_ed_view_anchor(&g.ed, &block_index, &frac);
        g.preview_on = 1;
        xie_pv_viewport(&g.pv, g.ed.view_w, g.ed.view_h);
        xie_pv_set_view_anchor(&g.pv, block_index, frac);
    } else {
        size_t block_index = 0;
        float frac = 0.0f;
        xie_pv_view_anchor(&g.pv, &block_index, &frac);
        g.preview_on = 0;
        xie_ed_set_view_anchor(&g.ed, block_index, frac);
    }
}

static void app_paint_debug(ID2D1RenderTarget *rt);

static void app_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);

    if (SUCCEEDED(app_ensure_rt()) && g.rt) {
        ID2D1RenderTarget *rt = (ID2D1RenderTarget *)g.rt;
        ID2D1HwndRenderTarget_BeginDraw(g.rt);

        ID2D1RenderTarget_Clear(rt, &k_bg);

        RECT rc;
        GetClientRect(hwnd, &rc);
        float client_h = (float)(rc.bottom - rc.top) / g.scale;

        app_paint_sidebar(rt, &g.pal, g.tree, g.panels, client_h);

        if (g.preview_on)
            xie_pv_paint(&g.pv, rt, &g.pal, XIE_CONTENT_X, XIE_TEXT_Y);
        else
            xie_ed_paint(&g.ed, rt, &g.pal, XIE_CONTENT_X, XIE_TEXT_Y);

        /* The Ctrl+P quick jump floats over the content area. */
        if (g.panels && xie_panels_quick_active(g.panels)) {
            xie_panels_quick_paint(g.panels, rt, &g.pal, g.fmt_tree, g.dw_factory, XIE_CONTENT_X,
                                   XIE_TEXT_Y, g.ed.view_w, g.ed.view_h);
        }

        if (g_debug) app_paint_debug(rt);

        HRESULT hr = ID2D1RenderTarget_EndDraw(rt, NULL, NULL);
        if (hr == (HRESULT)D2DERR_RECREATE_TARGET) {
            app_release_rt();
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    EndPaint(hwnd, &ps);
}

/* ---------------------------------------------------------------- file commands */

/* Point the window title at the document's current state. Cheap enough to call
 * after every edit; SetWindowText only costs a repaint when it differs. */
static void app_refresh_title(void)
{
    WCHAR title[512];
    xie_doc_title(&g.doc, title, 512);
    SetWindowTextW(g.hwnd, title);
}

/* Keep the dirty mark in step with the editor. Dirty is not "an edit
 * happened": it is "the history is away from its save point", so undoing back
 * to the save point clears the mark even though nothing was written. */
static void app_sync_dirty(void)
{
    int dirty = !xie_ed_clean(&g.ed);
    if (dirty == xie_doc_dirty(&g.doc)) return;
    xie_doc_set_dirty(&g.doc, dirty);
    app_refresh_title();
}

/* Install text read from disk into the editor and document. */
static void app_load_image(const WCHAR *path, const xie_file_image *img,
                           const xie_disk_state *state)
{
    xie_ed_set_text(&g.ed, img->text ? img->text : "", img->len);

    const WCHAR *name = xie_sys_base_name(path);
    xie_doc_opened(&g.doc, name, path, img->text ? img->text : "", img->len, img->eol, *state);
    app_refresh_title();
    app_update_tree_current();
}

static void app_error(LPCWSTR what, DWORD err)
{
    WCHAR msg[512];
    LPWSTR sys = NULL;
    if (err && FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                  FORMAT_MESSAGE_IGNORE_INSERTS,
                              NULL, err, 0, (LPWSTR)&sys, 0, NULL)) {
        _snwprintf(msg, 512, L"%ls\n\n%ls", what, sys);
        msg[511] = 0;
        LocalFree(sys);
    } else {
        _snwprintf(msg, 512, L"%ls", what);
        msg[511] = 0;
    }
    MessageBoxW(g.hwnd, msg, L"xie", MB_ICONERROR);
}

/* Persist the root/collapse state and say so when the file cannot be
 * written. A silently lost setting would make "collapse survives restart"
 * look like a bug in the tree; one dialog is enough per session. */
static int app_save_settings(void)
{
    if (!g.settings_path[0]) {
        if (!g.settings_error_shown) {
            g.settings_error_shown = 1;
            app_error(L"\u65E0\u6CD5\u786E\u5B9A\u8BBE\u7F6E\u8DEF\u5F84", 0);
        }
        return -1;
    }
    if (xie_settings_save(&g.settings, g.settings_path) == 0) {
        g.settings_error_shown = 0;
        return 0;
    }
    if (!g.settings_error_shown) {
        g.settings_error_shown = 1;
        app_error(L"\u65E0\u6CD5\u4FDD\u5B58\u8BBE\u7F6E", GetLastError());
    }
    return -1;
}

/* Copy `path` into `out` for a menu label, escaping '&' (a mnemonic marker)
 * and collapsing an over-long path from the left. Returns 0 on success. */
static int app_menu_path_label(const wchar_t *path, wchar_t *out, size_t cap)
{
    if (!path || !out || cap == 0) return -1;
    size_t n = wcslen(path);
    const wchar_t *src = path;
    if (n > 60) src = path + (n - 60); /* the file name is the interesting end */

    size_t used = 0;
    if (src != path && used + 3 < cap) {
        out[used++] = L'\u2026'; /* … */
    }
    for (; *src && used + 2 < cap; src++) {
        if (*src == L'&' && used + 3 < cap) out[used++] = L'&';
        out[used++] = *src;
    }
    out[used] = 0;
    return 0;
}

/* Build the File menu, including the recent-file submenu. Returns NULL when the
 * menus cannot be allocated; the window then runs without a menu bar. */
static HMENU app_menu_build(void)
{
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    if (!bar || !file) {
        if (bar) DestroyMenu(bar);
        if (file) DestroyMenu(file);
        return NULL;
    }

    AppendMenuW(file, MF_STRING, XIE_CMD_OPEN, L"\u6253\u5F00(&O)...\tCtrl+O");
    HMENU recent = CreatePopupMenu();
    if (recent) {
        if (g.settings.nrecent == 0) {
            AppendMenuW(recent, MF_STRING | MF_GRAYED, 0, L"\uFF08\u7A7A\uFF09"); /* （空） */
        } else {
            wchar_t label[200];
            for (size_t i = 0; i < g.settings.nrecent; i++) {
                if (app_menu_path_label(g.settings.recent[i], label, 200) == 0) {
                    AppendMenuW(recent, MF_STRING, XIE_CMD_RECENT_BASE + i, label);
                }
            }
            AppendMenuW(recent, MF_SEPARATOR, 0, NULL);
            AppendMenuW(recent, MF_STRING, XIE_CMD_RECENT_CLEAR,
                        L"\u6E05\u9664\u6700\u8FD1\u6587\u4EF6(&C)"); /* 清除最近文件 */
        }
        AppendMenuW(file, MF_POPUP, (UINT_PTR)recent,
                    L"\u6700\u8FD1\u6587\u4EF6(&R)"); /* 最近文件 */
    }
    AppendMenuW(file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(file, MF_STRING, XIE_CMD_SAVE, L"\u4FDD\u5B58(&S)\tCtrl+S"); /* 保存 */
    AppendMenuW(file, MF_STRING, XIE_CMD_SAVE_AS,
                L"\u53E6\u5B58\u4E3A(&A)...\tCtrl+Shift+S"); /* 另存为 */
    AppendMenuW(file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(file, MF_STRING, XIE_CMD_EXIT, L"\u9000\u51FA(&X)"); /* 退出 */
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"\u6587\u4EF6(&F)"); /* 文件 */

    return bar;
}

/* Replace the window's menu with one built from the current settings. Called at
 * startup and whenever the recent list changes. */
static void app_menu_refresh(HWND hwnd)
{
    if (!hwnd) return;
    HMENU menu = app_menu_build();
    if (!menu) return;
    HMENU old = g.menu;
    SetMenu(hwnd, menu);
    g.menu = menu;
    if (old) DestroyMenu(old);
    DrawMenuBar(hwnd);
}

/* Remember a file the user opened. The most recent ten are kept in the INI; a
 * failed save must not turn into a second error dialog, so it is best-effort
 * here (`app_save_settings` reports once per session). */
static void app_record_recent(const WCHAR *path)
{
    if (!path || !*path) return;
    if (xie_settings_add_recent(&g.settings, path) != 0) return;
    if (!g.headless) app_save_settings();
    app_menu_refresh(g.hwnd);
}

/* Save the window's restore rect and maximized flag into the settings struct.
 * GetWindowPlacement gives the normal rect even while the window is maximized
 * or minimized, which is what "restore to where it was" needs. The mapping is
 * split out so --smoke can hold both branches: a hidden window cannot be
 * maximized without being shown. */
static void app_geometry_from_placement(const WINDOWPLACEMENT *wp, RECT *normal, int *maximized)
{
    *normal = wp->rcNormalPosition;
    *maximized = wp->showCmd == SW_SHOWMAXIMIZED;
}

static void app_save_geometry(HWND hwnd)
{
    WINDOWPLACEMENT wp;
    ZeroMemory(&wp, sizeof(wp));
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(hwnd, &wp)) return;

    RECT normal;
    int maximized = 0;
    app_geometry_from_placement(&wp, &normal, &maximized);
    xie_settings_set_window(&g.settings, normal.left, normal.top, normal.right - normal.left,
                            normal.bottom - normal.top, maximized);
}

/* Bring a saved rect back onto a monitor. A profile copied from another machine
 * (or a removed second screen) can point at coordinates that no longer exist;
 * clamping to the nearest work area keeps the window reachable instead of
 * opening it off-screen. */
static void app_clamp_window_rect(RECT *rc)
{
    int w = rc->right - rc->left;
    int h = rc->bottom - rc->top;
    if (w < 480) w = 480;
    if (h < 320) h = 320;

    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromRect(rc, MONITOR_DEFAULTTONEAREST);
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
        rc->left = 40;
        rc->top = 40;
        rc->right = rc->left + w;
        rc->bottom = rc->top + h;
        return;
    }

    const RECT *work = &mi.rcWork;
    int work_w = work->right - work->left;
    int work_h = work->bottom - work->top;
    if (w > work_w) w = work_w;
    if (h > work_h) h = work_h;

    int left = rc->left;
    int top = rc->top;
    if (left + w > work->right) left = work->right - w;
    if (left < work->left) left = work->left;
    if (top + h > work->bottom) top = work->bottom - h;
    if (top < work->top) top = work->top;

    rc->left = left;
    rc->top = top;
    rc->right = left + w;
    rc->bottom = top + h;
}

/* Apply the saved rect. The maximized state is applied after ShowWindow (see
 * xie_window_run): showing the window is the caller's decision, not this
 * function's. */
static void app_restore_geometry(HWND hwnd)
{
    if (g.settings.win_width <= 0 || g.settings.win_height <= 0) return;

    RECT rc;
    rc.left = g.settings.win_left;
    rc.top = g.settings.win_top;
    rc.right = rc.left + g.settings.win_width;
    rc.bottom = rc.top + g.settings.win_height;
    app_clamp_window_rect(&rc);

    SetWindowPos(hwnd, NULL, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Re-apply the persisted collapse set. Called after a root reload so choosing
 * the same root again (or returning to a drive) does not silently expand
 * everything. */
static void app_apply_collapsed_from_settings(void)
{
    if (!g.tree) return;
    for (size_t i = 0; i < g.settings.ncollapsed; i++) {
        xie_tree_set_collapsed(g.tree, g.settings.collapsed[i], 1);
    }
}

static void app_choose_vault(void)
{
    WCHAR path[XIE_PATH_MAX];
    if (!xie_sys_pick_folder(g.hwnd, path, XIE_PATH_MAX)) return;

    int same = g.settings.root && _wcsicmp(g.settings.root, path) == 0;
    if (!g.tree || xie_tree_set_root(g.tree, path) != 0) {
        app_error(L"\u65E0\u6CD5\u6253\u5F00\u7B14\u8BB0\u6839",
                  GetLastError()); /* 无法打开笔记根 */
        if (g.tree && g.settings.root) xie_tree_set_root(g.tree, g.settings.root);
        return;
    }

    /* The index root follows the tree root: one vault, one key space. */
    xie_panels_set_root(g.panels, path);

    if (same) {
        app_apply_collapsed_from_settings();
    } else {
        xie_settings_clear_collapsed(&g.settings);
        xie_settings_set_root(&g.settings, path);
        app_save_settings();
    }

    app_update_tree_current();
    app_layout_viewport();
    InvalidateRect(g.hwnd, NULL, FALSE);
}

/* First-launch path: load %APPDATA%\xie\settings.ini, point the tree at the
 * saved root, and ask for a root when there is none (or it vanished). */
static void app_start_vault(void)
{
    xie_settings_init(&g.settings);
    if (xie_settings_default_path(g.settings_path, XIE_PATH_MAX) != 0) {
        g.settings_path[0] = 0;
    } else {
        xie_settings_load(&g.settings, g.settings_path);
    }

    g.tree = xie_tree_create(g.hwnd);
    g.panels = xie_panels_create(g.hwnd);
    if (!g.tree) return;

    if (g.settings.root && g.settings.root[0]) {
        int ok = xie_tree_set_root(g.tree, g.settings.root) == 0;
        /* The panel reports a missing root itself ("笔记根不可用"), so it is
         * told the same path whether or not the tree could open it. */
        xie_panels_set_root(g.panels, g.settings.root);
        app_apply_collapsed_from_settings();
        if (!ok) PostMessageW(g.hwnd, XIE_WM_CHOOSE_VAULT, 0, 0);
    } else {
        PostMessageW(g.hwnd, XIE_WM_CHOOSE_VAULT, 0, 0);
    }
}

/* Read a file and decode it into something the editor can hold, together with
 * the disk state observed at read time. Used by open, reload and the bench so
 * the three cannot disagree about what "the bytes on disk" means.
 * Returns 0 on success; the caller frees *img. `what` is the message shown on
 * failure (the Win32 error is appended). */
static int app_read_image(const WCHAR *path, xie_file_image *img, xie_disk_state *state,
                          LPCWSTR what)
{
    char *bytes = NULL;
    size_t n = 0;
    DWORD err = 0;
    if (xie_sys_read(path, &bytes, &n, &err) != 0) {
        app_error(what, err);
        return -1;
    }

    xie_file_image_init(img);
    if (xie_file_decode(bytes, n, img) != 0) {
        free(bytes);
        app_error(L"\u5185\u5B58\u4E0D\u8DB3", ERROR_NOT_ENOUGH_MEMORY);
        return -1;
    }

    state->exists = 1;
    state->len = n;
    state->fingerprint = xie_doc_fingerprint(bytes, n);
    free(bytes);
    return 0;
}

/* Read a file into the editor. Returns 0 on success; on failure the current
 * document is untouched and the user has seen a message. */
static int app_open_path(const WCHAR *path)
{
    LARGE_INTEGER freq, t0;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    xie_file_image img;
    xie_disk_state state;
    if (app_read_image(path, &img, &state, L"\u6253\u5F00\u6587\u4EF6\u5931\u8D25") != 0) {
        return -1;
    }

    app_load_image(path, &img, &state);
    xie_file_image_free(&img);

    /* A successfully opened file is what "recent" means; a failed open must
     * not leave an entry that cannot be opened. */
    app_record_recent(path);

    /* The first frame is the WM_PAINT that follows; record what happened up to
     * here so the F12 overlay can show it against the 100 ms budget. */
    LARGE_INTEGER t1;
    QueryPerformanceCounter(&t1);
    g.open_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    return 0;
}

static void app_cmd_open(void)
{
    WCHAR path[XIE_PATH_MAX];
    if (!xie_sys_open_dialog(g.hwnd, path, XIE_PATH_MAX)) return;
    app_open_path(path);
}

/* A backlink panel row was clicked: open its file (or stay in this one) and put
 * the caret on the link or the referencing line. Re-opening the document that
 * is already open would reload it from disk and throw away unsaved edits, so
 * that case only moves the caret. */
static void app_panel_open(const WCHAR *target, size_t offset)
{
    if (!target || !*target) return;

    if (g.doc.path && _wcsicmp(g.doc.path, target) == 0) {
        xie_ed_caret_to(&g.ed, offset);
        InvalidateRect(g.hwnd, NULL, FALSE);
        return;
    }
    if (app_open_path(target) != 0) return;
    xie_ed_caret_to(&g.ed, offset);
    if (g.preview_on) app_sync_preview_to_editor();
    InvalidateRect(g.hwnd, NULL, FALSE);
}

/* Ask what to do about an external change. Returns the user's choice;
 * closing the box counts as cancel. */
static xie_conflict_choice app_ask_conflict(void)
{
    WCHAR msg[512];
    _snwprintf(msg, 512,
               L"\u6587\u4EF6\u5DF2\u88AB\u5916\u90E8\u4FEE\u6539\uFF1A\n%ls\n\n"
               L"\u662F = \u8986\u76D6\uFF08\u5199\u5165\u7F16\u8F91\u5668\u5185\u5BB9\uFF09\n"
               L"\u5426 = \u91CD\u8F7D\uFF08\u4E22\u5F03\u7F16\u8F91\u5668\u5185\u5BB9\uFF09\n"
               L"\u53D6\u6D88 = \u4EC0\u4E48\u90FD\u4E0D\u505A",
               g.doc.path ? g.doc.path : L"");
    msg[511] = 0;

    int r = MessageBoxW(g.hwnd, msg, L"\u51B2\u7A81", /* conflict */
                        MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON3);
    if (r == IDYES) return XIE_CONFLICT_OVERWRITE;
    if (r == IDNO) return XIE_CONFLICT_RELOAD;
    return XIE_CONFLICT_CANCEL;
}

/* Reload from disk after the user chose "reload". Returns 0 on success. */
static int app_reload_from_disk(void)
{
    xie_file_image img;
    xie_disk_state state;
    if (app_read_image(g.doc.path, &img, &state, L"\u91CD\u8F7D\u5931\u8D25") != 0) {
        return -1;
    }

    xie_ed_set_text(&g.ed, img.text ? img.text : "", img.len);
    xie_doc_reloaded(&g.doc, img.text ? img.text : "", img.len, img.eol, state, NULL);
    xie_file_image_free(&img);
    app_refresh_title();
    return 0;
}

/* Record a successful write in the two places that must agree: the document's
 * disk baseline (fingerprint, clean) and the undo history's save point. One
 * call so Ctrl+S and save-as cannot update one and forget the other. */
static void app_note_written(xie_document *doc, xie_editor *ed, xie_disk_state state)
{
    xie_doc_saved(doc, state, 0);
    xie_ed_mark_saved(ed);
}

/* Write the editor's bytes in the document's EOL style, atomically. Returns 0
 * on success. */
static int app_write_path(const WCHAR *path)
{
    size_t n = 0;
    const char *text = xie_ed_text(&g.ed, &n);

    xie_buffer out;
    xie_buf_init(&out);
    if (xie_file_encode(&out, text, n, g.doc.eol) != 0) {
        xie_buf_free(&out);
        app_error(L"\u5185\u5B58\u4E0D\u8DB3", ERROR_NOT_ENOUGH_MEMORY);
        return -1;
    }

    DWORD err = 0;
    int rc = xie_sys_write_atomic(path, out.data ? out.data : "", out.len, &err);

    if (rc == 0) {
        xie_disk_state state;
        state.exists = 1;
        state.len = out.len;
        state.fingerprint = xie_doc_fingerprint(out.data ? out.data : "", out.len);
        app_note_written(&g.doc, &g.ed, state);
        app_refresh_title();

        /* The index is a view of what was saved: hand it the decoded text so
         * the panel shows this save without waiting for a disk read. */
        size_t text_len = 0;
        const char *saved = xie_ed_text(&g.ed, &text_len);
        xie_panels_note_saved(g.panels, path, saved, text_len);

        app_update_tree_current();
        /* ADR-0004: the tree refreshes immediately after our own save; the
         * watcher would notice it too, but a save should not wait 300 ms. */
        xie_tree_request_refresh(g.tree);
    } else {
        app_error(L"\u4FDD\u5B58\u5931\u8D25", err); /* save failed */
    }

    xie_buf_free(&out);
    return rc;
}

static int app_cmd_save_as(void);

/* Ctrl+S: save, first asking about an external change if there was one. */
static int app_cmd_save(void)
{
    if (!g.doc.path) return app_cmd_save_as();

    /* Check the disk before writing: this is the only moment an external change
     * can be noticed (no watcher before M4, ADR-0008). A file that vanished
     * counts as changed, so it goes down the same path. */
    xie_disk_state now;
    xie_sys_observe(g.doc.path, &now);

    if (xie_doc_save_decision(&g.doc, now, XIE_CONFLICT_CANCEL) == XIE_SAVE_CONFLICT) {
        switch (app_ask_conflict()) {
        case XIE_CONFLICT_RELOAD:
            return app_reload_from_disk();
        case XIE_CONFLICT_OVERWRITE:
            break; /* fall through to the write */
        case XIE_CONFLICT_CANCEL:
        default:
            return -1;
        }
    }

    return app_write_path(g.doc.path);
}

static int app_cmd_save_as(void)
{
    WCHAR path[XIE_PATH_MAX];
    if (g.doc.path) {
        wcsncpy(path, g.doc.path, XIE_PATH_MAX - 1);
        path[XIE_PATH_MAX - 1] = 0;
    } else {
        path[0] = 0;
    }

    if (!xie_sys_save_dialog(g.hwnd, path, XIE_PATH_MAX)) return -1;

    /* Save-as writes the current text to the chosen path, then adopts it as the
     * document's file. The disk state recorded is "missing" so the write below
     * is a plain create, never a conflict against a file we have not seen. */
    size_t n = 0;
    const char *text = xie_ed_text(&g.ed, &n);
    xie_doc_opened(&g.doc, xie_sys_base_name(path), path, text, n, g.doc.eol,
                   (xie_disk_state){0, 0, 0});
    return app_write_path(g.doc.path);
}

/* ---------------------------------------------------------------- sidebar commands */

/* A click in the sidebar. Returns 1 when the click was the sidebar's, 0 when
 * the editor should handle it. */
static int app_tree_click(float x, float y)
{
    if (!g.tree) return 0;
    if (!xie_tree_has_root(g.tree) || xie_tree_root_error(g.tree)) {
        app_choose_vault();
        return 1;
    }

    wchar_t rel[XIE_PATH_MAX];
    wchar_t abs[XIE_PATH_MAX];
    xie_tree_hit_kind hit = xie_tree_hit(g.tree, x, y, rel, XIE_PATH_MAX, abs, XIE_PATH_MAX);
    if (hit == XIE_TREE_HIT_DIR) {
        xie_tree_toggle(g.tree, rel);
        app_save_tree_state();
        app_layout_viewport();
        return 1;
    }
    if (hit == XIE_TREE_HIT_FILE) {
        app_open_path(abs);
        if (g.preview_on) app_sync_preview_to_editor();
        return 1;
    }
    return 1; /* the header and empty space swallow the click */
}

/* The only context item ADR-0004 allows. For a file it selects the file in
 * Explorer; for a directory it opens that directory. */
static void app_tree_menu(int screen_x, int screen_y)
{
    if (!g.tree || !xie_tree_has_root(g.tree) || xie_tree_root_error(g.tree)) return;

    POINT pt;
    pt.x = screen_x;
    pt.y = screen_y;
    ScreenToClient(g.hwnd, &pt);
    float x = (float)pt.x / g.scale;
    float y = (float)pt.y / g.scale;
    if (!app_sidebar_at(x)) return;

    wchar_t rel[XIE_PATH_MAX];
    wchar_t abs[XIE_PATH_MAX];
    xie_tree_hit_kind hit = xie_tree_hit(g.tree, x, y, rel, XIE_PATH_MAX, abs, XIE_PATH_MAX);
    if (hit == XIE_TREE_HIT_NONE) return;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, L"\u5728\u8D44\u6E90\u7BA1\u7406\u5668\u4E2D\u6253\u5F00");
    SetForegroundWindow(g.hwnd);
    int cmd =
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_x, screen_y, 0, g.hwnd, NULL);
    DestroyMenu(menu);
    if (cmd == 1) xie_sys_show_in_explorer(abs, hit == XIE_TREE_HIT_DIR);
}

/* ---------------------------------------------------------------- IME */

/* Client point of the caret's top-left, in pixels. */
static POINT app_caret_client_pixel(void)
{
    float cx, cy, ch;
    xie_ed_caret_metrics(&g.ed, &cx, &cy, &ch);

    POINT pt;
    pt.x = (LONG)((XIE_CONTENT_X + cx) * g.scale);
    pt.y = (LONG)((XIE_TEXT_Y + cy - g.ed.scroll) * g.scale);
    return pt;
}

/* Windows returns UTF-16; the editor stores UTF-8. */
static void ime_read(HWND hwnd, LPARAM flags)
{
    HIMC himc = ImmGetContext(hwnd);
    if (!himc) return;

    WCHAR buf[XIE_COMP_MAX];

    if ((flags & GCS_RESULTSTR) != 0) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, buf,
                                              (DWORD)(sizeof(buf) - sizeof(WCHAR)));
        if (bytes > 0) {
            UINT32 n = (UINT32)(bytes / (LONG)sizeof(WCHAR));
            buf[n] = 0;
            xie_ed_ime_result(&g.ed, buf, n);
        }
    }

    if ((flags & GCS_COMPSTR) != 0) {
        LONG bytes =
            ImmGetCompositionStringW(himc, GCS_COMPSTR, buf, (DWORD)(sizeof(buf) - sizeof(WCHAR)));
        if (bytes >= 0) {
            UINT32 n = (UINT32)(bytes / (LONG)sizeof(WCHAR));
            buf[n] = 0;
            xie_ed_ime_compose(&g.ed, buf, n);
        }
    }

    ImmReleaseContext(hwnd, himc);
}

/* The same two strings, delivered to the quick jump's query instead of the
 * document (Ctrl+P has to find notes by their Chinese names). */
static void ime_read_quick(HWND hwnd, LPARAM flags)
{
    HIMC himc = ImmGetContext(hwnd);
    if (!himc) return;

    WCHAR buf[XIE_COMP_MAX];

    if ((flags & GCS_RESULTSTR) != 0) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, buf,
                                              (DWORD)(sizeof(buf) - sizeof(WCHAR)));
        if (bytes > 0) {
            UINT32 n = (UINT32)(bytes / (LONG)sizeof(WCHAR));
            buf[n] = 0;
            xie_panels_quick_ime_result(g.panels, buf, n);
        }
    }

    if ((flags & GCS_COMPSTR) != 0) {
        LONG bytes =
            ImmGetCompositionStringW(himc, GCS_COMPSTR, buf, (DWORD)(sizeof(buf) - sizeof(WCHAR)));
        if (bytes >= 0) {
            UINT32 n = (UINT32)(bytes / (LONG)sizeof(WCHAR));
            buf[n] = 0;
            xie_panels_quick_ime_compose(g.panels, buf, n);
        }
    }

    ImmReleaseContext(hwnd, himc);
}

/* Anchor both the (hidden) composition window and the candidate window at the
 * caret. Microsoft Pinyin ignores the candidate form when the composition
 * window has never been placed, which leaves the candidate strip floating.
 * Guarded: ImmSetCompositionWindow echoes back IMN_SETCOMPOSITIONWINDOW, so
 * without the flag this recurses until the stack dies. */
static int g_in_ime_sync;

/* Screen rect of the caret (plus calibration offsets), in pixels. While the
 * quick jump is open it owns the composition, so the candidate window follows
 * its query caret instead of the document's. */
static void ime_anchor(HWND hwnd, POINT *origin, RECT *rect)
{
    float cx, cy, ch;
    if (g.panels && xie_panels_quick_active(g.panels)) {
        xie_panels_quick_caret(g.panels, &cx, &cy, &ch);
    } else {
        xie_ed_caret_metrics(&g.ed, &cx, &cy, &ch);
        cy -= g.ed.scroll;
    }

    origin->x = (LONG)((XIE_CONTENT_X + cx) * g.scale) + (LONG)(g_cand_dx * g.scale);
    origin->y = (LONG)((XIE_TEXT_Y + cy) * g.scale) + (LONG)(g_cand_dy * g.scale);
    ClientToScreen(hwnd, origin);

    rect->left = origin->x;
    rect->top = origin->y;
    rect->right = origin->x + (LONG)(2.0f * g.scale);
    rect->bottom = origin->y + (LONG)((ch > 0.0f ? ch : 24.0f) * g.scale);
}

static void ime_sync(HWND hwnd)
{
    if (g_in_ime_sync) return;
    g_in_ime_sync = 1;

    HIMC himc = ImmGetContext(hwnd);
    if (!himc) {
        g_in_ime_sync = 0;
        return;
    }

    POINT origin;
    RECT rect;
    ime_anchor(hwnd, &origin, &rect);

    /* CFS_RECT (not CFS_POINT): the TSF bridge behind Microsoft Pinyin reads
     * the composition window as a rectangle, so a point leaves it with an
     * unknown height and the candidate strip lands a line too low. */
    COMPOSITIONFORM comp;
    ZeroMemory(&comp, sizeof(comp));
    comp.dwStyle = CFS_RECT;
    comp.ptCurrentPos = origin;
    comp.rcArea = rect;
    ImmSetCompositionWindow(himc, &comp);

    CANDIDATEFORM cand;
    ZeroMemory(&cand, sizeof(cand));
    cand.dwIndex = 0;
    cand.dwStyle = CFS_CANDIDATEPOS;
    cand.ptCurrentPos = origin;
    cand.rcArea = rect;
    ImmSetCandidateWindow(himc, &cand);

    ImmReleaseContext(hwnd, himc);
    g_ime_syncs++;
    g_in_ime_sync = 0;
}

/* F12 overlay: what we hand the IME, versus where the caret really is. */
static void app_paint_debug(ID2D1RenderTarget *rt)
{
    if (!g.fmt_debug || !g.dw_factory) return;

    POINT c = app_caret_client_pixel();
    POINT s = c;
    ClientToScreen(g.hwnd, &s);

    wchar_t buf[640];
    size_t undoable = 0, redoable = 0;
    xie_ed_undo_depth(&g.ed, &undoable, &redoable);
    swprintf(buf, 640,
             L"dpi=%u scale=%.2f  composing=%d comp_len=%u  ime_syncs=%d\n"
             L"caret px=(%ld,%ld)  screen=(%ld,%ld)  scroll=%.1f\n"
             L"layout_w=%.1f  cand_off=(%d,%d)  sel_rects=%d\n"
             L"open=%.1f ms  dirty=%d  undo=%zu redo=%zu  eol=%ls  file=%ls\n"
             L"[Ctrl/Shift+wheel while composing]",
             g.dpi, g.scale, xie_ed_composing(&g.ed), g.ed.comp_len, g_ime_syncs, (long)c.x,
             (long)c.y, (long)s.x, (long)s.y, g.ed.scroll, g.ed.layout_width, g_cand_dx, g_cand_dy,
             xie_ed_last_sel_rects(), g.open_ms, xie_doc_dirty(&g.doc), undoable, redoable,
             g.doc.eol == XIE_EOL_CRLF ? L"crlf" : L"lf", g.doc.name ? g.doc.name : L"(none)");

    IDWriteTextLayout *lay = NULL;
    IDWriteFactory_CreateTextLayout(g.dw_factory, buf, (UINT32)wcslen(buf), g.fmt_debug, 880.0f,
                                    220.0f, &lay);
    if (!lay) return;

    D2D1_RECT_F box;
    box.left = 8.0f;
    box.top = 6.0f;
    box.right = 720.0f;
    box.bottom = 96.0f;
    ID2D1RenderTarget_FillRectangle(rt, &box, (ID2D1Brush *)g.pal.sel);

    D2D1_POINT_2F at;
    at.x = 14.0f;
    at.y = 10.0f;
    ID2D1RenderTarget_DrawTextLayout(rt, at, lay, (ID2D1Brush *)g.pal.text,
                                     D2D1_DRAW_TEXT_OPTIONS_NONE);
    IDWriteTextLayout_Release(lay);

    /* Red dot at the client pixel handed to the IME. Not in the preview: the
     * caret there is the source view's, and it is not on screen. */
    if (g.preview_on) return;
    D2D1_RECT_F dot;
    dot.left = (float)c.x / g.scale - 4.0f;
    dot.top = (float)c.y / g.scale - 4.0f;
    dot.right = (float)c.x / g.scale + 4.0f;
    dot.bottom = (float)c.y / g.scale + 4.0f;
    ID2D1RenderTarget_FillRectangle(rt, &dot, (ID2D1Brush *)g.pal.accent);
}

/* Microsoft Pinyin is a TSF IME: it ignores CANDIDATEFORM and instead asks the
 * hosting app where characters of the composition sit, through
 * IMR_QUERYCHARPOSITION. Answering it is what actually places the candidate. */
static BOOL ime_query_char_position(IMECHARPOSITION *info)
{
    float x, y, h;
    if (g.panels && xie_panels_quick_active(g.panels)) {
        xie_panels_quick_caret(g.panels, &x, &y, &h);
        /* The composition is one run after the query, so each character's
         * position is the measured width of the prefix (ADR-0005): the same
         * answer the editor gives, not a guessed advance. */
        const WCHAR *comp = NULL;
        UINT32 comp_len = 0;
        xie_panels_quick_composition(g.panels, &comp, &comp_len);
        if (comp && comp_len > 0 && g.dw_factory && g.fmt_tree) {
            IDWriteTextLayout *layout = NULL;
            if (SUCCEEDED(IDWriteFactory_CreateTextLayout(g.dw_factory, comp, comp_len, g.fmt_tree,
                                                          600.0f, 40.0f, &layout))) {
                UINT32 at = info->dwCharPos < comp_len ? info->dwCharPos : comp_len;
                DWRITE_HIT_TEST_METRICS metrics;
                float px = 0.0f, py = 0.0f;
                if (SUCCEEDED(IDWriteTextLayout_HitTestTextPosition(layout, FALSE, at, &px, &py,
                                                                    &metrics))) {
                    x += px;
                }
                IDWriteTextLayout_Release(layout);
            }
        }
    } else {
        xie_ed_composition_point(&g.ed, info->dwCharPos, &x, &y, &h);
        y -= g.ed.scroll;
    }

    POINT pt;
    pt.x = (LONG)((XIE_CONTENT_X + x) * g.scale) + (LONG)(g_cand_dx * g.scale);
    pt.y = (LONG)((XIE_TEXT_Y + y) * g.scale) + (LONG)(g_cand_dy * g.scale);
    ClientToScreen(g.hwnd, &pt);

    info->pt = pt;
    info->cLineHeight = (UINT)((h > 0.0f ? h : 24.0f) * g.scale);

    RECT rc;
    GetClientRect(g.hwnd, &rc);
    MapWindowPoints(g.hwnd, NULL, (POINT *)&rc, 2);
    info->rcDocument = rc;
    return TRUE;
}

/* Invalidate just the caret cell while blinking instead of the whole window. */
static void app_invalidate_caret(void)
{
    if (g.preview_on) return; /* no caret on screen */
    float x, y, h;
    xie_ed_caret_metrics(&g.ed, &x, &y, &h);
    RECT rc;
    rc.left = (LONG)((XIE_CONTENT_X + x) * g.scale) - 2;
    rc.top = (LONG)((XIE_TEXT_Y + y - g.ed.scroll) * g.scale) - 2;
    rc.right = rc.left + (LONG)(6.0f * g.scale) + 4;
    rc.bottom = rc.top + (LONG)(h * g.scale) + 4;
    InvalidateRect(g.hwnd, &rc, FALSE);
}

/* ---------------------------------------------------------------- messages */
static LRESULT CALLBACK app_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g.hwnd = hwnd;
        app_update_dpi(hwnd);
        if (FAILED(app_create_devices())) {
            MessageBoxW(hwnd, L"\u521d\u59cb\u5316 Direct2D/DirectWrite \u5931\u8d25", L"xie",
                        MB_ICONERROR);
            return -1;
        }
        xie_ed_init(&g.ed, g.dw_factory, g.fmt_body);
        xie_doc_init(&g.doc);
        xie_ed_set_text(&g.ed, kSample, sizeof(kSample) - 1);
        g.preview_on = 0;
        xie_pv_init(&g.pv, &g.ed, g.dw_factory);
        if (!g.headless) {
            app_start_vault();
            /* The settings file was just loaded: put the window back where it
             * was and give it the File menu (ticket #9). */
            app_restore_geometry(hwnd);
            app_menu_refresh(hwnd);
        }
        app_layout_viewport();
        app_refresh_title();
        SetTimer(hwnd, XIE_TIMER_CARET, 530, NULL);
        return 0;

    case XIE_WM_TREE_READY:
        if (g.tree && xie_tree_poll(g.tree)) {
            app_update_tree_current();
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case XIE_WM_PANELS_READY:
        /* The background index moved: rebuild the rows and repaint. Polling
         * also refreshes the quick jump's matches while it is open. */
        if (g.panels && xie_panels_poll(g.panels)) InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case XIE_WM_CHOOSE_VAULT:
        app_choose_vault();
        return 0;

    case WM_COMMAND: {
        UINT id = LOWORD(wp);
        if (id >= XIE_CMD_RECENT_BASE && id < XIE_CMD_RECENT_BASE + XIE_SETTINGS_RECENT_MAX) {
            size_t index = (size_t)(id - XIE_CMD_RECENT_BASE);
            if (index < g.settings.nrecent) {
                if (app_open_path(g.settings.recent[index]) == 0 && g.preview_on) {
                    app_sync_preview_to_editor();
                }
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        switch (id) {
        case XIE_CMD_OPEN:
            app_cmd_open();
            if (g.preview_on) app_sync_preview_to_editor();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case XIE_CMD_SAVE:
            app_cmd_save();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case XIE_CMD_SAVE_AS:
            app_cmd_save_as();
            if (g.preview_on) app_sync_preview_to_editor();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case XIE_CMD_RECENT_CLEAR:
            xie_settings_clear_recent(&g.settings);
            if (!g.headless) app_save_settings();
            app_menu_refresh(hwnd);
            return 0;
        case XIE_CMD_EXIT:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        default:
            return 0;
        }
    }

    case WM_SIZE:
        app_layout_viewport();
        if (g.rt) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            D2D1_SIZE_U size;
            size.width = (UINT32)(rc.right - rc.left);
            size.height = (UINT32)(rc.bottom - rc.top);
            if (size.width && size.height) ID2D1HwndRenderTarget_Resize(g.rt, &size);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_DPICHANGED: {
        RECT *rc = (RECT *)lp;
        SetWindowPos(hwnd, NULL, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        app_update_dpi(hwnd);
        if (g.rt) ID2D1HwndRenderTarget_SetDpi(g.rt, (float)g.dpi, (float)g.dpi);
        app_layout_viewport();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            int sidebar = app_sidebar_at((float)pt.x / g.scale);
            SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(sidebar ? XIE_IDC_ARROW : XIE_IDC_IBEAM)));
            return TRUE;
        }
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        app_paint(hwnd);
        return 0;

    case WM_TIMER:
        if (wp == XIE_TIMER_CARET) {
            xie_ed_blink(&g.ed);
            if (!g.preview_on) app_invalidate_caret();
        }
        return 0;

    case WM_SETFOCUS:
        g.ed.caret_on = 1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_KILLFOCUS:
        /* Losing focus ends the current action: coming back and typing must
         * not fold into the edit made before the switch. */
        xie_ed_break_undo(&g.ed);
        g.ed.caret_on = 0;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_KEYDOWN: {
        if (wp == VK_F12) {
            g_debug = !g_debug;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        /* The quick jump owns the keyboard while it is open: every key either
         * drives it or is swallowed, so nothing leaks into the editor behind
         * it. While the IME composes, only Esc is ours (closing it); the rest
         * belongs to the composition. */
        if (g.panels && xie_panels_quick_active(g.panels)) {
            xie_quick_result result = XIE_QUICK_NONE;
            if (!xie_panels_quick_composing(g.panels) || wp == VK_ESCAPE) {
                result = xie_panels_quick_key(g.panels, (UINT)wp);
            }
            if (result == XIE_QUICK_ACCEPT) {
                WCHAR target[XIE_PATH_MAX];
                if (xie_panels_quick_choice(g.panels, target, XIE_PATH_MAX)) {
                    xie_panels_quick_close(g.panels);
                    if (app_open_path(target) == 0 && g.preview_on) app_sync_preview_to_editor();
                }
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (xie_ed_composing(&g.ed)) {
            /* Alt+arrows calibrate the IME anchor while composing. */
            if (g_debug && (GetKeyState(VK_MENU) & 0x8000) != 0) {
                const int step = 4;
                switch (wp) {
                case VK_UP:
                    g_cand_dy -= step;
                    break;
                case VK_DOWN:
                    g_cand_dy += step;
                    break;
                case VK_LEFT:
                    g_cand_dx -= step;
                    break;
                case VK_RIGHT:
                    g_cand_dx += step;
                    break;
                case '0':
                    g_cand_dx = 0;
                    g_cand_dy = 0;
                    break;
                default:
                    return DefWindowProcW(hwnd, msg, wp, lp);
                }
                ime_sync(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;
        }
        int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        /* Ctrl+P: jump to a note by name. It needs a vault to search; with no
         * root the key does nothing (the panel already says why). */
        if (ctrl && wp == 'P') {
            if (xie_panels_quick_open(g.panels)) InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        /* Ctrl+E switches the middle area between source and preview. It is
         * ignored while an IME composition is active: the composition owns the
         * caret, and the preview is read-only. */
        if (ctrl && wp == 'E') {
            app_toggle_preview();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        /* File commands come before the editor's keys, and before the dirty
         * sync below, because they replace the document. */
        if (ctrl && wp == 'O') {
            app_cmd_open();
            if (g.preview_on) app_sync_preview_to_editor();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (ctrl && wp == 'S') {
            if (shift)
                app_cmd_save_as();
            else
                app_cmd_save();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        /* In preview the keyboard scrolls; editing keys do nothing (the
         * preview is read-only). */
        if (g.preview_on) {
            switch (wp) {
            case VK_UP:
            case VK_DOWN:
            case VK_PRIOR:
            case VK_NEXT:
            case VK_HOME:
            case VK_END:
                xie_pv_key(&g.pv, (UINT)wp, ctrl, shift);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            default:
                return 0;
            }
        }

        /* Undo / redo: Ctrl+Z, Ctrl+Shift+Z and Ctrl+Y — the three bindings
         * the ticket names. Nothing else is bound. */
        {
            int undo_key = ctrl && wp == 'Z' && !shift;
            int redo_key = ctrl && ((wp == 'Z' && shift) || (wp == 'Y' && !shift));
            if (undo_key || redo_key) {
                if (redo_key)
                    xie_ed_redo(&g.ed);
                else
                    xie_ed_undo(&g.ed);
                app_sync_dirty();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        }

        xie_ed_key(&g.ed, (UINT)wp, ctrl, shift);
        app_sync_dirty();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_CHAR:
        if (g.panels && xie_panels_quick_active(g.panels)) {
            xie_panels_quick_char(g.panels, (WCHAR)wp);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g.preview_on) return 0; /* read-only view */
        if (xie_ed_composing(&g.ed)) return 0;
        xie_ed_char(&g.ed, (WCHAR)wp);
        app_sync_dirty();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        float x = (float)GET_X_LPARAM(lp) / g.scale;
        float y = (float)GET_Y_LPARAM(lp) / g.scale;
        /* The quick jump is keyboard-driven; a click behind it must not move
         * the caret or open another note. */
        if (g.panels && xie_panels_quick_active(g.panels)) return 0;
        if (app_sidebar_at(x)) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            float panel_top = (float)(rc.bottom - rc.top) / g.scale - XIE_PANEL_H;
            if (y >= panel_top) {
                WCHAR target[XIE_PATH_MAX];
                size_t offset = 0;
                if (g.panels &&
                    xie_panels_click(g.panels, x, y - panel_top, target, XIE_PATH_MAX, &offset)) {
                    app_panel_open(target, offset);
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (app_tree_click(x, y)) {
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        }
        if (g.preview_on) return 0; /* preview clicks do not move the caret */
        SetCapture(hwnd);
        g.dragging = 1;
        int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        xie_ed_click(&g.ed, x, y, XIE_CONTENT_X, XIE_TEXT_Y, shift);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g.dragging) {
            xie_ed_click(&g.ed, (float)GET_X_LPARAM(lp) / g.scale,
                         (float)GET_Y_LPARAM(lp) / g.scale, XIE_CONTENT_X, XIE_TEXT_Y, 1);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (g.dragging) {
            g.dragging = 0;
            ReleaseCapture();
        }
        return 0;

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        /* Same rule as the click: the quick jump owns the input while open. */
        if (g.panels && xie_panels_quick_active(g.panels)) return 0;
        POINT cursor;
        cursor.x = GET_X_LPARAM(lp);
        cursor.y = GET_Y_LPARAM(lp);
        ScreenToClient(hwnd, &cursor);
        /* The sidebar only owns the wheel when it has something to scroll; a
         * headless frame has neither tree nor panel, so the content scrolls. */
        if ((g.tree || g.panels) && app_sidebar_at((float)cursor.x / g.scale)) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            float panel_top = (float)(rc.bottom - rc.top) / g.scale - XIE_PANEL_H;
            if (g.panels && (float)cursor.y / g.scale >= panel_top) {
                if (xie_panels_wheel(g.panels, (float)delta / 120.0f)) {
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (g.tree && xie_tree_wheel(g.tree, (float)delta / 120.0f)) {
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        if (g.preview_on) {
            xie_pv_wheel(&g.pv, (float)delta / 120.0f);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        /* IME swallows Alt+arrows, so calibration rides the wheel instead:
         * Ctrl+wheel nudges vertically, Shift+wheel horizontally. */
        if (g_debug && xie_ed_composing(&g.ed) && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            g_cand_dy -= (delta / 120) * 4;
            ime_sync(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_debug && xie_ed_composing(&g.ed) && (GetKeyState(VK_SHIFT) & 0x8000) != 0) {
            g_cand_dx -= (delta / 120) * 4;
            ime_sync(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        xie_ed_wheel(&g.ed, (float)delta / 120.0f);
        if (xie_ed_composing(&g.ed)) ime_sync(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_IME_SETCONTEXT:
        /* We draw the composition string ourselves. */
        lp &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW;
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_IME_STARTCOMPOSITION:
        /* The quick jump can be open over the preview, and it owns the
         * composition then: Ctrl+P must find Chinese names in either view. */
        if (g.panels && xie_panels_quick_active(g.panels)) {
            xie_panels_quick_ime_start(g.panels);
            ime_sync(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g.preview_on) return 0;
        xie_ed_ime_start(&g.ed);
        ime_sync(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_IME_COMPOSITION:
        if (g.panels && xie_panels_quick_active(g.panels)) {
            ime_read_quick(hwnd, lp);
            ime_sync(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g.preview_on) return 0;
        ime_read(hwnd, lp);
        app_sync_dirty();
        ime_sync(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_IME_NOTIFY:
        if (g.preview_on && !(g.panels && xie_panels_quick_active(g.panels))) return 0;
        if (wp == IMN_OPENCANDIDATE || wp == IMN_CHANGECANDIDATE) {
            ime_sync(hwnd);
        }
        return 0;

    case WM_IME_REQUEST:
        if (g.preview_on && !(g.panels && xie_panels_quick_active(g.panels))) return 0;
        if (wp == IMR_QUERYCHARPOSITION && lp) {
            return ime_query_char_position((IMECHARPOSITION *)lp) ? TRUE : FALSE;
        }
        if (wp == IMR_COMPOSITIONWINDOW && lp) {
            COMPOSITIONFORM *cf = (COMPOSITIONFORM *)lp;
            POINT origin;
            RECT rect;
            ime_anchor(hwnd, &origin, &rect);
            cf->dwStyle = CFS_RECT;
            cf->ptCurrentPos = origin;
            cf->rcArea = rect;
            return TRUE;
        }
        return 0;

    case WM_IME_CHAR:
        /* The composition result path already inserted the text. */
        return 0;

    case WM_CONTEXTMENU:
        if (g.tree) {
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            if (x != -1 || y != -1) {
                POINT pt;
                pt.x = x;
                pt.y = y;
                ScreenToClient(hwnd, &pt);
                RECT rc;
                GetClientRect(hwnd, &rc);
                float panel_top = (float)(rc.bottom - rc.top) / g.scale - XIE_PANEL_H;
                /* The panel has no context menu; only the tree does. */
                if (app_sidebar_at((float)pt.x / g.scale) && (float)pt.y / g.scale < panel_top) {
                    app_tree_menu(x, y);
                    return 0;
                }
            }
        }
        break;

    case WM_DESTROY:
        KillTimer(hwnd, XIE_TIMER_CARET);
        if (g.menu) {
            SetMenu(hwnd, NULL);
            DestroyMenu(g.menu);
            g.menu = NULL;
        }
        /* Persist the window's place before the settings struct is freed. A
         * headless window has no settings file. */
        if (!g.headless) {
            app_save_geometry(hwnd);
            app_save_settings();
        }
        xie_tree_destroy(g.tree);
        g.tree = NULL;
        xie_panels_destroy(g.panels);
        g.panels = NULL;
        xie_settings_free(&g.settings);
        app_release_all();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Window class registration, shared by the real run and the smoke harness. */
static int app_register_class(HINSTANCE inst)
{
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = app_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(XIE_IDC_IBEAM));
    wc.hbrBackground = NULL;
    wc.lpszClassName = XIE_CLASS_NAME;
    return RegisterClassExW(&wc) != 0;
}

/* ------------------------------------------------------- offscreen target */

/* A WIC-backed D2D target: --shot renders one frame into it and saves the
 * pixels; --smoke's style probe draws into one and reads pixels back. */
typedef struct {
    IWICImagingFactory *wic;
    IWICBitmap *bmp;
    ID2D1RenderTarget *rt;
} offscreen;

static int app_offscreen_new(UINT32 w, UINT32 h, offscreen *out)
{
    ZeroMemory(out, sizeof(*out));
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&out->wic)) ||
        FAILED(IWICImagingFactory_CreateBitmap(out->wic, w, h, &GUID_WICPixelFormat32bppPBGRA,
                                               WICBitmapCacheOnLoad, &out->bmp)) ||
        !out->bmp) {
        return -1;
    }

    D2D1_RENDER_TARGET_PROPERTIES rtp;
    ZeroMemory(&rtp, sizeof(rtp));
    rtp.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    rtp.pixelFormat.format = DXGI_FORMAT_UNKNOWN;
    rtp.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    rtp.dpiX = 96.0f;
    rtp.dpiY = 96.0f;
    rtp.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    rtp.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
    if (FAILED(ID2D1Factory_CreateWicBitmapRenderTarget(g.d2d_factory, out->bmp, &rtp, &out->rt))) {
        return -1;
    }
    return 0;
}

static void app_offscreen_free(offscreen *o)
{
    if (o->rt) ID2D1RenderTarget_Release(o->rt);
    if (o->bmp) IWICBitmap_Release(o->bmp);
    if (o->wic) IWICImagingFactory_Release(o->wic);
    ZeroMemory(o, sizeof(*o));
}

/* One pixel as 8-bit BGRA, which is the target's format. */
static int app_pixel(IWICBitmap *bmp, int x, int y, BYTE out[4])
{
    WICRect area;
    area.X = x;
    area.Y = y;
    area.Width = 1;
    area.Height = 1;

    IWICBitmapLock *lock = NULL;
    if (FAILED(IWICBitmap_Lock(bmp, &area, WICBitmapLockRead, &lock)) || !lock) return -1;

    UINT32 size = 0;
    BYTE *data = NULL;
    int ok = -1;
    if (SUCCEEDED(IWICBitmapLock_GetDataPointer(lock, &size, &data)) && data && size >= 4) {
        memcpy(out, data, 4);
        ok = 0;
    }
    IWICBitmapLock_Release(lock);
    return ok;
}

/* A pixel matching a palette colour: D2D writes opaque fills exactly, and the
 * tolerance only absorbs the 0..1 -> 0..255 rounding. */
static int app_pixel_is(const BYTE px[4], const D2D1_COLOR_F *want)
{
    int b = (int)px[0] - (int)(want->b * 255.0f + 0.5f);
    int g = (int)px[1] - (int)(want->g * 255.0f + 0.5f);
    int r = (int)px[2] - (int)(want->r * 255.0f + 0.5f);
    return b >= -3 && b <= 3 && g >= -3 && g <= 3 && r >= -3 && r <= 3;
}

/* ---------------------------------------------------------------- smoke */

/* Write `bytes` to `path` with a plain CreateFile, so the test can set up a
 * file whose exact bytes it knows (sysfile only writes atomically). */
static int smoke_put(const WCHAR *path, const char *bytes, size_t n)
{
    HANDLE h =
        CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DWORD put = 0;
    BOOL ok = WriteFile(h, bytes, (DWORD)n, &put, NULL);
    CloseHandle(h);
    return (ok && put == n) ? 0 : -1;
}

/* Scratch path for the headless checks, in the working directory. The sandbox
 * labels binaries built in the workspace Low integrity, and a Low process
 * cannot write %TEMP% (Medium); the working directory is writable, so scratch
 * files live there. */
static int app_scratch_path(WCHAR *out, size_t cap, const WCHAR *name)
{
    WCHAR dir[MAX_PATH];
    DWORD n = GetCurrentDirectoryW(MAX_PATH, dir);
    if (n == 0 || n >= MAX_PATH) return -1;
    _snwprintf(out, cap, L"%ls\\%ls", dir, name);
    out[cap - 1] = 0;
    return 0;
}

/* Read a whole file with sysfile and compare it byte for byte. */
static int smoke_expect(const WCHAR *path, const char *want, size_t want_len)
{
    char *bytes = NULL;
    size_t n = 0;
    DWORD err = 0;
    if (xie_sys_read(path, &bytes, &n, &err) != 0) return -1;
    int same = (n == want_len) && memcmp(bytes, want, want_len) == 0;
    free(bytes);
    return same ? 0 : -1;
}

/* The settings file is the persistence seam for the vault root and the
 * collapse set. The real path is %APPDATA%\xie\settings.ini; the smoke test
 * writes a scratch sibling instead and checks the round trip, including a
 * non-ASCII collapsed path and the "reconfigure, old entries gone" case. */
static int xie_smoke_settings(void)
{
    WCHAR path[MAX_PATH];
    if (app_scratch_path(path, MAX_PATH, L"xie-smoke-settings.ini") != 0) return 0;
    DeleteFileW(path);

    int rc = 0;
    xie_settings a;
    xie_settings_init(&a);
    if (xie_settings_load(&a, path) != 0) rc = 1;
    if (a.root) rc = 2;
    if (a.ncollapsed != 0) rc = 3;
    /* First launch: nothing remembered yet. A saved width is what makes the
     * window restore a rect; zero must stay "use the default". */
    if (a.nrecent != 0) rc = 44;
    if (a.win_width != 0 || a.win_height != 0 || a.win_maximized != 0) rc = 45;

    if (xie_settings_set_root(&a, L"C:\\Notes") != 0) rc = 4;
    if (xie_settings_add_collapsed(&a, L"dir\\sub") != 0) rc = 5;
    if (xie_settings_add_collapsed(&a, L"\u4E2D\u6587\\\u76EE\u5F55") != 0) rc = 6;

    /* Window geometry (M5): a screen rect plus the maximized flag. A negative
     * left is legal on a multi-monitor desktop, which is why the file stores it
     * as text rather than through the unsigned profile-int API. */
    if (xie_settings_set_window(&a, -120, 40, 1200, 800, 1) != 0) rc = 24;
    if (a.win_left != -120 || a.win_top != 40 || a.win_width != 1200 || a.win_height != 800 ||
        a.win_maximized != 1)
        rc = 25;

    /* Recent files: newest first; re-opening a file moves its entry to the
     * front instead of duplicating it, and a case-only difference is the same
     * Windows path. The stored spelling is kept. */
    if (xie_settings_add_recent(&a, L"C:\\Notes\\one.md") != 0) rc = 26;
    if (xie_settings_add_recent(&a, L"D:\\Books\\two.md") != 0) rc = 27;
    if (xie_settings_add_recent(&a, L"c:\\notes\\ONE.md") != 0) rc = 28;
    if (a.nrecent != 2) rc = 29;
    if (a.nrecent == 2 && _wcsicmp(a.recent[0], L"C:\\Notes\\one.md") != 0) rc = 30;
    if (a.nrecent == 2 && wcscmp(a.recent[1], L"D:\\Books\\two.md") != 0) rc = 31;

    /* The list is bounded; the oldest entry falls off, never the newest. */
    for (int i = 0; i < XIE_SETTINGS_RECENT_MAX + 4; i++) {
        wchar_t p[64];
        _snwprintf(p, 64, L"C:\\Notes\\r%02d.md", i);
        p[63] = 0;
        if (xie_settings_add_recent(&a, p) != 0) rc = 32;
    }
    if (a.nrecent != XIE_SETTINGS_RECENT_MAX) rc = 33;
    if (a.nrecent == XIE_SETTINGS_RECENT_MAX && wcscmp(a.recent[0], L"C:\\Notes\\r13.md") != 0)
        rc = 34;

    /* A non-ASCII path must survive the profile API as Unicode (the BOM
     * check below is the same property at the file level). */
    if (xie_settings_add_recent(&a, L"C:\\\u4E2D\u6587\\\u7B14\u8BB0.md") != 0) rc = 35;
    if (a.nrecent != XIE_SETTINGS_RECENT_MAX ||
        wcscmp(a.recent[0], L"C:\\\u4E2D\u6587\\\u7B14\u8BB0.md") != 0)
        rc = 36;

    if (xie_settings_save(&a, path) != 0) rc = 7;

    /* The file starts with a UTF-16LE BOM so the profile API stays Unicode on
     * every locale; without it Chinese paths turn into '?' on CI. */
    {
        char *bytes = NULL;
        size_t len = 0;
        DWORD err = 0;
        if (xie_sys_read(path, &bytes, &len, &err) != 0 || len < 2 ||
            (unsigned char)bytes[0] != 0xFF || (unsigned char)bytes[1] != 0xFE) {
            rc = 23;
        }
        free(bytes);
    }

    /* The real default path is derivable and ends in the documented file. */
    WCHAR def[XIE_PATH_MAX];
    if (xie_settings_default_path(def, XIE_PATH_MAX) != 0) {
        rc = 20;
    } else if (!wcsstr(def, L"\\xie\\settings.ini")) {
        rc = 21;
    }
    /* A failed write is reported, not treated as success: the window has to
     * be able to tell the user that the collapse state was not persisted. */
    if (xie_settings_save(&a, L"?:\\xie\\settings.ini") == 0) rc = 22;
    xie_settings_free(&a);

    xie_settings b;
    xie_settings_init(&b);
    if (xie_settings_load(&b, path) != 0) rc = 8;
    if (!b.root || wcscmp(b.root, L"C:\\Notes") != 0) rc = 9;
    if (b.ncollapsed != 2) rc = 10;
    if (b.ncollapsed != 2 || wcscmp(b.collapsed[0], L"dir\\sub") != 0) rc = 11;
    if (b.ncollapsed != 2 || wcscmp(b.collapsed[1], L"\u4E2D\u6587\\\u76EE\u5F55") != 0) rc = 12;

    /* Geometry and recent files come back byte-identical, with the newest
     * entry first and the non-ASCII path intact. */
    if (b.win_left != -120 || b.win_top != 40 || b.win_width != 1200 || b.win_height != 800 ||
        b.win_maximized != 1)
        rc = 37;
    if (b.nrecent != XIE_SETTINGS_RECENT_MAX) rc = 38;
    if (b.nrecent == XIE_SETTINGS_RECENT_MAX &&
        wcscmp(b.recent[0], L"C:\\\u4E2D\u6587\\\u7B14\u8BB0.md") != 0)
        rc = 39;
    if (b.nrecent == XIE_SETTINGS_RECENT_MAX &&
        wcscmp(b.recent[XIE_SETTINGS_RECENT_MAX - 1], L"C:\\Notes\\r05.md") != 0)
        rc = 40;

    /* Reconfigure: a smaller collapse set must not leave the old entries
     * behind, and the root change must win. */
    if (xie_settings_set_root(&b, L"D:\\Books") != 0) rc = 13;
    xie_settings_clear_collapsed(&b);
    if (xie_settings_add_collapsed(&b, L"only") != 0) rc = 14;
    if (xie_settings_save(&b, path) != 0) rc = 15;
    xie_settings_free(&b);

    xie_settings c;
    xie_settings_init(&c);
    if (xie_settings_load(&c, path) != 0) rc = 16;
    if (!c.root || wcscmp(c.root, L"D:\\Books") != 0) rc = 17;
    if (c.ncollapsed != 1) rc = 18;
    if (c.ncollapsed == 1 && wcscmp(c.collapsed[0], L"only") != 0) rc = 19;

    /* The reconfiguration changed the vault but must not lose the geometry or
     * the recent list: they belong to the window, not to a vault. */
    if (c.win_width != 1200 || c.win_height != 800 || c.win_maximized != 1) rc = 41;
    if (c.nrecent != XIE_SETTINGS_RECENT_MAX) rc = 42;
    xie_settings_clear_recent(&c);
    if (c.nrecent != 0 || c.recent != NULL) rc = 43;
    xie_settings_free(&c);

    DeleteFileW(path);
    if (rc) printf("settings smoke: check %d failed\n", rc);
    return rc;
}

/* ------------------------------------------------------- vault tree smoke */

static int smoke_join(const WCHAR *dir, const WCHAR *name, WCHAR *out, size_t cap)
{
    int n = _snwprintf(out, cap, L"%ls\\%ls", dir, name);
    out[cap - 1] = 0;
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

/* Delete a scratch tree recursively. Paths are test-owned and shallow. */
static void smoke_rmtree(const WCHAR *path)
{
    WCHAR pattern[MAX_PATH];
    if (smoke_join(path, L"*", pattern, MAX_PATH) != 0) return;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
                continue;
            }
            WCHAR child[MAX_PATH];
            if (smoke_join(path, fd.cFileName, child, MAX_PATH) != 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                smoke_rmtree(child);
            } else {
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(path);
}

static int smoke_mkdir(const WCHAR *path)
{
    if (CreateDirectoryW(path, NULL)) return 0;
    return GetLastError() == ERROR_ALREADY_EXISTS ? 0 : -1;
}

static int smoke_mkdirs(const WCHAR *root, const WCHAR *rel)
{
    WCHAR path[MAX_PATH];
    if (smoke_join(root, rel, path, MAX_PATH) != 0) return -1;
    /* Create each component in turn. */
    for (WCHAR *p = path + wcslen(root) + 1; *p; p++) {
        if (*p == L'\\') {
            *p = 0;
            int rc = smoke_mkdir(path);
            *p = L'\\';
            if (rc != 0) return -1;
        }
    }
    return smoke_mkdir(path);
}

static int smoke_tree_has_path(const xie_vault *v, const wchar_t *rel)
{
    if (!v) return 0;
    for (size_t i = 0; i < xie_vault_row_count(v); i++) {
        const xie_vault_row *row = xie_vault_row_at(v, i);
        if (row && wcscmp(row->rel, rel) == 0) return 1;
    }
    return 0;
}

/* Poll the background worker until `rel` appears (or disappears). The window
 * does the same from XIE_WM_TREE_READY; here there is no message loop. */
static int smoke_tree_wait(xie_tree *tree, const wchar_t *rel, int present, DWORD timeout_ms)
{
    ULONGLONG start = GetTickCount64();
    for (;;) {
        xie_tree_poll(tree);
        int found = smoke_tree_has_path(xie_tree_vault(tree), rel);
        if (found == present) return 1;
        if (GetTickCount64() - start > timeout_ms) return 0;
        Sleep(10);
    }
}

/* Ticket #4: scan filter, row order, outside rule, and the watcher eventually
 * reflecting external changes (latency is measured by --bench). Returns 0 on
 * success; the value names the failed check. */
static int xie_smoke_tree(void)
{
    /* The scanner's "do not descend" branch needs no filesystem: synthetic
     * attributes cover .git, hidden directories and reparse points without
     * requiring a junction. */
    if (xie_tree_dir_skippable(L"normal", FILE_ATTRIBUTE_DIRECTORY) ||
        !xie_tree_dir_skippable(L".git", FILE_ATTRIBUTE_DIRECTORY) ||
        !xie_tree_dir_skippable(L".hidden", FILE_ATTRIBUTE_DIRECTORY) ||
        !xie_tree_dir_skippable(L"hidden", FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN) ||
        !xie_tree_dir_skippable(L"junction",
                                FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) ||
        !xie_tree_dir_skippable(L".", FILE_ATTRIBUTE_DIRECTORY) ||
        !xie_tree_dir_skippable(L"..", FILE_ATTRIBUTE_DIRECTORY)) {
        return 26;
    }

    WCHAR root[MAX_PATH];
    if (app_scratch_path(root, MAX_PATH, L"xie-smoke-vault") != 0) return 0;
    smoke_rmtree(root);
    if (smoke_mkdir(root) != 0) return 1;

    if (smoke_mkdirs(root, L"dir\\sub") != 0 || smoke_mkdirs(root, L".hidden") != 0 ||
        smoke_mkdirs(root, L"onlytxt") != 0 || smoke_mkdirs(root, L"empty") != 0) {
        smoke_rmtree(root);
        return 2;
    }

    WCHAR path[MAX_PATH];
    if (smoke_join(root, L"a.md", path, MAX_PATH) != 0 || smoke_put(path, "# a\n", 4) != 0) {
        smoke_rmtree(root);
        return 3;
    }
    if (smoke_join(root, L"UPPER.MD", path, MAX_PATH) != 0 || smoke_put(path, "# u\n", 4) != 0) {
        smoke_rmtree(root);
        return 3;
    }
    if (smoke_join(root, L"note.txt", path, MAX_PATH) != 0 || smoke_put(path, "no\n", 3) != 0) {
        smoke_rmtree(root);
        return 3;
    }
    if (smoke_join(root, L"dir\\b.md", path, MAX_PATH) != 0 || smoke_put(path, "# b\n", 4) != 0) {
        smoke_rmtree(root);
        return 3;
    }
    if (smoke_join(root, L"dir\\sub\\c.md", path, MAX_PATH) != 0 ||
        smoke_put(path, "# c\n", 4) != 0) {
        smoke_rmtree(root);
        return 3;
    }
    if (smoke_join(root, L".hidden\\d.md", path, MAX_PATH) != 0 ||
        smoke_put(path, "# d\n", 4) != 0) {
        smoke_rmtree(root);
        return 3;
    }
    if (smoke_join(root, L"onlytxt\\e.txt", path, MAX_PATH) != 0 ||
        smoke_put(path, "no\n", 3) != 0) {
        smoke_rmtree(root);
        return 3;
    }

    int rc = 0;
    xie_vault_paths paths;
    xie_vault_paths_init(&paths);
    if (xie_tree_scan(root, &paths) != 0) {
        rc = 4;
    } else if (paths.count != 4) {
        rc = 5;
    } else {
        static const wchar_t *const want[] = {L"a.md", L"UPPER.MD", L"dir\\b.md",
                                              L"dir\\sub\\c.md"};
        for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
            int found = 0;
            for (size_t j = 0; j < paths.count; j++) {
                if (wcscmp(paths.items[j], want[i]) == 0) found = 1;
            }
            if (!found) rc = 6;
        }
    }
    xie_vault_paths_free(&paths);

    xie_tree *tree = NULL;
    if (rc == 0) {
        tree = xie_tree_create(NULL);
        if (!tree) {
            rc = 7;
        } else if (xie_tree_load_sync(tree, root) != 0) {
            rc = 8;
        }
    }

    if (rc == 0) {
        const xie_vault *v = xie_tree_vault(tree);
        if (xie_vault_row_count(v) != 6) rc = 9;
        if (smoke_tree_has_path(v, L".hidden")) rc = 10;
        if (smoke_tree_has_path(v, L"onlytxt")) rc = 10;
        if (smoke_tree_has_path(v, L"empty")) rc = 10;
        if (smoke_tree_has_path(v, L"note.txt")) rc = 10;
        if (!smoke_tree_has_path(v, L"dir")) rc = 10;
        if (!smoke_tree_has_path(v, L"UPPER.MD")) rc = 10;

        if (smoke_join(root, L"dir\\b.md", path, MAX_PATH) != 0 ||
            !xie_tree_set_current(tree, path)) {
            rc = 11;
        }
        if (xie_tree_current_inside(tree) != 1) rc = 11;
        size_t rows_before = xie_vault_row_count(xie_tree_vault(tree));
        if (xie_tree_set_current(tree, L"C:\\outside.md") != 0) rc = 12;
        if (xie_tree_current_inside(tree) != 0) rc = 12;
        if (xie_vault_row_count(xie_tree_vault(tree)) != rows_before) rc = 12;
    }

    if (rc == 0 && xie_tree_set_root(tree, root) != 0) rc = 13;

    if (rc == 0) {
        if (!smoke_tree_wait(tree, L"a.md", 1, XIE_SMOKE_TREE_TIMEOUT)) rc = 14;

        /* Create, rename and delete: each is visible in the tree within the
         * 1 s acceptance budget. */
        ULONGLONG t0 = GetTickCount64();
        if (smoke_join(root, L"new.md", path, MAX_PATH) != 0 || smoke_put(path, "# n\n", 4) != 0) {
            rc = 15;
        } else if (!smoke_tree_wait(tree, L"new.md", 1, XIE_SMOKE_TREE_TIMEOUT)) {
            printf("tree smoke: create not visible in %llu ms\n",
                   (unsigned long long)(GetTickCount64() - t0));
            rc = 15;
        }

        t0 = GetTickCount64();
        WCHAR renamed[MAX_PATH];
        if (rc == 0) {
            if (smoke_join(root, L"renamed.md", renamed, MAX_PATH) != 0 ||
                !MoveFileW(path, renamed)) {
                rc = 16;
            } else if (!smoke_tree_wait(tree, L"new.md", 0, XIE_SMOKE_TREE_TIMEOUT) ||
                       !smoke_tree_wait(tree, L"renamed.md", 1, XIE_SMOKE_TREE_TIMEOUT)) {
                printf("tree smoke: rename not visible in %llu ms\n",
                       (unsigned long long)(GetTickCount64() - t0));
                rc = 16;
            }
        }

        t0 = GetTickCount64();
        if (rc == 0) {
            if (!DeleteFileW(renamed) ||
                !smoke_tree_wait(tree, L"renamed.md", 0, XIE_SMOKE_TREE_TIMEOUT)) {
                printf("tree smoke: delete not visible in %llu ms\n",
                       (unsigned long long)(GetTickCount64() - t0));
                rc = 17;
            }
        }

        /* The collapse set is the user's, not the scan's: a rescan keeps it. */
        if (rc == 0) {
            xie_tree_set_collapsed(tree, L"dir", 1);
            if (smoke_tree_has_path(xie_tree_vault(tree), L"dir\\b.md")) rc = 18;
            xie_tree_request_refresh(tree);
            ULONGLONG t0 = GetTickCount64();
            int adopted = 0;
            while (GetTickCount64() - t0 < XIE_SMOKE_TREE_TIMEOUT) {
                if (xie_tree_poll(tree)) {
                    adopted = 1;
                    break;
                }
                Sleep(10);
            }
            if (!adopted) rc = 18;
            if (smoke_tree_has_path(xie_tree_vault(tree), L"dir\\b.md")) rc = 18;
            if (xie_vault_collapsed(xie_tree_vault(tree), L"dir") != 1) rc = 18;
        }
        if (rc == 0) {
            size_t count = xie_tree_collapsed_count(tree);
            if (count != 1 || wcscmp(xie_tree_collapsed_at(tree, 0), L"dir") != 0) rc = 18;
        }
    }

    if (tree) xie_tree_destroy(tree);
    smoke_rmtree(root);
    if (rc) printf("tree smoke: check %d failed\n", rc);
    return rc;
}

/* Open files on real disk, edit, save, reopen; assert the bytes. This is where
 * ticket #1's acceptance criteria are checked without a window:
 *   - content after save is byte-identical to what the editor holds
 *   - a CRLF file stays CRLF, an LF file stays LF
 *   - an external change is detected before the write
 * Returns 0 on success, -1 on the first failure (with a console line). */
static int xie_smoke_file_round_trip(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    WCHAR path_lf[MAX_PATH];
    WCHAR path_crlf[MAX_PATH];

    if (app_scratch_path(path_lf, MAX_PATH, L"xie-smoke-lf.md") != 0 ||
        app_scratch_path(path_crlf, MAX_PATH, L"xie-smoke-crlf.md") != 0) {
        return 0; /* no writable working directory: skip, not fail */
    }

    int rc = -1;
    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);

    /* --- an LF file stays LF ---------------------------------------------
     * The document is "one\ntwo\n"; after a save the disk must hold exactly
     * that, with no CR introduced. */
    static const char lf_src[] = "one\ntwo\n";
    static const char lf_edited[] = "one\ntwo\nthree\n";
    if (smoke_put(path_lf, lf_src, sizeof(lf_src) - 1) != 0) goto out;

    xie_file_image img;
    xie_file_image_init(&img);
    xie_disk_state state;
    xie_sys_observe(path_lf, &state);
    char *raw = NULL;
    size_t raw_len = 0;
    DWORD err = 0;
    if (xie_sys_read(path_lf, &raw, &raw_len, &err) != 0) goto out;
    if (xie_file_decode(raw, raw_len, &img) != 0) {
        free(raw);
        goto out;
    }
    free(raw);
    if (img.eol != XIE_EOL_LF) {
        xie_file_image_free(&img);
        goto out;
    }

    xie_ed_set_text(&ed, img.text, img.len);
    ed.caret = ed.buf.len;
    ed.anchor = ed.caret;
    for (const char *s = "three\n"; *s; s++) xie_ed_char(&ed, (WCHAR)*s);

    xie_buffer enc;
    xie_buf_init(&enc);
    if (xie_file_encode(&enc, ed.buf.data, ed.buf.len, img.eol) != 0) {
        xie_file_image_free(&img);
        goto out;
    }
    if (xie_sys_write_atomic(path_lf, enc.data, enc.len, &err) != 0) {
        xie_buf_free(&enc);
        xie_file_image_free(&img);
        goto out;
    }
    xie_buf_free(&enc);
    xie_file_image_free(&img);

    /* Byte-for-byte what the editor held, in LF. */
    if (smoke_expect(path_lf, lf_edited, sizeof(lf_edited) - 1) != 0) goto out;

    /* --- a CRLF file stays CRLF ------------------------------------------
     * Same text, but the file was written with CRLF; the save must restore
     * CRLF on every line. */
    static const char crlf_src[] = "one\r\ntwo\r\n";
    static const char crlf_edited[] = "one\r\ntwo\r\nthree\r\n";
    if (smoke_put(path_crlf, crlf_src, sizeof(crlf_src) - 1) != 0) goto out;

    xie_file_image img2;
    xie_file_image_init(&img2);
    if (xie_sys_read(path_crlf, &raw, &raw_len, &err) != 0) goto out;
    if (xie_file_decode(raw, raw_len, &img2) != 0) {
        free(raw);
        goto out;
    }
    free(raw);
    if (img2.eol != XIE_EOL_CRLF) {
        xie_file_image_free(&img2);
        goto out;
    }

    xie_ed_set_text(&ed, img2.text, img2.len);
    ed.caret = ed.buf.len;
    ed.anchor = ed.caret;
    for (const char *s = "three\n"; *s; s++) xie_ed_char(&ed, (WCHAR)*s);

    xie_buf_init(&enc);
    if (xie_file_encode(&enc, ed.buf.data, ed.buf.len, img2.eol) != 0) {
        xie_file_image_free(&img2);
        goto out;
    }
    if (xie_sys_write_atomic(path_crlf, enc.data, enc.len, &err) != 0) {
        xie_buf_free(&enc);
        xie_file_image_free(&img2);
        goto out;
    }
    xie_buf_free(&enc);
    xie_file_image_free(&img2);
    if (smoke_expect(path_crlf, crlf_edited, sizeof(crlf_edited) - 1) != 0) goto out;

    /* --- an external change is a conflict, not a silent overwrite ---------
     * The document remembers the disk state from open; after someone else
     * writes the file, a save must be reported as a conflict. */
    xie_disk_state opened;
    xie_sys_observe(path_crlf, &opened);
    if (smoke_put(path_crlf, "changed elsewhere\r\n", 19) != 0) goto out;

    xie_document doc;
    xie_doc_init(&doc);
    xie_doc_opened(&doc, L"crlf.md", path_crlf, "one\ntwo\nthree\n", 14, XIE_EOL_CRLF, opened);
    xie_doc_set_dirty(&doc, 1);

    /* With somebody else's bytes on disk now, a save is a conflict... */
    xie_disk_state changed;
    xie_sys_observe(path_crlf, &changed);
    if (xie_doc_save_decision(&doc, changed, XIE_CONFLICT_CANCEL) != XIE_SAVE_CONFLICT) {
        xie_doc_free(&doc);
        goto out;
    }
    /* ...unless the user picked overwrite. */
    if (xie_doc_save_decision(&doc, changed, XIE_CONFLICT_OVERWRITE) != XIE_SAVE_OVERWROTE) {
        xie_doc_free(&doc);
        goto out;
    }
    xie_doc_free(&doc);

    /* Untouched disk: the same document saves with no conflict at all. */
    xie_doc_init(&doc);
    xie_doc_opened(&doc, L"crlf.md", path_crlf, "one\ntwo\nthree\n", 14, XIE_EOL_CRLF, changed);
    xie_doc_set_dirty(&doc, 1);
    xie_save_result plan = xie_doc_save_decision(&doc, changed, XIE_CONFLICT_CANCEL);
    xie_doc_free(&doc);
    if (plan != XIE_SAVE_WRITTEN) goto out;

    rc = 0;
out:
    DeleteFileW(path_lf);
    DeleteFileW(path_crlf);
    return rc;
}

/* Compare the editor's text with a literal. */
static int ed_is(const xie_editor *ed, const char *want)
{
    size_t len = 0;
    const char *text = xie_ed_text(ed, &len);
    size_t n = strlen(want);
    return len == n && (n == 0 || memcmp(text, want, n) == 0);
}

/* Undo / redo through the wired-up editor, for the acceptance criteria that are
 * not the core's business: the caret on the change boundary, the title's marker
 * following the save point, redo back to the newest state, and a history that
 * does not survive a file switch. The merge window itself is decided with a
 * synthetic clock in test_core; the real clock runs here, so nothing may depend
 * on how long a keystroke took. Returns 0 on success; the value names the
 * failed check. */
static int xie_smoke_undo(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);

    xie_document doc;
    xie_doc_init(&doc);

    static const char base[] = "hello world";
    const size_t base_len = sizeof(base) - 1;
    xie_doc_opened(&doc, L"undo.md", L"C:\\undo.md", base, base_len, XIE_EOL_LF,
                   (xie_disk_state){1, base_len, xie_doc_fingerprint(base, base_len)});

    /* Criterion 4: a run typed in the middle, undone and redone, leaves the
     * caret on the change boundary — not at the document start (which is why
     * the run is not at the end). How many actions the run became is the core's
     * business; undo until empty, then redo until full. */
    static const char run[] = "abcdefghijklmnopqrst";
    xie_ed_set_text(&ed, base, base_len);
    ed.caret = ed.anchor = 6;
    for (size_t i = 0; i < sizeof(run) - 1; i++) xie_ed_char(&ed, (WCHAR)run[i]);
    if (!ed_is(&ed, "hello abcdefghijklmnopqrstworld")) rc = 1;

    size_t steps = 0;
    while (xie_ed_undo(&ed)) steps++;
    if (steps == 0) rc = 2;
    if (!ed_is(&ed, base)) rc = 3;
    if (ed.caret != 6) rc = 4;

    size_t back = 0;
    while (xie_ed_redo(&ed)) back++;
    if (back != steps) rc = 5;
    if (!ed_is(&ed, "hello abcdefghijklmnopqrstworld")) rc = 6;
    if (ed.caret != 26) rc = 7;

    /* Criteria 2 and 3: one character on each side of the save point, so each
     * action is a single record and the boundaries cannot depend on timing.
     * The marker must disappear exactly at the save point and come back one
     * step below it; redo walks back to the newest state. */
    xie_ed_set_text(&ed, base, base_len);
    ed.caret = ed.anchor = 6;
    xie_ed_char(&ed, L'X');

    /* What a successful Ctrl+S does: the disk now holds these bytes, which are
     * the save point. */
    xie_disk_state saved;
    saved.exists = 1;
    saved.len = ed.buf.len;
    saved.fingerprint = xie_doc_fingerprint(ed.buf.data ? ed.buf.data : "", ed.buf.len);
    app_note_written(&doc, &ed, saved);

    ed.caret = ed.anchor = 7;
    xie_ed_char(&ed, L'A');

    WCHAR title[512];
    xie_doc_set_dirty(&doc, !xie_ed_clean(&ed));
    xie_doc_title(&doc, title, 512);
    if (!wcsstr(title, L" *")) rc = 8;

    if (!xie_ed_undo(&ed)) rc = 9;
    if (!ed_is(&ed, "hello Xworld")) rc = 10;
    if (ed.caret != 7) rc = 11;
    xie_doc_set_dirty(&doc, !xie_ed_clean(&ed));
    xie_doc_title(&doc, title, 512);
    if (xie_doc_dirty(&doc) || wcsstr(title, L" *")) rc = 12; /* at the save point */

    if (!xie_ed_undo(&ed)) rc = 13;
    if (!ed_is(&ed, base)) rc = 14;
    xie_doc_set_dirty(&doc, !xie_ed_clean(&ed));
    xie_doc_title(&doc, title, 512);
    if (!wcsstr(title, L" *")) rc = 15; /* one step below the save point */

    if (!xie_ed_redo(&ed) || !xie_ed_redo(&ed)) rc = 16;
    if (!ed_is(&ed, "hello XAworld")) rc = 17;
    if (ed.caret != 8) rc = 18;
    xie_doc_set_dirty(&doc, !xie_ed_clean(&ed));
    xie_doc_title(&doc, title, 512);
    if (!wcsstr(title, L" *")) rc = 19; /* ahead of the save point again */

    /* Opening another file must not offer the previous history. */
    xie_ed_set_text(&ed, "next", 4);
    if (xie_ed_undo(&ed)) rc = 20;
    if (!ed_is(&ed, "next")) rc = 21;

    /* An IME commit is its own action: undo takes the committed word back and
     * leaves the ASCII typed before it alone. Both are single records, so this
     * does not depend on the merge window either. */
    static const WCHAR han[] = {0x4E2D}; /* 中 */
    xie_ed_set_text(&ed, "x", 1);
    ed.caret = ed.anchor = 1;
    xie_ed_char(&ed, L'y');
    xie_ed_ime_result(&ed, han, 1);
    if (!ed_is(&ed, "xy\xE4\xB8\xAD")) rc = 22;
    if (!xie_ed_undo(&ed)) rc = 23;
    if (!ed_is(&ed, "xy")) rc = 24;
    if (ed.caret != 2) rc = 25;
    if (!xie_ed_undo(&ed)) rc = 26;
    if (!ed_is(&ed, "x")) rc = 27;

    xie_doc_free(&doc);
    xie_ed_free(&ed);
    if (rc) printf("undo smoke: check %d failed\n", rc);
    return rc;
}

/* The save path the window actually runs: app_write_path is what Ctrl+S calls
 * once the disk check passed, and app_sync_dirty is what every key and undo
 * calls. They work on the window's globals, so this drives them the same way:
 * a successful write must mark the save point and clear the title's marker
 * (criterion 2). Returns 0 on success; the value names the failed check. */
static int xie_smoke_save_point(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    WCHAR dir[MAX_PATH];
    WCHAR path[MAX_PATH];
    if (GetTempPathW(MAX_PATH, dir) == 0 || dir[0] == 0) return 0; /* no temp: skip */
    _snwprintf(path, MAX_PATH, L"%lsxie-smoke-save-point.md", dir);
    path[MAX_PATH - 1] = 0;
    DeleteFileW(path);

    /* A write failure would pop a modal box through app_error, which must not
     * happen in CI. Probe the directory first and skip, not fail, when the
     * environment cannot write (same rule as the file round trip). */
    if (smoke_put(path, "", 0) != 0) return 0;
    DeleteFileW(path);

    int rc = 0;
    xie_ed_init(&g.ed, dw, fmt);
    xie_doc_init(&g.doc);
    xie_ed_set_text(&g.ed, "draft", 5);
    xie_doc_opened(&g.doc, L"save-point.md", path, "draft", 5, XIE_EOL_LF,
                   (xie_disk_state){0, 0, 0});

    g.ed.caret = g.ed.anchor = 5;
    xie_ed_char(&g.ed, L'!');
    app_sync_dirty(); /* what WM_CHAR runs after the edit */

    WCHAR title[512];
    xie_doc_title(&g.doc, title, 512);
    if (!xie_doc_dirty(&g.doc) || !wcsstr(title, L" *")) rc = 1;

    if (app_write_path(path) != 0) {
        rc = 2;
    } else {
        if (!xie_ed_clean(&g.ed)) rc = 3;
        xie_doc_title(&g.doc, title, 512);
        if (xie_doc_dirty(&g.doc) || wcsstr(title, L" *")) rc = 3;
        if (smoke_expect(path, "draft!", 6) != 0) rc = 4;
    }

    /* One undo below the save point: dirty again, through the same sync. */
    if (rc == 0) {
        if (!xie_ed_undo(&g.ed)) rc = 5;
        app_sync_dirty();
        xie_doc_title(&g.doc, title, 512);
        if (!xie_doc_dirty(&g.doc) || !wcsstr(title, L" *")) rc = 6;
        if (!ed_is(&g.ed, "draft")) rc = 7;
    }

    DeleteFileW(path);
    if (rc) printf("save-point smoke: check %d failed\n", rc);
    return rc;
}

/* The selection stays visible while the IME composes: the buffer still holds
 * it, and the user has to see what the commit will replace. Also pins that a
 * composition does not touch the buffer, that commit replaces the selection,
 * and that cancel (Esc) leaves both the text and the selection alone. */
static int xie_smoke_ime_selection(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    static const WCHAR pinyin[] = {L's', L'h', L'i', L'j', L'i', L'e'};
    static const WCHAR han[] = {0x4E16, 0x754C}; /* 世界 */
    static const char expected[] = "hello \xE4\xB8\x96\xE7\x95\x8C";

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, "hello world", 11);
    xie_ed_viewport(&ed, 800.0f, 600.0f);

    /* Forward selection: "world", caret at its end. */
    ed.anchor = 6;
    ed.caret = 11;
    if (xie_ed_sel_rects_for_view(&ed) <= 0) rc = 1;

    xie_ed_ime_start(&ed);
    xie_ed_ime_compose(&ed, pinyin, 6);
    if (!xie_ed_composing(&ed)) rc = 2;
    if (!ed_is(&ed, "hello world")) rc = 3;          /* composition is not in the buffer */
    if (xie_ed_sel_rects_for_view(&ed) <= 0) rc = 4; /* still visible while composing */

    xie_ed_ime_result(&ed, han, 2);
    if (xie_ed_composing(&ed)) rc = 5;
    if (!ed_is(&ed, expected)) rc = 6;               /* commit replaced the selection */
    if (xie_ed_sel_rects_for_view(&ed) != 0) rc = 7; /* and the selection is gone */

    /* Backward selection: the composition sits at the start of the selection. */
    xie_ed_set_text(&ed, "hello world", 11);
    ed.anchor = 11;
    ed.caret = 6;
    xie_ed_ime_start(&ed);
    xie_ed_ime_compose(&ed, pinyin, 6);
    if (xie_ed_sel_rects_for_view(&ed) <= 0) rc = 8;

    xie_ed_ime_compose(&ed, NULL, 0); /* Esc */
    if (xie_ed_composing(&ed)) rc = 9;
    if (!ed_is(&ed, "hello world")) rc = 10;          /* cancel leaves the text */
    if (xie_ed_sel_rects_for_view(&ed) <= 0) rc = 11; /* and the selection */

    xie_ed_free(&ed);
    if (rc) printf("ime-selection smoke: check %d failed\n", rc);
    return rc;
}

/* The clipboard is process-global. Save what is there so a local check.ps1 does
 * not eat the developer's text, and skip the test entirely when the clipboard
 * holds a non-text format (our copy would EmptyClipboard and destroy it). */
typedef struct {
    int available; /* the clipboard could be opened */
    int text_only; /* no non-text formats present */
    WCHAR *text;   /* copy of the previous CF_UNICODETEXT, NULL = none */
    size_t len;
} clipboard_guard;

static int clip_save(clipboard_guard *g)
{
    memset(g, 0, sizeof(*g));
    if (!OpenClipboard(NULL)) return 0;

    g->text_only = 1;
    for (UINT f = EnumClipboardFormats(0); f != 0; f = EnumClipboardFormats(f)) {
        if (f != CF_UNICODETEXT && f != CF_TEXT && f != CF_OEMTEXT && f != CF_LOCALE) {
            g->text_only = 0;
        }
    }

    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const WCHAR *src = (const WCHAR *)GlobalLock(h);
        if (src) {
            size_t n = wcslen(src);
            g->text = (WCHAR *)malloc((n + 1) * sizeof(WCHAR));
            if (g->text) {
                memcpy(g->text, src, (n + 1) * sizeof(WCHAR));
                g->len = n;
            }
            GlobalUnlock(h);
        }
    }

    CloseClipboard();
    g->available = 1;
    return 1;
}

static void clip_restore(const clipboard_guard *g)
{
    if (!g->available || !OpenClipboard(NULL)) return;

    EmptyClipboard();
    if (g->text) {
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (g->len + 1) * sizeof(WCHAR));
        if (mem) {
            WCHAR *dst = (WCHAR *)GlobalLock(mem);
            if (dst) {
                memcpy(dst, g->text, (g->len + 1) * sizeof(WCHAR));
                GlobalUnlock(mem);
                if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
            } else {
                GlobalFree(mem);
            }
        }
    }
    CloseClipboard();
}

static void clip_free(clipboard_guard *g)
{
    free(g->text);
    memset(g, 0, sizeof(*g));
}

/* Low integrity (the workspace-built exe) cannot open a clipboard owned by a
 * Medium process; a busy clipboard is environment, not a product failure. */
static int clip_has_text(void)
{
    if (!OpenClipboard(NULL)) return 0;
    int has =
        IsClipboardFormatAvailable(CF_UNICODETEXT) != 0 && GetClipboardData(CF_UNICODETEXT) != NULL;
    CloseClipboard();
    return has;
}

/* A paste can lose a race with the clipboard owner (or integrity boundary) on
 * a single attempt; retry a few times before calling it a product failure.
 * Returns 1 pasted, 0 clipboard inaccessible, -1 still wrong after retries. */
static int smoke_paste(xie_editor *ed, const char *expected)
{
    for (int attempt = 0; attempt < 6; attempt++) {
        if (attempt) Sleep(2);
        if (!clip_has_text()) return 0;
        xie_ed_key(ed, 'V', 1, 0);
        if (ed_is(ed, expected)) return 1;
    }
    return -1;
}

/* Clipboard round-trip through the same keys the window uses: Ctrl+C, Ctrl+X,
 * Ctrl+V, with Chinese and an emoji, and paste over a selection. Restores the
 * previous clipboard text afterwards. */
static int xie_smoke_clipboard(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    clipboard_guard guard;
    if (!clip_save(&guard)) {
        printf("clipboard smoke: skipped (clipboard busy)\n");
        return 0;
    }
    if (!guard.text_only) {
        printf("clipboard smoke: skipped (non-text clipboard)\n");
        clip_free(&guard);
        return 0;
    }

    static const char clip_text[] = "hello \xE4\xB8\x96\xE7\x95\x8C \xF0\x9F\x98\x80";
    const size_t clip_len = sizeof(clip_text) - 1;

    int rc = 0;
    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_viewport(&ed, 800.0f, 600.0f);

    xie_ed_set_text(&ed, clip_text, clip_len);
    xie_ed_key(&ed, 'A', 1, 0);
    xie_ed_key(&ed, 'C', 1, 0);
    if (!ed_is(&ed, clip_text)) rc = 1; /* copy does not touch the buffer */

    xie_ed_set_text(&ed, "", 0);
    int pasted = smoke_paste(&ed, clip_text);
    if (pasted == 0) goto skip;
    if (pasted < 0) rc = 2; /* Chinese + emoji round-trip */

    xie_ed_set_text(&ed, clip_text, clip_len);
    xie_ed_key(&ed, 'A', 1, 0);
    xie_ed_key(&ed, 'X', 1, 0);
    if (!ed_is(&ed, "")) rc = 3;
    pasted = smoke_paste(&ed, clip_text);
    if (pasted == 0) goto skip;
    if (pasted < 0) rc = 4;

    char expected[sizeof(clip_text) + 4];
    snprintf(expected, sizeof(expected), "a%sc", clip_text);
    xie_ed_set_text(&ed, "abc", 3);
    ed.anchor = 1;
    ed.caret = 2;
    pasted = smoke_paste(&ed, expected);
    if (pasted == 0) goto skip;
    if (pasted < 0) rc = 5; /* paste replaces the selection */

    xie_ed_free(&ed);
    clip_restore(&guard);
    clip_free(&guard);
    if (rc) printf("clipboard smoke: check %d failed\n", rc);
    return rc;

skip:
    printf("clipboard smoke: skipped (clipboard inaccessible)\n");
    xie_ed_free(&ed);
    clip_restore(&guard);
    clip_free(&guard);
    return 0;
}

/* The window's key handling, not just the editor's: WM_CREATE builds the real
 * devices and editor, then WM_CHAR and WM_KEYDOWN are sent the way the message
 * loop would. This is the only place the modifier decoding and the app_sync
 * wiring are exercised (Ctrl+Z, Ctrl+Y, Ctrl+Shift+Z; Ctrl+Shift+Y is not a
 * binding). It owns the device lifetime: WM_DESTROY releases them. */
static int xie_smoke_window_keys(void)
{
    int rc = 0;
    HINSTANCE inst = GetModuleHandleW(NULL);

    if (!app_register_class(inst) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 1;

    HWND hwnd = CreateWindowExW(0, XIE_CLASS_NAME, L"xie-smoke", WS_POPUP, 0, 0, 900, 620, NULL,
                                NULL, inst, NULL);
    if (!hwnd) return 2;

    xie_ed_viewport(&g.ed, 800.0f, 600.0f);
    xie_ed_set_text(&g.ed, "", 0);

    /* WM_CHAR is how typing arrives; control codes are filtered there. */
    SendMessageW(hwnd, WM_CHAR, 'a', 1);
    SendMessageW(hwnd, WM_CHAR, 'b', 1);
    SendMessageW(hwnd, WM_CHAR, 'c', 1);
    if (!ed_is(&g.ed, "abc")) rc = 3;
    SendMessageW(hwnd, WM_CHAR, 0x01, 1); /* Ctrl+A control code, not text */
    if (!ed_is(&g.ed, "abc")) rc = 4;

    /* The WndProc reads the modifiers with GetKeyState; SetKeyboardState sets
     * this thread's state, and SendMessage runs the procedure synchronously. */
    BYTE keys[256];
    memset(keys, 0, sizeof(keys));
    keys[VK_CONTROL] = 0x80;
    SetKeyboardState(keys);

    SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
    if (!ed_is(&g.ed, "")) rc = 5;

    SendMessageW(hwnd, WM_KEYDOWN, 'Y', 0);
    if (!ed_is(&g.ed, "abc")) rc = 6;

    SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
    keys[VK_SHIFT] = 0x80;
    SetKeyboardState(keys);
    SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
    if (!ed_is(&g.ed, "abc")) rc = 7;

    /* Ctrl+Shift+Y is not one of the ticket's bindings. */
    keys[VK_SHIFT] = 0;
    SetKeyboardState(keys);
    SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
    if (!ed_is(&g.ed, "")) rc = 8;
    keys[VK_SHIFT] = 0x80;
    SetKeyboardState(keys);
    SendMessageW(hwnd, WM_KEYDOWN, 'Y', 0);
    if (!ed_is(&g.ed, "")) rc = 9;

    /* Ctrl+E switches the middle area to the preview. The preview is read-only
     * (a typed character changes nothing), the wheel scrolls it, and toggling
     * back carries that scroll position to the source view (ticket #7). */
    static const char preview_doc[] = "# title\n"
                                      "\n"
                                      "line one\n"
                                      "line two\n"
                                      "\n"
                                      "- item\n"
                                      "\n"
                                      "> quote\n"
                                      "\n"
                                      "```\n"
                                      "code\n"
                                      "```\n"
                                      "\n"
                                      "tail\n";
    xie_ed_set_text(&g.ed, preview_doc, sizeof(preview_doc) - 1);
    xie_ed_viewport(&g.ed, 600.0f, 150.0f);
    xie_pv_viewport(&g.pv, 600.0f, 150.0f);
    g.preview_on = 0;

    keys[VK_CONTROL] = 0x80;
    keys[VK_SHIFT] = 0;
    SetKeyboardState(keys);
    SendMessageW(hwnd, WM_KEYDOWN, 'E', 0);
    if (!g.preview_on) rc = 10;
    size_t models_built = g.pv.model_builds;
    if (models_built == 0) rc = 15; /* the first toggle must build the model */

    size_t before_len = g.ed.buf.len;
    SendMessageW(hwnd, WM_CHAR, 'x', 1);
    if (g.ed.buf.len != before_len) rc = 11;

    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(-WHEEL_DELTA)), 0);
    if (!(xie_pv_scroll(&g.pv) > 0.0f)) rc = 12;

    SendMessageW(hwnd, WM_KEYDOWN, 'E', 0);
    if (g.preview_on) rc = 13;
    if (!(g.ed.scroll > 0.0f)) rc = 14;

    /* Toggling with unchanged text reuses the display model: a second Ctrl+E
     * must not rebuild it (the toggle stays one frame). */
    SendMessageW(hwnd, WM_KEYDOWN, 'E', 0);
    SendMessageW(hwnd, WM_KEYDOWN, 'E', 0);
    if (g.preview_on) rc = 16;
    if (g.pv.model_builds != models_built) rc = 17;

    memset(keys, 0, sizeof(keys));
    SetKeyboardState(keys);

    DestroyWindow(hwnd);
    g.hwnd = NULL;

    if (rc) printf("window-keys smoke: check %d failed\n", rc);
    return rc;
}

/* Ticket #9: the two things the window remembers across a restart. Runs on a
 * real (hidden) window so it exercises the paths the window uses: the File
 * menu drives WM_COMMAND, and the geometry goes through SetWindowPos /
 * GetWindowPlacement, not a copy of their arithmetic. */
static int xie_smoke_window_state(void)
{
    int rc = 0;
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!app_register_class(inst) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 1;

    WCHAR doc[MAX_PATH];
    if (app_scratch_path(doc, MAX_PATH, L"xie-smoke-recent.md") != 0) return 2;
    if (smoke_put(doc, "# recent\n", 9) != 0) return 2;

    xie_settings_free(&g.settings);
    xie_settings_init(&g.settings);

    HWND hwnd = CreateWindowExW(0, XIE_CLASS_NAME, L"xie-smoke-state", WS_OVERLAPPEDWINDOW, 120, 80,
                                900, 620, NULL, NULL, inst, NULL);
    if (!hwnd) return 3;

    /* Geometry round trip: apply a saved rect, then save the moved one. */
    if (xie_settings_set_window(&g.settings, 77, 33, 640, 480, 0) != 0) rc = 4;
    app_restore_geometry(hwnd);
    RECT got;
    GetWindowRect(hwnd, &got);
    if (got.left != 77 || got.top != 33 || got.right - got.left != 640 ||
        got.bottom - got.top != 480)
        rc = 5;

    SetWindowPos(hwnd, NULL, 200, 150, 700, 500, SWP_NOZORDER | SWP_NOACTIVATE);
    app_save_geometry(hwnd);
    if (g.settings.win_left != 200 || g.settings.win_top != 150 || g.settings.win_width != 700 ||
        g.settings.win_height != 500 || g.settings.win_maximized != 0)
        rc = 6;

    /* Both branches of the placement mapping: a hidden window cannot be made
     * to report SW_SHOWMAXIMIZED without being shown, so the mapping is the
     * seam. A helper that hard-coded "not maximized" fails check 17. */
    WINDOWPLACEMENT wp;
    ZeroMemory(&wp, sizeof(wp));
    wp.length = sizeof(wp);
    wp.rcNormalPosition.left = 10;
    wp.rcNormalPosition.top = 20;
    wp.rcNormalPosition.right = 1010;
    wp.rcNormalPosition.bottom = 720;
    RECT normal;
    int maximized = 0;
    app_geometry_from_placement(&wp, &normal, &maximized);
    if (maximized || normal.left != 10 || normal.right != 1010 || normal.bottom != 720) rc = 16;
    wp.showCmd = SW_SHOWMAXIMIZED;
    app_geometry_from_placement(&wp, &normal, &maximized);
    if (!maximized || normal.left != 10) rc = 17;

    /* A profile from another machine (or a removed second screen) can point
     * off-screen: the clamp must bring the rect onto a real work area and
     * enforce the minimum size. This is the ADR-0015 "window stays reachable"
     * promise. */
    RECT off = {100000, 100000, 100640, 100480};
    app_clamp_window_rect(&off);
    HMONITOR mon = MonitorFromRect(&off, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi) || off.left < mi.rcWork.left ||
        off.top < mi.rcWork.top || off.right > mi.rcWork.right || off.bottom > mi.rcWork.bottom) {
        rc = 18;
    }
    RECT tiny = {10, 10, 20, 20};
    app_clamp_window_rect(&tiny);
    if (tiny.right - tiny.left < 480 || tiny.bottom - tiny.top < 320) rc = 19;

    /* A recent file is one menu entry, and its command opens the document. */
    if (xie_settings_add_recent(&g.settings, doc) != 0) rc = 7;
    app_menu_refresh(hwnd);
    HMENU bar = GetMenu(hwnd);
    if (!bar || GetMenuItemCount(bar) != 1) rc = 8;
    HMENU file = bar ? GetSubMenu(bar, 0) : NULL;
    if (!file) rc = 9;
    /* 打开…, 最近文件, separator, 保存, 另存为…, separator, 退出 */
    HMENU recent = file ? GetSubMenu(file, 1) : NULL;
    /* One file, separator, 清除最近文件. */
    if (!recent || GetMenuItemCount(recent) != 3) rc = 10;
    UINT id = recent ? GetMenuItemID(recent, 0) : 0;
    if (id < XIE_CMD_RECENT_BASE) rc = 11;

    SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
    if (!g.doc.path || _wcsicmp(g.doc.path, doc) != 0) rc = 12;
    if (!ed_is(&g.ed, "# recent\n")) rc = 13;

    /* Reopening the remembered file must not duplicate it in the list. */
    if (g.settings.nrecent != 1) rc = 14;

    /* 清除最近文件 is the list's other command; it must empty it. */
    SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(XIE_CMD_RECENT_CLEAR, 0), 0);
    if (g.settings.nrecent != 0) rc = 15;

    DestroyWindow(hwnd);
    g.hwnd = NULL;
    DeleteFileW(doc);
    if (rc) printf("window-state smoke: check %d failed\n", rc);
    return rc;
}

/* Slice 1 of soft wrap (ADR-0010): measure visual lines without changing what
 * the renderer does. A short line is proven by the fit bound; a 2000-char line
 * uses the wrap format; the Fenwick index maps visual lines back to logical
 * lines and survives a width change and an undo. */
static int xie_smoke_wrap_model(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    const size_t long_len = 2000;
    const size_t text_len = 6 + long_len + 1 + 5; /* "short\n" + long + "\nshort" */
    char *text = (char *)malloc(text_len);
    if (!text) return 1;
    memcpy(text, "short\n", 6);
    memset(text + 6, 'a', long_len);
    text[6 + long_len] = '\n';
    memcpy(text + 7 + long_len, "short", 5);

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, text, text_len);
    free(text);
    xie_ed_viewport(&ed, 200.0f, 600.0f);

    int n1 = xie_ed_visual_measure(&ed, 1);
    if (n1 <= 1) rc = 2; /* 2000 chars at 200 DIPs must wrap */
    if (xie_ed_visual_measure(&ed, 0) != 1) rc = 3;
    if (xie_ed_visual_measure(&ed, 2) != 1) rc = 4;
    if (xie_ed_visual_before(&ed, 2) != 1 + n1) rc = 5;
    if (xie_ed_visual_line_of(&ed, 1 + n1) != 2) rc = 6;
    if (xie_ed_visual_line_of(&ed, n1) != 1) rc = 7;

    /* Narrower viewport: re-wrap, and the caret is still the same byte. */
    ed.caret = ed.anchor = 6 + long_len;
    size_t caret = ed.caret;
    xie_ed_viewport(&ed, 100.0f, 600.0f);
    int n2 = xie_ed_visual_measure(&ed, 1);
    if (n2 < n1) rc = 8;
    if (ed.caret != caret) rc = 9;
    if (xie_ed_visual_before(&ed, 2) != 1 + n2) rc = 10;

    /* An edit invalidates the line's count; undo restores text and count. */
    xie_ed_char(&ed, L'b');
    if (xie_ed_visual_measure(&ed, 1) <= 0) rc = 11;
    if (!xie_ed_undo(&ed)) rc = 12;
    int n3 = xie_ed_visual_measure(&ed, 1);
    if (n3 != n2) rc = 13;
    if (xie_ed_visual_before(&ed, 2) != 1 + n3) rc = 14;

    xie_ed_free(&ed);
    if (rc) printf("wrap-model smoke: check %d failed\n", rc);
    return rc;
}

/* Slice 2 acceptance: click, up/down, resize and undo on a 2000-char wrapped
 * paragraph. The layout is the only source of truth for x positions, so the
 * click test round-trips: put the caret at a byte, read its (x, y), click one
 * pixel to its right on the same visual line, and expect that byte back. */
static int xie_smoke_soft_wrap(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    const size_t n = 2000;
    char *text = (char *)malloc(n + 1);
    if (!text) return 1;
    memset(text, 'a', n);
    text[n] = 0;

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, text, n);
    xie_ed_viewport(&ed, 200.0f, 600.0f);

    int nvis = xie_ed_visual_measure(&ed, 0);
    if (nvis <= 1) rc = 2;

    /* AC1: click on each wrapped visual line lands on the same byte. */
    static const size_t offsets[] = {0, 1, 50, 137, 400, 999, 1500, 1999, 2000};
    for (size_t k = 0; k < sizeof(offsets) / sizeof(offsets[0]) && rc == 0; k++) {
        ed.caret = ed.anchor = offsets[k];
        float cx = 0.0f, cy = 0.0f, ch = 0.0f;
        xie_ed_caret_metrics(&ed, &cx, &cy, &ch);
        xie_ed_click(&ed, cx + 1.0f, cy - ed.scroll + ch * 0.5f, 0.0f, 0.0f, 0);
        if (ed.caret != offsets[k]) {
            printf("wrap click: offset %zu -> %zu (x=%.1f y=%.1f h=%.1f scroll=%.1f)\n", offsets[k],
                   ed.caret, cx, cy, ch, ed.scroll);
            rc = 3;
        }
    }

    /* AC2: down/up move one visual line and keep the column. */
    ed.caret = ed.anchor = 100;
    ed.pref_x = -1.0f;
    float x0 = 0.0f, y0 = 0.0f, h0 = 0.0f;
    xie_ed_caret_metrics(&ed, &x0, &y0, &h0);
    xie_ed_key(&ed, VK_DOWN, 0, 0);
    float x1 = 0.0f, y1 = 0.0f, h1 = 0.0f;
    xie_ed_caret_metrics(&ed, &x1, &y1, &h1);
    if (y1 < y0 + ed.line_h * 0.5f) rc = 4;
    if (x1 < x0 - 2.0f || x1 > x0 + 2.0f) rc = 5;
    xie_ed_key(&ed, VK_UP, 0, 0);
    float x2 = 0.0f, y2 = 0.0f, h2 = 0.0f;
    xie_ed_caret_metrics(&ed, &x2, &y2, &h2);
    if (y2 < y0 - 0.5f || y2 > y0 + 0.5f) rc = 6;

    /* AC3: a resize rewraps; the caret stays on the same byte. */
    ed.caret = ed.anchor = 1234;
    size_t keep = ed.caret;
    int before = xie_ed_visual_measure(&ed, 0);
    xie_ed_viewport(&ed, 100.0f, 600.0f);
    if (ed.caret != keep) rc = 7;
    int after = xie_ed_visual_measure(&ed, 0);
    if (after < before) rc = 8;

    /* AC4: an edit and its undo do not break the visual-line cache. */
    xie_ed_viewport(&ed, 200.0f, 600.0f);
    int base = xie_ed_visual_measure(&ed, 0);
    ed.caret = ed.anchor = n - 1;
    xie_ed_char(&ed, L'b');
    if (!xie_ed_undo(&ed)) rc = 9;
    if (!ed_is(&ed, text)) rc = 10;

    /* Redo restores the edited line, and a second undo restores the cache. */
    if (!xie_ed_redo(&ed)) rc = 11;
    size_t redo_len = 0;
    const char *redo_text = xie_ed_text(&ed, &redo_len);
    if (redo_len != n + 1 || redo_text[n - 1] != 'b') rc = 12;
    if (!xie_ed_undo(&ed)) rc = 13;
    if (!ed_is(&ed, text)) rc = 14;
    if (xie_ed_visual_measure(&ed, 0) != base) rc = 15;

    xie_ed_free(&ed);
    free(text);
    if (rc) printf("soft-wrap smoke: check %d failed\n", rc);
    return rc;
}

/* Slice 3: the index must not trust an estimate for a long line above the
 * viewport. Scroll into the line's real extent, prepare, and check that the
 * line is measured, the following line is where its visual count says, and a
 * click there lands on it. Also: wrapped selection has one rect per visual
 * line, and a composition on a wrapped line keeps the buffer clean. */
static int xie_smoke_wrap_scroll(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    const size_t n = 2000;
    const size_t total = n + 1 + 5; /* 2000 a's + "\nshort" */
    char *text = (char *)malloc(total + 1);
    if (!text) return 1;
    memset(text, 'a', n);
    text[n] = '\n';
    memcpy(text + n + 1, "short", 5);
    text[total] = 0;

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, text, total);
    xie_ed_viewport(&ed, 200.0f, 600.0f);

    /* 1700 DIPs is inside the long line's real extent; the estimate alone
     * would map it to the following line. */
    ed.scroll = 1700.0f;
    xie_ed_prepare_view(&ed);
    if (ed.lines[0].lay == NULL) rc = 2;
    int nvis0 = ed.lines[0].nvis;
    if (nvis0 <= 1) rc = 3;

    ed.caret = ed.anchor = n + 1;
    float x = 0.0f, y = 0.0f, h = 0.0f;
    xie_ed_caret_metrics(&ed, &x, &y, &h);
    float want = (float)nvis0 * ed.line_h;
    /* The caret's py carries DWrite's first-line offset (a couple of DIPs),
     * so assert it is on the line's first visual row, not exactly at its top. */
    if (y < want - 0.5f || y >= want + ed.line_h) {
        printf("wrap-scroll: y=%.1f want=%.1f nvis0=%d before=%d scroll=%.1f\n", y, want, nvis0,
               xie_ed_visual_before(&ed, 1), ed.scroll);
        rc = 4;
    }

    xie_ed_click(&ed, 1.0f, y - ed.scroll + h * 0.5f, 0.0f, 0.0f, 0);
    if (ed.caret < n + 1 || ed.caret > total) rc = 5;

    /* Composition on the wrapped line: the buffer is untouched until commit. */
    ed.caret = ed.anchor = 1000;
    xie_ed_ime_start(&ed);
    static const WCHAR pinyin[] = {L'n', L'i', L'h', L'a', L'o'};
    xie_ed_ime_compose(&ed, pinyin, 5);
    if (!xie_ed_composing(&ed)) rc = 6;
    if (!ed_is(&ed, text)) rc = 7;
    float cx = 0.0f, cy = 0.0f, ch = 0.0f;
    xie_ed_caret_metrics(&ed, &cx, &cy, &ch);
    if (cy < 0.0f) rc = 8;
    xie_ed_ime_compose(&ed, NULL, 0);
    if (xie_ed_composing(&ed)) rc = 9;

    /* A whole-line selection returns one rect per visual line. */
    xie_ed_set_text(&ed, text, n);
    xie_ed_viewport(&ed, 200.0f, 600.0f);
    ed.anchor = 0;
    ed.caret = n;
    ed.scroll = 0.0f;
    xie_ed_prepare_view(&ed);
    int nvis = xie_ed_visual_measure(&ed, 0);
    if (xie_ed_sel_rects_for_view(&ed) != nvis) rc = 10;

    xie_ed_free(&ed);
    free(text);
    if (rc) printf("wrap-scroll smoke: check %d failed\n", rc);
    return rc;
}

/* Structural styling (#6): a line's font follows the block it belongs to, and
 * is re-resolved when a block changes around a line whose own bytes did not
 * change (a fence above it turning into a paragraph). */
static int xie_smoke_text_styles(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;

    static const char doc[] = "# h1\n"
                              "### h3\n"
                              "plain\n"
                              "```\n"
                              "code\n"
                              "```\n"
                              "> quote\n"
                              "- item\n";
    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, doc, sizeof(doc) - 1);
    xie_ed_viewport(&ed, 600.0f, 600.0f);
    xie_ed_prepare_view(&ed);

    if (rc == 0 && xie_ed_line_style(&ed, 0) != XIE_STYLE_H1) rc = 2;
    if (rc == 0 && xie_ed_line_style(&ed, 1) != XIE_STYLE_H3) rc = 3;
    if (rc == 0 && xie_ed_line_style(&ed, 2) != XIE_STYLE_BODY) rc = 4;
    if (rc == 0 && xie_ed_line_style(&ed, 3) != XIE_STYLE_CODE) rc = 5; /* the fence line */
    if (rc == 0 && xie_ed_line_style(&ed, 4) != XIE_STYLE_CODE) rc = 6;
    if (rc == 0 && xie_ed_line_style(&ed, 6) != XIE_STYLE_BODY) rc = 7; /* quote: bar */
    if (rc == 0 && xie_ed_line_style(&ed, 7) != XIE_STYLE_BODY) rc = 8; /* list: marker */

    /* Same line bytes, different block above: paint must rebuild the layout in
     * the new style. The font size is read back from the cached layout, so this
     * holds the paint path (prepare_view) to the rebuild; the xie_ed_line_style
     * seam would restyle on its own and hide a paint that does not. */
    static const char fenced[] = "```\ntext\n```\n";
    xie_ed_set_text(&ed, fenced, sizeof(fenced) - 1);
    xie_ed_viewport(&ed, 600.0f, 600.0f);
    xie_ed_prepare_view(&ed);
    float code_size = xie_ed_line_font_size(&ed, 1);
    if (rc == 0 && (code_size <= 0.0f || code_size >= 15.0f)) rc = 9;

    /* Replace the opening fence with "a": line 1 keeps every byte, so its
     * layout is still the code one until the next paint. */
    ed.caret = ed.anchor = 0;
    for (int k = 0; k < 3; k++) xie_ed_key(&ed, VK_RIGHT, 0, 1);
    xie_ed_char(&ed, L'a');
    if (rc == 0 && !ed_is(&ed, "a\ntext\n```\n")) rc = 10;
    float kept = xie_ed_line_font_size(&ed, 1);
    if (rc == 0 && (kept < code_size - 0.1f || kept > code_size + 0.1f)) rc = 11;

    xie_ed_prepare_view(&ed);
    float body_size = xie_ed_line_font_size(&ed, 1);
    if (rc == 0 && (body_size < 14.9f || body_size > 15.1f)) {
        printf("text-styles: body size %.2f after the restyle\n", body_size);
        rc = 12;
    }
    if (rc == 0 && xie_ed_line_style(&ed, 1) != XIE_STYLE_BODY) rc = 13;

    /* Every heading level is larger than the body, and the levels descend: H6
     * must not fall back to the body size (or below it). The sizes come from
     * the layouts DWrite built, so a bookkeeping-only style table cannot pass. */
    static const char heads[] = "# a\n## a\n### a\n#### a\n##### a\n###### a\nbody\n";
    xie_ed_set_text(&ed, heads, sizeof(heads) - 1);
    xie_ed_viewport(&ed, 600.0f, 600.0f);
    xie_ed_prepare_view(&ed);
    float plain_size = xie_ed_line_font_size(&ed, 6);
    if (rc == 0 && (plain_size < 14.9f || plain_size > 15.1f)) rc = 14;
    float prev_size = 1e9f;
    for (int k = 0; rc == 0 && k < 6; k++) {
        float size = xie_ed_line_font_size(&ed, (size_t)k);
        if (size <= plain_size + 0.1f) {
            printf("text-styles: heading %d size %.2f, body %.2f\n", k + 1, size, plain_size);
            rc = 15;
        } else if (size >= prev_size) {
            printf("text-styles: heading %d size %.2f not below %.2f\n", k + 1, size, prev_size);
            rc = 16;
        }
        prev_size = size;
    }

    /* Opening one screenful of a code-heavy document must not lay out all of
     * it: styling is applied to the visible range, not to the document. */
    const size_t n_code = 200;
    size_t cap = 4 + n_code * 7 + 4 + 1;
    char *many = (char *)malloc(cap);
    if (rc == 0 && !many) {
        rc = 17;
    } else if (rc == 0) {
        size_t n = 0;
        memcpy(many + n, "```\n", 4);
        n += 4;
        for (size_t i = 0; i < n_code; i++) {
            memcpy(many + n, "x = 1;\n", 7);
            n += 7;
        }
        memcpy(many + n, "```\n", 4);
        n += 4;

        xie_ed_set_text(&ed, many, n);
        xie_ed_viewport(&ed, 600.0f, 300.0f);
        xie_ed_reset_lines_rebuilt(&ed);
        xie_ed_prepare_view(&ed);
        /* 300 DIPs hold 12 visual lines; the settle walk adds one or two. A
         * whole-document pass would be 202. */
        if (xie_ed_lines_rebuilt(&ed) > 20) {
            printf("text-styles: prepare built %zu layouts\n", xie_ed_lines_rebuilt(&ed));
            rc = 18;
        }
    }
    free(many);

    xie_ed_free(&ed);
    if (rc) printf("text-styles smoke: check %d failed\n", rc);
    return rc;
}

/* Ticket #6 acceptance criteria 1 and 2: the block kinds are visually
 * distinguishable, and scrolling does not separate a decoration from its
 * block. The probe paints into an offscreen target and samples pixels at
 * coordinates computed from the line grid alone (logical line i occupies
 * [i*line_h, (i+1)*line_h) because every line here is short), so a decoration
 * drawn for the wrong line disagrees with the samples. */
static int xie_smoke_style_pixels(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    const UINT32 W = 600, H = 400;
    const float ox = XIE_TEXT_X, oy = XIE_TEXT_Y;

    /* Line 2 is code, 5 a thematic break, 7 a quote, 9 a list item. */
    static const char doc[] = "para\n"
                              "```\n"
                              "code\n"
                              "```\n"
                              "\n"
                              "---\n"
                              "\n"
                              "> quote\n"
                              "\n"
                              "- item\n";

    offscreen off;
    if (app_offscreen_new(W, H, &off) != 0) {
        app_offscreen_free(&off); /* a partial target: the bitmap may exist */
        return 2;
    }

    xie_palette pal;
    app_make_palette(off.rt, &pal);

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, doc, sizeof(doc) - 1);
    xie_ed_viewport(&ed, (float)W - ox, (float)H - oy);
    ed.caret = ed.anchor = sizeof(doc) - 1; /* caret away from every probe cell */

    /* 0 = aligned, 7.5 = fractional and not a line multiple, 13 = scrolled. */
    static const float k_scroll[] = {0.0f, 7.5f, 13.0f};
    for (size_t s = 0; s < sizeof(k_scroll) / sizeof(k_scroll[0]) && rc == 0; s++) {
        const float scroll = k_scroll[s];
        ed.scroll = scroll;

        ID2D1RenderTarget_BeginDraw(off.rt);
        ID2D1RenderTarget_Clear(off.rt, &k_bg);
        xie_ed_paint(&ed, off.rt, &pal, ox, oy);
        ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

        const float lh = ed.line_h;
        const int code_top = (int)(oy + lh - scroll);
        const int code_mid = (int)(oy + 2.5f * lh - scroll);
        const int below_fence = (int)(oy + 4.5f * lh - scroll);
        BYTE px[4];

        /* Code background covers its three lines and stops at both neighbours. */
        if (app_pixel(off.bmp, 500, code_mid, px) != 0 || !app_pixel_is(px, &k_code_bg)) rc = 3;
        if (app_pixel(off.bmp, 500, code_top + 3, px) != 0 || !app_pixel_is(px, &k_code_bg)) rc = 4;
        if (app_pixel(off.bmp, 500, code_top - 3, px) != 0 || !app_pixel_is(px, &k_bg)) rc = 5;
        if (app_pixel(off.bmp, 500, below_fence, px) != 0 || !app_pixel_is(px, &k_bg)) rc = 6;

        /* Quote bar sits in the gutter, on the quote line only. */
        const int quote_mid = (int)(oy + 7.5f * lh - scroll);
        const int above_quote = (int)(oy + 6.5f * lh - scroll);
        if (app_pixel(off.bmp, (int)ox - 12, quote_mid, px) != 0 || !app_pixel_is(px, &k_muted))
            rc = 7;
        if (app_pixel(off.bmp, (int)ox - 4, quote_mid, px) != 0 || !app_pixel_is(px, &k_bg)) rc = 8;
        if (app_pixel(off.bmp, (int)ox - 12, above_quote, px) != 0 || !app_pixel_is(px, &k_bg))
            rc = 9;

        /* Thematic break: a thin rule on its line, background around it. */
        const int hr_mid = (int)(oy + 5.5f * lh - scroll);
        if (app_pixel(off.bmp, 500, hr_mid, px) != 0 || !app_pixel_is(px, &k_rule)) rc = 10;
        if (app_pixel(off.bmp, 500, hr_mid - 8, px) != 0 || !app_pixel_is(px, &k_bg)) rc = 11;

        /* The list marker is accent-coloured; body text would be grey, where
         * the blue channel does not exceed red by this margin. */
        const int list_mid = (int)(oy + 9.5f * lh - scroll);
        int accent = 0;
        for (int y = list_mid - 10; y <= list_mid + 6 && !accent; y++) {
            for (int x = (int)ox + 1; x <= (int)ox + 12; x++) {
                if (app_pixel(off.bmp, x, y, px) != 0) continue;
                if ((int)px[0] - (int)px[2] > 60) accent = 1;
            }
        }
        if (!accent) rc = 12;
    }

    /* A wrapped code line at the end of its block: the background must span
     * every visual row of the line, not one row per logical line. The fence is
     * left unclosed so the long line is the block's last logical line (a
     * closing fence would make the bottom row short, hiding the bug); if the
     * decoration height ignored the visual count, the tail of the wrapped line
     * would sit on the page background. */
    if (rc == 0) {
        static const size_t n_long = 200;
        const size_t cap = 4 + n_long;
        char *text = (char *)malloc(cap);
        if (!text) {
            rc = 13;
        } else {
            size_t n = 0;
            memcpy(text + n, "```\n", 4);
            n += 4;
            memset(text + n, 'a', n_long);
            n += n_long;

            xie_ed_set_text(&ed, text, n);
            xie_ed_viewport(&ed, 160.0f, 400.0f);
            ed.scroll = 0.0f;
            ed.caret = ed.anchor = 0;
            free(text);

            ID2D1RenderTarget_BeginDraw(off.rt);
            ID2D1RenderTarget_Clear(off.rt, &k_bg);
            xie_ed_paint(&ed, off.rt, &pal, ox, oy);
            ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

            /* Rows: the fence (1), then the long line's visual rows. */
            int nvis = xie_ed_visual_measure(&ed, 1);
            int last_row = (int)(oy + (float)(nvis + 1) * ed.line_h - ed.line_h * 0.5f);
            int after = (int)(oy + (float)(nvis + 1) * ed.line_h + ed.line_h * 0.5f);
            BYTE px[4];
            if (nvis < 2) rc = 14;
            if (app_pixel(off.bmp, (int)ox + 150, last_row, px) != 0 ||
                !app_pixel_is(px, &k_code_bg))
                rc = 15;
            if (app_pixel(off.bmp, (int)ox + 150, after, px) != 0 || !app_pixel_is(px, &k_bg))
                rc = 16;
        }
    }

    xie_ed_free(&ed);
    app_release_palette(&pal);
    app_offscreen_free(&off);
    if (rc) printf("style-pixels smoke: check %d failed\n", rc);
    return rc;
}

/* Preview (ticket #7): the model is 1:1 with the block table, decorations land
 * on the blocks they belong to, the block anchor round-trips between the two
 * views, and one paint after an edit updates the preview without rebuilding
 * every other block's layout. */
static int xie_smoke_preview(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    const UINT32 W = 600, H = 400;
    const float ox = XIE_TEXT_X, oy = XIE_TEXT_Y;

    /* Block indices: 0 heading, 1 blank, 2 paragraph, 3 blank, 4 quote,
     * 5 blank, 6 task, 7 blank, 8 code, 9 blank, 10 table, 11 blank, 12 hr. */
    static const char doc[] = "# Title\n"
                              "\n"
                              "body text\n"
                              "\n"
                              "> quoted line\n"
                              "\n"
                              "- [ ] todo task\n"
                              "\n"
                              "```\n"
                              "code line\n"
                              "```\n"
                              "\n"
                              "| a | b |\n"
                              "|---|---|\n"
                              "| 1 | 2 |\n"
                              "\n"
                              "---\n";

    offscreen off;
    if (app_offscreen_new(W, H, &off) != 0) {
        app_offscreen_free(&off);
        return 2;
    }
    xie_palette pal;
    app_make_palette(off.rt, &pal);

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, doc, sizeof(doc) - 1);
    xie_ed_viewport(&ed, (float)W - ox * 2.0f, (float)H - oy * 2.0f);

    xie_preview pv;
    xie_pv_init(&pv, &ed, dw);
    xie_pv_viewport(&pv, (float)W - ox * 2.0f, (float)H - oy * 2.0f);

    /* One display block per source block: the anchor index means the same
     * block on both sides. */
    size_t nblocks = xie_ed_block_count(&ed);
    if (nblocks != 13) rc = 3;
    if (xie_pv_block_count(&pv) != nblocks) rc = 4;

    /* Heading rows are laid out in a larger font than body rows. */
    if (xie_pv_row_font_size(&pv, 0, 0) <= xie_pv_row_font_size(&pv, 2, 0)) rc = 5;

    ID2D1RenderTarget_BeginDraw(off.rt);
    ID2D1RenderTarget_Clear(off.rt, &k_bg);
    xie_pv_paint(&pv, off.rt, &pal, ox, oy);
    ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

    BYTE px[4];
    if (rc == 0) {
        /* Quote bar in the gutter, on the quote block only. */
        float qtop = oy + xie_pv_block_top(&pv, 4);
        if (app_pixel(off.bmp, (int)ox - 12, (int)qtop + 4, px) != 0 || !app_pixel_is(px, &k_muted))
            rc = 6;
        if (app_pixel(off.bmp, (int)ox - 12, (int)qtop - 4, px) != 0 || !app_pixel_is(px, &k_bg))
            rc = 7;

        /* Code background covers the code block, not its neighbours. */
        float ctop = oy + xie_pv_block_top(&pv, 8);
        float cbottom = ctop + xie_pv_block_height(&pv, 8);
        if (app_pixel(off.bmp, (int)ox + (int)(pv.content_w * 0.7f), (int)ctop + 3, px) != 0 ||
            !app_pixel_is(px, &k_code_bg))
            rc = 8;
        if (app_pixel(off.bmp, (int)ox + (int)(pv.content_w * 0.7f), (int)cbottom + 3, px) != 0 ||
            !app_pixel_is(px, &k_bg))
            rc = 9;

        /* The task checkbox is accent-coloured; body text is not. */
        float ttop = oy + xie_pv_block_top(&pv, 6);
        float th = xie_pv_block_height(&pv, 6);
        int accent = 0;
        for (int y = (int)ttop; y <= (int)(ttop + th) && !accent; y++) {
            for (int x = (int)ox; x <= (int)ox + 20; x++) {
                if (app_pixel(off.bmp, x, y, px) != 0) continue;
                if ((int)px[0] - (int)px[2] > 60) accent = 1; /* BGR: blue over red */
            }
        }
        if (!accent) rc = 10;

        /* The table draws its top border across the content width. */
        float tbtop = oy + xie_pv_block_top(&pv, 10);
        if (app_pixel(off.bmp, (int)ox + 40, (int)tbtop, px) != 0 || !app_pixel_is(px, &k_rule))
            rc = 11;

        /* Thematic break: a rule at the middle of its block. */
        float htop = oy + xie_pv_block_top(&pv, 12);
        if (app_pixel(off.bmp, (int)ox + 100, (int)htop + 12, px) != 0 ||
            !app_pixel_is(px, &k_rule))
            rc = 12;
    }

    /* Scroll sync: a block anchor set on one side reads back on the other. */
    if (rc == 0) {
        xie_ed_viewport(&ed, (float)W - ox * 2.0f, 150.0f);
        xie_pv_viewport(&pv, (float)W - ox * 2.0f, 150.0f);
        ed.scroll = 100.0f;

        size_t bi = 0, bi2 = 0;
        float frac = 0.0f, frac2 = 0.0f;
        xie_ed_view_anchor(&ed, &bi, &frac);
        xie_pv_set_view_anchor(&pv, bi, frac);
        xie_pv_view_anchor(&pv, &bi2, &frac2);
        if (bi2 != bi) rc = 13;
        float delta = frac2 - frac;
        if (delta < -0.01f || delta > 0.01f) rc = 14;

        xie_ed_set_view_anchor(&ed, bi2, frac2);
        size_t bi3 = 0;
        float frac3 = 0.0f;
        xie_ed_view_anchor(&ed, &bi3, &frac3);
        if (bi3 != bi) rc = 15;
        delta = frac3 - frac;
        if (delta < -0.01f || delta > 0.01f) rc = 16;
    }

    /* One paint after an edit updates the paragraph block, and only that block
     * builds new layouts (all other measured blocks keep their hash). */
    if (rc == 0) {
        ed.scroll = 0.0f;
        xie_pv_set_scroll(&pv, 0.0f);

        size_t start = 0, len = 0;
        xie_ed_line_span(&ed, 2, &start, &len);
        ed.caret = ed.anchor = start;
        xie_ed_char(&ed, L'X');
        xie_ed_reset_lines_rebuilt(&ed);

        xie_pv_reset_layout_builds(&pv);
        ID2D1RenderTarget_BeginDraw(off.rt);
        ID2D1RenderTarget_Clear(off.rt, &k_bg);
        xie_pv_paint(&pv, off.rt, &pal, ox, oy);
        ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

        if (xie_pv_layout_builds(&pv) != 1) rc = 17;

        const xie_display_block *blk = xie_display_ready(&pv.disp, 2);
        if (!blk || blk->nrows != 1 || !blk->rows[0].text ||
            strstr(blk->rows[0].text, "Xbody") == NULL)
            rc = 18;
    }

    /* Anchor stability across measurement: in a document taller than the
     * viewport the blocks below are estimates until the frame measures them.
     * The block at the top must stay the same block after that measurement. */
    if (rc == 0) {
        char longdoc[1400];
        size_t n = 0;
        for (int i = 0; i < 40 && n + 32 < sizeof(longdoc); i++) {
            int wrote = snprintf(longdoc + n, sizeof(longdoc) - n, "paragraph %d\n\n", i);
            if (wrote <= 0) break;
            n += (size_t)wrote;
        }
        xie_ed_set_text(&ed, longdoc, n);
        xie_ed_viewport(&ed, (float)W - ox * 2.0f, 150.0f);
        xie_pv_viewport(&pv, (float)W - ox * 2.0f, 150.0f);

        ed.scroll = 400.0f;
        size_t bi = 0, bi2 = 0, bi3 = 0;
        float frac = 0.0f, frac2 = 0.0f, frac3 = 0.0f;
        xie_ed_view_anchor(&ed, &bi, &frac);
        xie_pv_set_view_anchor(&pv, bi, frac);

        ID2D1RenderTarget_BeginDraw(off.rt);
        ID2D1RenderTarget_Clear(off.rt, &k_bg);
        xie_pv_paint(&pv, off.rt, &pal, ox, oy);
        ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

        xie_pv_view_anchor(&pv, &bi2, &frac2);
        if (bi2 != bi) rc = 19;
        float delta = frac2 - frac;
        if (delta < -0.05f || delta > 0.05f) rc = 20;

        xie_ed_set_view_anchor(&ed, bi2, frac2);
        xie_ed_view_anchor(&ed, &bi3, &frac3);
        if (bi3 != bi) rc = 21;
    }

    xie_pv_free(&pv);
    xie_ed_free(&ed);
    app_release_palette(&pal);
    app_offscreen_free(&off);
    if (rc) printf("preview smoke: check %d failed\n", rc);
    return rc;
}

/* ------------------------------------------------------------ panel smoke */

/* A panel row with exactly this text, or NULL. */
static const xie_panel_row *smoke_panel_row(xie_panels *panels, xie_panel_row_kind kind,
                                            const wchar_t *text)
{
    for (size_t i = 0; i < xie_panels_row_count(panels); i++) {
        const xie_panel_row *row = xie_panels_row_at(panels, i);
        if (row->kind == kind && row->text && wcscmp(row->text, text) == 0) return row;
    }
    return NULL;
}

static size_t smoke_panel_rows_of(xie_panels *panels, xie_panel_row_kind kind)
{
    size_t n = 0;
    for (size_t i = 0; i < xie_panels_row_count(panels); i++) {
        if (xie_panels_row_at(panels, i)->kind == kind) n++;
    }
    return n;
}

static const wchar_t *smoke_panel_row_text(xie_panels *panels, xie_panel_row_kind kind, size_t nth)
{
    for (size_t i = 0; i < xie_panels_row_count(panels); i++) {
        const xie_panel_row *row = xie_panels_row_at(panels, i);
        if (row->kind != kind) continue;
        if (nth == 0) return row->text;
        nth--;
    }
    return NULL;
}

static int smoke_path_ends_with(const wchar_t *path, const wchar_t *suffix)
{
    size_t a = wcslen(path);
    size_t b = wcslen(suffix);
    return a >= b && wcscmp(path + a - b, suffix) == 0;
}

/* Poll the index until the target note lists `want` backlinks (or the safety
 * net expires; real latency is --bench's business). */
static int smoke_panels_wait(xie_panels *panels, const wchar_t *target, size_t want)
{
    ULONGLONG start = GetTickCount64();
    for (;;) {
        if (xie_panels_poll(panels)) xie_panels_set_current(panels, target);
        if (smoke_panel_rows_of(panels, XIE_PANEL_BACKLINK) == want) return 1;
        if (GetTickCount64() - start > XIE_SMOKE_TREE_TIMEOUT) {
            printf("panels smoke: %zu backlinks, want %zu (%llu ms)\n",
                   smoke_panel_rows_of(panels, XIE_PANEL_BACKLINK), want,
                   (unsigned long long)(GetTickCount64() - start));
            return 0;
        }
        Sleep(10);
    }
}

/* Ticket #8's acceptance criteria, on a scratch vault:
 *   - a note referenced from three places lists all three, with the line each
 *     reference sits on;
 *   - two files with the same key are a collision, and every reference to that
 *     key is unresolved;
 *   - two typed characters in Ctrl+P find a note;
 *   - a save and a watcher event update the index without a rescan.
 * Plus one pixel probe per paint path, so a panel that draws nothing fails. */
static int xie_smoke_panels(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    WCHAR root[MAX_PATH];
    if (app_scratch_path(root, MAX_PATH, L"xie-smoke-links") != 0) return 0;
    smoke_rmtree(root);
    if (smoke_mkdir(root) != 0) return 1;

    static const struct {
        const wchar_t *name;
        const char *text;
    } files[] = {
        {L"target.md", "# target\n\nno links here\n"},
        {L"a.md", "one [[target]] two\n"},
        {L"b.md", "see [[target]] here\n"},
        {L"c.md", "[[TARGET]]\n"},
        {L"solo.md", "solo\n"},
        {L"\u5FEB\u6377.md", "short\n"},
        {L"qwerty.md", "q\n"},
        {L"zq.md", "q\n"},
        {L"one\\dup.md", "[[solo]]\n"},
        {L"two\\dup.md", "nothing\n"},
        {L"hub.md", "[[solo]] [[missing]] [[dup]]\n"},
    };

    int rc = 0;
    if (smoke_mkdirs(root, L"one") != 0 || smoke_mkdirs(root, L"two") != 0) rc = 2;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]) && rc == 0; i++) {
        WCHAR path[MAX_PATH];
        if (smoke_join(root, files[i].name, path, MAX_PATH) != 0 ||
            smoke_put(path, files[i].text, strlen(files[i].text)) != 0) {
            rc = 2;
        }
    }

    WCHAR target[MAX_PATH];
    WCHAR hub[MAX_PATH];
    WCHAR dup[MAX_PATH];
    WCHAR a_path[MAX_PATH];
    if (rc == 0) {
        if (smoke_join(root, L"target.md", target, MAX_PATH) != 0 ||
            smoke_join(root, L"hub.md", hub, MAX_PATH) != 0 ||
            smoke_join(root, L"one\\dup.md", dup, MAX_PATH) != 0 ||
            smoke_join(root, L"a.md", a_path, MAX_PATH) != 0) {
            rc = 3;
        }
    }

    xie_panels *panels = NULL;
    if (rc == 0) {
        panels = xie_panels_create(NULL);
        if (!panels) rc = 4;
    }
    if (rc == 0 && xie_panels_load_sync(panels, root) != 0) rc = 5;

    /* --- criterion 1: three references, three context lines ---------------- */
    if (rc == 0) {
        if (!xie_panels_set_current(panels, target)) rc = 10;
    }
    if (rc == 0) {
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u5165\u94FE (3)")) rc = 11;
        if (smoke_panel_rows_of(panels, XIE_PANEL_BACKLINK) != 3) rc = 11;
        const wchar_t *first = smoke_panel_row_text(panels, XIE_PANEL_BACKLINK, 0);
        const wchar_t *second = smoke_panel_row_text(panels, XIE_PANEL_BACKLINK, 1);
        const wchar_t *third = smoke_panel_row_text(panels, XIE_PANEL_BACKLINK, 2);
        if (!first || wcscmp(first, L"a.md") != 0) rc = 12;
        if (!second || wcscmp(second, L"b.md") != 0) rc = 12;
        if (!third || wcscmp(third, L"c.md") != 0) rc = 12;
        /* Each reference's context line, verbatim. */
        if (!smoke_panel_row(panels, XIE_PANEL_DETAIL, L"one [[target]] two")) rc = 13;
        if (!smoke_panel_row(panels, XIE_PANEL_DETAIL, L"see [[target]] here")) rc = 13;
        if (!smoke_panel_row(panels, XIE_PANEL_DETAIL, L"[[TARGET]]")) rc = 13;
        /* The row opens the referencing file at the link, not at byte 0. */
        const xie_panel_row *in_a = smoke_panel_row(panels, XIE_PANEL_BACKLINK, L"a.md");
        if (!in_a || !in_a->rel || wcscmp(in_a->rel, L"a.md") != 0 || in_a->offset != 4) rc = 14;
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u51FA\u94FE (0)")) rc = 15;
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u672A\u89E3\u6790 (0)")) rc = 15;
    }

    /* --- outgoing: one resolved, one absent, one collided ------------------ */
    if (rc == 0 && !xie_panels_set_current(panels, hub)) rc = 20;
    if (rc == 0) {
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u51FA\u94FE (1)")) rc = 21;
        const xie_panel_row *to_solo = smoke_panel_row(panels, XIE_PANEL_OUT, L"\u2192 solo");
        if (!to_solo || !to_solo->rel || wcscmp(to_solo->rel, L"solo.md") != 0) rc = 21;
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u672A\u89E3\u6790 (2)")) rc = 22;
        const xie_panel_row *missing =
            smoke_panel_row(panels, XIE_PANEL_UNRESOLVED, L"\u2192 missing  \u672A\u89E3\u6790");
        if (!missing || missing->offset != 9) rc = 22; /* jumps to the link itself */
        if (!smoke_panel_row(panels, XIE_PANEL_UNRESOLVED,
                             L"\u2192 dup  \u952E\u51B2\u7A81\uFF08"
                             L"2 \u4E2A\u6587\u4EF6\uFF09")) {
            rc = 23;
        }
    }

    /* --- criterion 2: same key in two files is a collision ----------------- */
    if (rc == 0 && !xie_panels_set_current(panels, dup)) rc = 30;
    if (rc == 0) {
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u952E\u51B2\u7A81")) rc = 31;
        if (!smoke_panel_row(panels, XIE_PANEL_WARN, L"dup\uFF1A2 \u4E2A\u6587\u4EF6")) rc = 31;
        if (!smoke_panel_row(panels, XIE_PANEL_WARN, L"one\\dup.md")) rc = 31;
        if (!smoke_panel_row(panels, XIE_PANEL_WARN, L"two\\dup.md")) rc = 31;
        /* The one reference to the conflicted key (from hub.md) is unresolved,
         * and it is listed with its context line rather than as a backlink. */
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u672A\u89E3\u6790 (1)")) rc = 32;
        if (smoke_panel_rows_of(panels, XIE_PANEL_BACKLINK) != 0) rc = 32;
        if (!smoke_panel_row(panels, XIE_PANEL_DETAIL, L"[[solo]] [[missing]] [[dup]]")) rc = 33;
        /* This note's own links are still classified. */
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u51FA\u94FE (1)")) rc = 34;
    }

    /* --- a save updates the index from the editor's text ------------------- */
    if (rc == 0 && !xie_panels_set_current(panels, target)) rc = 35;
    if (rc == 0) {
        static const char edited[] = "one [[target]] two [[target]] three\n";
        xie_panels_note_saved(panels, a_path, edited, sizeof(edited) - 1);
        if (!smoke_panel_row(panels, XIE_PANEL_HEAD, L"\u5165\u94FE (4)")) rc = 36;
        if (smoke_panel_rows_of(panels, XIE_PANEL_BACKLINK) != 4) rc = 36;
    }

    /* --- the outside rule keeps the tree's wording ------------------------- */
    if (rc == 0) {
        if (xie_panels_set_current(panels, L"C:\\outside\\n.md") != 0) rc = 40;
        if (xie_panels_current_inside(panels)) rc = 40;
        if (!smoke_panel_row(panels, XIE_PANEL_MESSAGE, L"\u4E0D\u5728\u7B14\u8BB0\u6839\u5185"))
            rc = 40;
    }

    /* --- the panel and the quick jump paint something ----------------------- */
    if (rc == 0) {
        offscreen off;
        if (app_offscreen_new(320, 300, &off) != 0) {
            app_offscreen_free(&off);
            rc = 50;
        } else {
            xie_palette pal;
            app_make_palette(off.rt, &pal);
            xie_panels_viewport(panels, XIE_SIDEBAR_W, XIE_PANEL_H);
            xie_panels_set_current(panels, target);

            ID2D1RenderTarget_BeginDraw(off.rt);
            ID2D1RenderTarget_Clear(off.rt, &k_bg);
            xie_panels_paint(panels, off.rt, &pal, fmt, 0.0f, 0.0f, XIE_SIDEBAR_W, XIE_PANEL_H);
            ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

            /* Count the text pixels, not just "some pixel is not the
             * background": the panel's top rule alone would satisfy that. */
            int marked = 0;
            BYTE px[4];
            for (int y = 2; y < (int)XIE_PANEL_H; y++) {
                for (int x = 0; x < (int)XIE_SIDEBAR_W; x++) {
                    if (app_pixel(off.bmp, x, y, px) != 0) continue;
                    if (!app_pixel_is(px, &k_bg)) marked++;
                }
            }
            if (marked < 200) rc = 51; /* rows at 13 DIP produce far more */

            /* --- criterion 3: two characters find a note ------------------- */
            if (rc == 0 && !xie_panels_quick_open(panels)) rc = 52;
            if (rc == 0) {
                WCHAR choice[XIE_PATH_MAX];
                xie_panels_quick_char(panels, L't');
                xie_panels_quick_char(panels, L'a');
                if (!xie_panels_quick_choice(panels, choice, XIE_PATH_MAX) ||
                    !smoke_path_ends_with(choice, L"\\target.md")) {
                    rc = 52;
                }
                if (xie_panels_quick_key(panels, VK_RETURN) != XIE_QUICK_ACCEPT) rc = 53;
                /* Scoring: a first-character match beats a later one, even in
                 * a longer name (qwerty.md over zq.md). */
                xie_panels_quick_close(panels);
                xie_panels_quick_open(panels);
                xie_panels_quick_char(panels, L'q');
                if (!xie_panels_quick_choice(panels, choice, XIE_PATH_MAX) ||
                    !smoke_path_ends_with(choice, L"\\qwerty.md"))
                    rc = 53;
                /* A later match in a shorter name still loses to a prefix hit. */
                xie_panels_quick_close(panels);
                xie_panels_quick_open(panels);
                xie_panels_quick_char(panels, L'u');
                if (!xie_panels_quick_choice(panels, choice, XIE_PATH_MAX) ||
                    !smoke_path_ends_with(choice, L"\\hub.md"))
                    rc = 53;
                /* Equal scores fall back to path order: the two files that
                 * share the key "dup" resolve to one first row. */
                xie_panels_quick_close(panels);
                xie_panels_quick_open(panels);
                xie_panels_quick_char(panels, L'd');
                xie_panels_quick_char(panels, L'u');
                xie_panels_quick_char(panels, L'p');
                if (!xie_panels_quick_choice(panels, choice, XIE_PATH_MAX) ||
                    !smoke_path_ends_with(choice, L"\\one\\dup.md"))
                    rc = 54;
                /* Backspace widens the match again; Esc closes. */
                xie_panels_quick_key(panels, VK_BACK);
                if (xie_panels_quick_key(panels, VK_ESCAPE) != XIE_QUICK_CLOSED) rc = 55;
                if (xie_panels_quick_active(panels)) rc = 55;

                /* An IME composition is drawn inline and its committed result
                 * becomes the query, which is how a Chinese note name is
                 * findable at all. */
                xie_panels_quick_open(panels);
                xie_panels_quick_ime_start(panels);
                xie_panels_quick_ime_compose(panels, L"kuaijie", 7);
                if (!xie_panels_quick_composing(panels)) rc = 56;
                xie_panels_quick_ime_result(panels, L"\u5FEB\u6377", 2);
                if (xie_panels_quick_composing(panels)) rc = 56;
                if (!xie_panels_quick_choice(panels, choice, XIE_PATH_MAX) ||
                    !smoke_path_ends_with(choice, L"\\\u5FEB\u6377.md")) {
                    rc = 56;
                }
                /* Cancelling a composition (Esc, handled by the IME) leaves
                 * the committed query alone. */
                xie_panels_quick_ime_start(panels);
                xie_panels_quick_ime_compose(panels, L"x", 1);
                xie_panels_quick_ime_compose(panels, NULL, 0);
                if (xie_panels_quick_composing(panels)) rc = 57;
                if (!xie_panels_quick_choice(panels, choice, XIE_PATH_MAX) ||
                    !smoke_path_ends_with(choice, L"\\\u5FEB\u6377.md")) {
                    rc = 57;
                }
                xie_panels_quick_close(panels);
            }

            /* The quick jump paints its query and matches, and records where
             * the IME candidate window should go. */
            if (rc == 0) {
                xie_panels_quick_open(panels);
                xie_panels_quick_char(panels, L't');
                xie_panels_quick_ime_compose(panels, L"kuaijie", 7);
                ID2D1RenderTarget_BeginDraw(off.rt);
                ID2D1RenderTarget_Clear(off.rt, &k_bg);
                xie_panels_quick_paint(panels, off.rt, &pal, fmt, dw, 0.0f, 0.0f, 600.0f, 300.0f);
                ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);
                /* Count dark pixels: the quick jump's fill and border are
                 * light, so only drawn text can produce these. (Counting "not
                 * the page background" would pass on the fill alone.) */
                marked = 0;
                for (int y = 0; y < 200; y++) {
                    for (int x = 0; x < 600; x++) {
                        if (app_pixel(off.bmp, x, y, px) != 0) continue;
                        if (px[0] < 120 && px[1] < 120 && px[2] < 120) marked++;
                    }
                }
                if (marked < 100) rc = 58;
                float qx = 0.0f, qy = 0.0f, qh = 0.0f;
                xie_panels_quick_caret(panels, &qx, &qy, &qh);
                if (qx <= 0.0f || qy <= 0.0f || qh <= 0.0f) rc = 59;
                xie_panels_quick_close(panels);
            }

            app_release_palette(&pal);
            app_offscreen_free(&off);
        }
    }

    /* --- the watcher and the incremental update path ----------------------- */
    if (rc == 0) {
        if (xie_panels_set_root(panels, root) != 0) {
            rc = 60;
        } else if (!smoke_panels_wait(panels, target, 3)) {
            rc = 61;
        } else {
            WCHAR added[MAX_PATH];
            if (smoke_join(root, L"d.md", added, MAX_PATH) != 0 ||
                smoke_put(added, "[[target]]\n", 11) != 0) {
                rc = 62;
            } else if (!smoke_panels_wait(panels, target, 4)) {
                rc = 62;
            } else if (!DeleteFileW(added) || !smoke_panels_wait(panels, target, 3)) {
                rc = 63;
            } else {
                /* A content write with no name change is only visible through
                 * FILE_NOTIFY_CHANGE_LAST_WRITE. */
                WCHAR changed[MAX_PATH];
                if (smoke_join(root, L"b.md", changed, MAX_PATH) != 0 ||
                    smoke_put(changed, "no links now\n", 13) != 0) {
                    rc = 64;
                } else if (!smoke_panels_wait(panels, target, 2)) {
                    rc = 64;
                }
            }
        }
    }

    /* A fresh panel says what the tree says before a root is chosen. */
    if (rc == 0) {
        xie_panels *bare = xie_panels_create(NULL);
        if (!bare) {
            rc = 70;
        } else {
            if (xie_panels_row_count(bare) != 1 ||
                !smoke_panel_row(bare, XIE_PANEL_MESSAGE, L"\u672A\u9009\u62E9\u7B14\u8BB0\u6839"))
                rc = 70;
            if (xie_panels_load_sync(bare, L"C:\\xie-no-such-root") == 0) rc = 71;
            if (!smoke_panel_row(bare, XIE_PANEL_MESSAGE, L"\u7B14\u8BB0\u6839\u4E0D\u53EF\u7528"))
                rc = 71;
            xie_panels_destroy(bare);
        }
    }

    if (panels) xie_panels_destroy(panels);
    smoke_rmtree(root);
    if (rc) printf("panels smoke: check %d failed\n", rc);
    return rc;
}

/* Editor-level manual-checklist items that do not need a window: click maps to
 * a text position, the movement keys move the caret, Shift extends the
 * selection, a typed character replaces a selection, Backspace/Delete remove
 * one, and Ctrl+A selects everything. Run by --smoke, so the human list only
 * keeps the window-class items. */
static int xie_smoke_editor(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    int rc = 0;
    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_viewport(&ed, 800.0f, 600.0f);

    /* Click: the start of the line, then past the end of the text. */
    xie_ed_set_text(&ed, "hello", 5);
    xie_ed_click(&ed, 0.0f, 0.0f, 0.0f, 0.0f, 0);
    if (ed.caret != 0) rc = 1;

    ed.caret = ed.anchor = 5;
    float cx = 0.0f, cy = 0.0f, ch = 0.0f;
    xie_ed_caret_metrics(&ed, &cx, &cy, &ch);
    xie_ed_click(&ed, cx + 10.0f, cy, 0.0f, 0.0f, 0);
    if (ed.caret != 5) rc = 2;

    /* Arrows, Shift+Arrow, Home/End. */
    ed.caret = ed.anchor = 0;
    xie_ed_key(&ed, VK_RIGHT, 0, 0);
    if (ed.caret != 1) rc = 3;
    xie_ed_key(&ed, VK_RIGHT, 0, 1);
    if (ed.caret != 2 || ed.anchor != 1) rc = 4;
    if (xie_ed_sel_rects_for_view(&ed) <= 0) rc = 5;
    xie_ed_key(&ed, VK_END, 0, 0);
    if (ed.caret != 5) rc = 6;
    xie_ed_key(&ed, VK_HOME, 0, 0);
    if (ed.caret != 0) rc = 7;

    /* Up/down keep the column; same-width lines so the column is exact. */
    xie_ed_set_text(&ed, "abc\nabc", 7);
    ed.caret = ed.anchor = 2;
    xie_ed_key(&ed, VK_DOWN, 0, 0);
    if (ed.caret != 6) rc = 8;
    xie_ed_key(&ed, VK_UP, 0, 0);
    if (ed.caret != 2) rc = 9;

    /* Typing over a selection replaces it; Backspace deletes the selection. */
    xie_ed_set_text(&ed, "hello", 5);
    ed.anchor = 0;
    ed.caret = 5;
    xie_ed_char(&ed, L'X');
    if (!ed_is(&ed, "X")) rc = 10;

    xie_ed_set_text(&ed, "hello", 5);
    ed.anchor = 1;
    ed.caret = 4;
    xie_ed_key(&ed, VK_BACK, 0, 0);
    if (!ed_is(&ed, "ho")) rc = 11;

    /* Backspace at the caret and Delete forward. */
    xie_ed_set_text(&ed, "hello", 5);
    ed.caret = ed.anchor = 5;
    xie_ed_key(&ed, VK_BACK, 0, 0);
    if (!ed_is(&ed, "hell")) rc = 12;
    ed.caret = ed.anchor = 0;
    xie_ed_key(&ed, VK_DELETE, 0, 0);
    if (!ed_is(&ed, "ell")) rc = 13;

    /* Ctrl+A selects the whole document. */
    xie_ed_set_text(&ed, "hello", 5);
    xie_ed_key(&ed, 'A', 1, 0);
    if (ed.anchor != 0 || ed.caret != 5) rc = 14;

    xie_ed_free(&ed);
    if (rc) printf("editor smoke: check %d failed\n", rc);
    return rc;
}

int xie_smoke(void)
{
    g.headless = 1;
    if (xie_ed_selftest() != 0) return 3;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    int rc = 2;
    g.dpi = 96;
    g.scale = 1.0f;

    /* The window path owns its own devices: WM_CREATE creates them and
     * WM_DESTROY releases them, so run it before the normal smoke devices. */
    if (xie_smoke_window_keys() != 0) {
        CoUninitialize();
        return 17;
    }

    /* Recent files and window geometry (ticket #9), on a real hidden window. */
    if (xie_smoke_window_state() != 0) {
        CoUninitialize();
        return 27;
    }

    if (SUCCEEDED(app_create_devices())) {
        rc = 0;
        xie_editor ed;
        xie_ed_init(&ed, g.dw_factory, g.fmt_body);
        xie_ed_set_text(&ed, kSample, sizeof(kSample) - 1);
        xie_ed_viewport(&ed, 800.0f, 600.0f);

        float cx, cy, ch;
        xie_ed_caret_metrics(&ed, &cx, &cy, &ch);
        if (ch <= 0.0f) rc = 4;

        xie_ed_set_text(&ed, "", 0);
        xie_ed_char(&ed, (WCHAR)0x4E2D);
        size_t len = 0;
        const char *text = xie_ed_text(&ed, &len);
        if (len != 3 || memcmp(text, "\xE4\xB8\xAD", 3) != 0) rc = 5;

        /* Control codes are commands, never text (Backspace, Ctrl+A/C/V/X). */
        xie_ed_set_text(&ed, "abc", 3);
        xie_ed_char(&ed, 0x01);
        xie_ed_char(&ed, 0x03);
        xie_ed_char(&ed, 0x08);
        xie_ed_char(&ed, 0x16);
        xie_ed_char(&ed, 0x18);
        xie_ed_char(&ed, 0x7F);
        if (ed.buf.len != 3) rc = 6;

        /* The line table covers the buffer contiguously. */
        const char *three = "one\ntwo\nthree\n";
        xie_ed_set_text(&ed, three, sizeof(three) - 1);
        size_t expect = 0;
        size_t nlines = xie_ed_line_count(&ed);
        for (size_t i = 0; i < nlines; i++) {
            size_t s = 0, l = 0;
            xie_ed_line_span(&ed, i, &s, &l);
            if (s != expect) {
                rc = 7;
                break;
            }
            expect = s + l;
            if (i + 1 < nlines) expect += 1;
        }
        if (expect != ed.buf.len) rc = 7;

        /* A selection spanning many lines yields one rect per line. */
        char many[512];
        size_t used = 0;
        for (int i = 0; i < 50; i++) {
            memcpy(many + used, "line\n", 5);
            used += 5;
        }
        xie_ed_set_text(&ed, many, used);
        xie_ed_viewport(&ed, 800.0f, 2000.0f);
        ed.anchor = 0;
        ed.caret = ed.buf.len;
        if (xie_ed_sel_rects_for_view(&ed) < 50) rc = 8;

        /* Block table stays contiguous and covers the text. */
        const char *doc = "# t\n\npara\n\n- a\n- b\n";
        size_t doc_len = sizeof(doc) - 1;
        xie_ed_set_text(&ed, doc, doc_len);
        size_t nblocks = xie_ed_block_count(&ed);
        const xie_block *first_block = xie_ed_block_at(&ed, 0);
        const xie_block *last_block = xie_ed_block_at(&ed, nblocks ? nblocks - 1 : 0);
        /* Full coverage is asserted by test_core; smoke only checks that the
         * table is wired to the editor and spans the buffer. */
        if (nblocks < 3 || !first_block || !last_block) {
            rc = 9;
        } else if (first_block->start != 0 || last_block->end != doc_len) {
            rc = 9;
        }
        /* An edit re-lays out only the line it touched. */
        const char *three_para = "one\n\ntwo\n\nthree\n";
        size_t three_len = sizeof(three_para) - 1;
        xie_ed_set_text(&ed, three_para, three_len);
        xie_ed_viewport(&ed, 800.0f, 600.0f);
        (void)xie_ed_block_count(&ed);
        ed.caret = 6;
        ed.anchor = 6;
        xie_ed_reset_lines_rebuilt(&ed);
        xie_ed_char(&ed, L'x');
        if (xie_ed_lines_rebuilt(&ed) != 1) rc = 10;

        /* Real-disk round trip (ticket #1's acceptance criteria), through the
         * same sysfile calls the window uses: open, edit, save, reopen, and
         * check the bytes. Needs a writable temp directory. */
        if (rc == 0 && xie_smoke_file_round_trip(g.dw_factory, g.fmt_body) != 0) rc = 11;

        /* Ticket #2's acceptance criteria that need the wired editor. */
        if (rc == 0 && xie_smoke_undo(g.dw_factory, g.fmt_body) != 0) rc = 12;

        /* The Ctrl+S bookkeeping itself: write, save point, title marker. */
        if (rc == 0 && xie_smoke_save_point(g.dw_factory, g.fmt_body) != 0) rc = 13;

        /* Selection stays visible while the IME composes (ticket #2 follow-up). */
        if (rc == 0 && xie_smoke_ime_selection(g.dw_factory, g.fmt_body) != 0) rc = 14;

        /* Click, movement keys and selection editing, without a window. */
        if (rc == 0 && xie_smoke_editor(g.dw_factory, g.fmt_body) != 0) rc = 15;

        /* Clipboard round-trip; restores the previous clipboard text. */
        if (rc == 0 && xie_smoke_clipboard(g.dw_factory, g.fmt_body) != 0) rc = 16;

        /* Vault root + collapse persistence. */
        if (rc == 0 && xie_smoke_settings() != 0) rc = 24;

        /* Vault scan, tree model wiring, watcher debounce and outside rule. */
        if (rc == 0 && xie_smoke_tree() != 0) rc = 25;

        /* Link index, backlink rows and the Ctrl+P quick jump (#8). */
        if (rc == 0 && xie_smoke_panels(g.dw_factory, g.fmt_tree) != 0) rc = 26;

        /* Soft-wrap model (ADR-0010 slice 1): visual counts, index, resize. */
        if (rc == 0 && xie_smoke_wrap_model(g.dw_factory, g.fmt_body) != 0) rc = 18;

        /* Soft-wrap interactions (slice 2): click, up/down, resize, undo. */
        if (rc == 0 && xie_smoke_soft_wrap(g.dw_factory, g.fmt_body) != 0) rc = 19;

        /* Soft-wrap scroll/estimate correction (slice 3). */
        if (rc == 0 && xie_smoke_wrap_scroll(g.dw_factory, g.fmt_body) != 0) rc = 20;

        /* Structural styling (#6): block-derived formats, and their
         * invalidation when only the block context changed. */
        if (rc == 0 && xie_smoke_text_styles(g.dw_factory, g.fmt_body) != 0) rc = 21;

        /* Structural styling (#6): the decorations and their alignment under
         * scroll, checked on real pixels. */
        if (rc == 0 && xie_smoke_style_pixels(g.dw_factory, g.fmt_body) != 0) rc = 22;

        /* Preview (#7): 1:1 blocks, decorations on pixels, block anchor sync,
         * and one paint after an edit updating only that block. */
        if (rc == 0 && xie_smoke_preview(g.dw_factory, g.fmt_body) != 0) rc = 23;

        xie_ed_free(&ed);
        app_release_all();
    }

    CoUninitialize();
    return rc;
}

/* ---------------------------------------------------------------- snapshot */

static int wic_save_png(IWICBitmap *bmp, const char *path)
{
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    int rc = 1;

    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) {
        return 1;
    }

    WCHAR wpath[512];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 512) > 0 &&
        SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream)) &&
        SUCCEEDED(IWICStream_InitializeFromFilename(stream, wpath, GENERIC_WRITE)) &&
        SUCCEEDED(
            IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder)) &&
        SUCCEEDED(
            IWICBitmapEncoder_Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Initialize(frame, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_WriteSource(frame, (IWICBitmapSource *)bmp, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) &&
        SUCCEEDED(IWICBitmapEncoder_Commit(encoder))) {
        rc = 0;
    }

    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    return rc;
}

/* Load a document for --shot --file: the same read+decode path the window
 * uses, so the shot shows exactly what opening the file shows. Returns 0 on
 * success. */
static int app_shot_load(const char *utf8_path, xie_editor *ed)
{
    WCHAR path[512];
    if (MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, path, 512) <= 1) return -1;

    char *bytes = NULL;
    size_t len = 0;
    DWORD err = 0;
    if (xie_sys_read(path, &bytes, &len, &err) != 0) return -1;

    xie_file_image img;
    xie_file_image_init(&img);
    int rc = xie_file_decode(bytes, len, &img);
    if (rc == 0) xie_ed_set_text(ed, img.text, img.len);
    xie_file_image_free(&img);
    free(bytes);
    return rc == 0 ? 0 : -1;
}

int xie_shot(const char *path, const xie_shot_ops *ops)
{
    g.headless = 1;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    g.dpi = 96;
    g.scale = 1.0f;
    if (FAILED(app_create_devices())) {
        CoUninitialize();
        return 2;
    }

    const UINT32 W = 1120, H = 640;
    int rc = 1;
    offscreen off;
    if (app_offscreen_new(W, H, &off) == 0) {
        xie_palette pal;
        app_make_palette(off.rt, &pal);

        xie_editor ed;
        xie_ed_init(&ed, g.dw_factory, g.fmt_body);

        /* The sidebar exists even when no vault is given, so a screenshot
         * shows the first-launch empty state. The panel needs the same root to
         * have an index to draw from. */
        xie_tree *tree = xie_tree_create(NULL);
        xie_panels *panels = xie_panels_create(NULL);
        WCHAR vault_path[512];
        WCHAR doc_path[512];
        doc_path[0] = 0;

        int vault_ok = 1;
        if (tree && ops && ops->vault && ops->vault[0]) {
            if (MultiByteToWideChar(CP_UTF8, 0, ops->vault, -1, vault_path, 512) <= 1 ||
                xie_tree_load_sync(tree, vault_path) != 0) {
                fprintf(stderr, "shot: cannot scan vault %s\n", ops->vault);
                vault_ok = 0;
            } else if (panels && xie_panels_load_sync(panels, vault_path) != 0) {
                fprintf(stderr, "shot: cannot index vault %s\n", ops->vault);
                vault_ok = 0;
            }
        }

        /* --file wins over --text: a document wins over literal text. */
        int loaded = 1;
        if (ops && ops->file && ops->file[0]) {
            loaded = app_shot_load(ops->file, &ed) == 0;
        } else if (ops && ops->text) {
            xie_ed_set_text(&ed, ops->text, strlen(ops->text));
        } else {
            xie_ed_set_text(&ed, kSample, sizeof(kSample) - 1);
        }

        if (!loaded) {
            fprintf(stderr, "shot: cannot read %s\n", ops->file);
            rc = 2;
        } else if (!vault_ok) {
            rc = 2;
        } else {
            if (tree && ops && ops->file && ops->file[0] &&
                MultiByteToWideChar(CP_UTF8, 0, ops->file, -1, doc_path, 512) > 1) {
                WCHAR full[512];
                DWORD n = GetFullPathNameW(doc_path, 512, full, NULL);
                if (n > 0 && n < 512) {
                    xie_tree_set_current(tree, full);
                    xie_panels_set_current(panels, full);
                }
            }

            xie_ed_viewport(&ed, (float)W - XIE_CONTENT_X - XIE_TEXT_X,
                            (float)H - XIE_TEXT_Y * 2.0f);
            ed.anchor = 0; /* no selection unless --select asks for one */
            ed.caret = 0;
            ed.caret_on = 1;

            if (ops) {
                if (ops->sel_a >= 0) ed.anchor = (size_t)ops->sel_a;
                if (ops->sel_b >= 0) ed.caret = (size_t)ops->sel_b;
                if (ed.anchor > ed.buf.len) ed.anchor = ed.buf.len;
                if (ed.caret > ed.buf.len) ed.caret = ed.buf.len;
                if (ops->scroll >= 0.0f) ed.scroll = ops->scroll;
                if (ops->type && ops->type[0]) {
                    WCHAR wide[256];
                    int n = MultiByteToWideChar(CP_UTF8, 0, ops->type, -1, wide, 256);
                    if (n > 1) {
                        for (int k = 0; k < n - 1; k++) xie_ed_char(&ed, wide[k]);
                    }
                }
                if (ops->compose && ops->compose[0]) {
                    WCHAR wide[256];
                    int n = MultiByteToWideChar(CP_UTF8, 0, ops->compose, -1, wide, 256);
                    if (n > 1) {
                        xie_ed_ime_start(&ed);
                        xie_ed_ime_compose(&ed, wide, (UINT32)(n - 1));
                    }
                }
            }

            xie_preview pv;
            int preview = ops && ops->preview;
            if (preview) {
                xie_pv_init(&pv, &ed, g.dw_factory);
                xie_pv_viewport(&pv, (float)W - XIE_CONTENT_X - XIE_TEXT_X,
                                (float)H - XIE_TEXT_Y * 2.0f);
                xie_pv_prepare(&pv);
                if (ops->scroll >= 0.0f) xie_pv_set_scroll(&pv, ops->scroll);
            }

            if (tree) xie_tree_viewport(tree, XIE_SIDEBAR_W, (float)H - XIE_PANEL_H);
            xie_panels_viewport(panels, XIE_SIDEBAR_W, XIE_PANEL_H);

            /* --quick: render the Ctrl+P quick jump with a query already typed,
             * so the acceptance screenshot can show the found note. */
            if (panels && ops && ops->quick && ops->quick[0]) {
                if (xie_panels_quick_open(panels)) {
                    WCHAR wide[256];
                    int n = MultiByteToWideChar(CP_UTF8, 0, ops->quick, -1, wide, 256);
                    for (int k = 0; k < n - 1; k++) xie_panels_quick_char(panels, wide[k]);
                }
            }

            ID2D1RenderTarget_BeginDraw(off.rt);
            ID2D1RenderTarget_Clear(off.rt, &k_bg);

            app_paint_sidebar(off.rt, &pal, tree, panels, (float)H);

            if (preview) {
                xie_pv_paint(&pv, off.rt, &pal, XIE_CONTENT_X, XIE_TEXT_Y);
            } else {
                xie_ed_paint(&ed, off.rt, &pal, XIE_CONTENT_X, XIE_TEXT_Y);
            }
            if (panels && xie_panels_quick_active(panels)) {
                xie_panels_quick_paint(
                    panels, off.rt, &pal, g.fmt_tree, g.dw_factory, XIE_CONTENT_X, XIE_TEXT_Y,
                    (float)W - XIE_CONTENT_X - XIE_TEXT_X, (float)H - XIE_TEXT_Y * 2.0f);
            }
            ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);

            if (preview) xie_pv_free(&pv);
            rc = wic_save_png(off.bmp, path);
        }

        xie_tree_destroy(tree);
        xie_panels_destroy(panels);
        xie_ed_free(&ed);
        app_release_palette(&pal);
    }
    app_offscreen_free(&off);

    app_release_all();
    CoUninitialize();
    return rc;
}

int xie_bench(void)
{
    g.headless = 1;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    g.dpi = 96;
    g.scale = 1.0f;

    /* First, because the number is "process start to window ready". It creates
     * and destroys a hidden window, which also proves the real WM_CREATE path
     * still works before the rest of the bench runs. */
    double cold_ms = xie_bench_cold_start();
    printf("      cold start: %.1f ms\n", cold_ms);

    if (FAILED(app_create_devices())) {
        CoUninitialize();
        return 2;
    }

    int ed_rc = xie_ed_bench(g.dw_factory, g.fmt_body);
    int open_rc = xie_bench_open(g.dw_factory, g.fmt_body);
    int frames_rc = xie_bench_frames(g.dw_factory, g.fmt_body);
    int memory_rc = xie_bench_memory(g.dw_factory, g.fmt_body);
    int vault_rc = xie_bench_vault();

    /* bench.txt has one labelled table per SPEC §3 criterion; the gate reads
     * the exit code, so a row that could not be written is a failure. */
    FILE *f = fopen("bench.txt", "a");
    int wrote = 0;
    if (f) {
        fprintf(f, "\n%8s %11s\n", "cold", "start_ms");
        fprintf(f, "%8s %11.2f\n", "start", cold_ms);
        wrote = !ferror(f);
        fclose(f);
    }

    app_release_all();
    CoUninitialize();

    int rc = vault_rc;
    if (!wrote) rc = 1;
    if (cold_ms < 0.0 || cold_ms > 300.0) rc = 1;
    if (ed_rc != 0) rc = 1;
    if (open_rc != 0) rc = 1;
    if (frames_rc != 0) rc = 1;
    if (memory_rc != 0) rc = 1;
    return rc;
}
/* -------------------------------------------------- vault benchmark */

/* Poll the background tree until `rel` appears (or disappears). Bench-only:
 * this is where the 1 s watcher latency from #4 is measured, on the real
 * clock, because --smoke assertions must not depend on scheduling
 * (CODING_STANDARDS §6). */
static int bench_tree_wait(xie_tree *tree, const wchar_t *rel, int present, DWORD timeout_ms)
{
    ULONGLONG start = GetTickCount64();
    for (;;) {
        xie_tree_poll(tree);
        int found = smoke_tree_has_path(xie_tree_vault(tree), rel);
        if (found == present) return 1;
        if (GetTickCount64() - start > timeout_ms) return 0;
        Sleep(5);
    }
}

/* "10k files, index scan <= 3 s" (issue #8, SPEC M4). The scan runs in the
 * panel's worker, off the UI thread; this times the same work synchronously so
 * the budget is measurable. The rows for a note with 10k backlinks are timed
 * too (that is what clicking it costs before the panel can draw), and so is the
 * Ctrl+P match over the same 10k names, which the UI thread does on every
 * keystroke while the quick jump is open. Returns nonzero on a budget failure,
 * which --bench turns into its exit code. */
static int xie_bench_panels(const WCHAR *root, double *index_ms, double *model_ms, double *quick_ms)
{
    *index_ms = 0.0;
    *model_ms = 0.0;
    *quick_ms = 0.0;

    xie_panels *panels = xie_panels_create(NULL);
    if (!panels) return 1;

    double t0 = open_now_ms();
    int ok = xie_panels_load_sync(panels, root) == 0;
    *index_ms = open_now_ms() - t0;
    if (!ok) {
        xie_panels_destroy(panels);
        return 1;
    }

    WCHAR target[MAX_PATH];
    if (smoke_join(root, L"target.md", target, MAX_PATH) != 0) {
        xie_panels_destroy(panels);
        return 1;
    }
    double m0 = open_now_ms();
    int inside = xie_panels_set_current(panels, target);
    *model_ms = open_now_ms() - m0;
    size_t listed = smoke_panel_rows_of(panels, XIE_PANEL_BACKLINK);

    double q0 = open_now_ms();
    int opened = xie_panels_quick_open(panels);
    xie_panels_quick_char(panels, L't');
    xie_panels_quick_char(panels, L'a');
    *quick_ms = open_now_ms() - q0;
    int matched = opened ? xie_panels_quick_active(panels) : 0;
    xie_panels_quick_close(panels);

    xie_panels_destroy(panels);

    /* The cap lists 50 of the 10k references; a model that lists all of them
     * would have loaded 10k context lines. */
    if (!inside || listed != 50) return 1;
    if (!matched) return 1;
    if (*index_ms > 3000.0) return 1;
    if (*model_ms > 100.0) return 1;
    if (*quick_ms > 50.0) return 1;
    return 0;
}

/* "10k files, root scan <= 3 s" (issue #4). The scan is the part the worker
 * runs off the UI thread; the tree build is timed separately because it runs
 * on adoption. Creates the files itself, so the number is real disk I/O, not
 * a synthetic list. Returns nonzero on a budget failure; --bench exits with
 * that, which is how the gate sees it. */
static int xie_bench_vault(void)
{
    WCHAR root[MAX_PATH];
    if (app_scratch_path(root, MAX_PATH, L"xie-bench-vault") != 0) return 1;
    smoke_rmtree(root);
    if (smoke_mkdir(root) != 0) return 1;

    const int dirs = 100;
    const int per_dir = 100;
    int created = 0;
    for (int d = 0; d < dirs; d++) {
        WCHAR sub[MAX_PATH];
        WCHAR name[32];
        _snwprintf(name, 32, L"d%03d", d);
        if (smoke_join(root, name, sub, MAX_PATH) != 0 || smoke_mkdir(sub) != 0) break;
        for (int f = 0; f < per_dir; f++) {
            WCHAR file[MAX_PATH];
            WCHAR fname[32];
            _snwprintf(fname, 32, L"%04d.md", f);
            if (smoke_join(sub, fname, file, MAX_PATH) != 0) break;
            /* Every note references the one shared key, so the index scan has
             * a link per file to find and the panel model has 10k backlinks to
             * collapse into its cap. */
            if (smoke_put(file, "see [[target]]\n", 15) != 0) break;
            created++;
        }
    }

    /* The one note every backlink points at. */
    int have_target = 0;
    WCHAR target_path[MAX_PATH];
    if (smoke_join(root, L"target.md", target_path, MAX_PATH) == 0 &&
        smoke_put(target_path, "# target\n", 9) == 0) {
        have_target = 1;
    }

    double best_scan = 1e9;
    double build_ms = 0.0;
    size_t scanned = 0;
    for (int run = 0; run < 3; run++) {
        xie_vault_paths paths;
        xie_vault_paths_init(&paths);
        double t0 = open_now_ms();
        int ok = xie_tree_scan(root, &paths) == 0;
        double t1 = open_now_ms();
        if (!ok) {
            xie_vault_paths_free(&paths);
            break;
        }
        scanned = paths.count;

        if (run == 0) {
            xie_vault vault;
            xie_vault_init(&vault);
            double b0 = open_now_ms();
            xie_vault_set_paths(&vault, &paths);
            build_ms = open_now_ms() - b0;
            xie_vault_free(&vault);
        }
        xie_vault_paths_free(&paths);
        if (t1 - t0 < best_scan) best_scan = t1 - t0;
    }

    /* Watcher end to end: create one file and wait for the debounced scan to
     * put it in the tree. 300 ms of that is the deliberate debounce. */
    double watch_ms = 1e9;
    if (scanned == (size_t)(dirs * per_dir) + 1) {
        xie_tree *tree = xie_tree_create(NULL);
        if (tree && xie_tree_set_root(tree, root) == 0 &&
            bench_tree_wait(tree, L"d000\\0000.md", 1, 5000)) {
            WCHAR watch_path[MAX_PATH];
            if (smoke_join(root, L"watch.md", watch_path, MAX_PATH) == 0 &&
                smoke_put(watch_path, "# watch\n", 8) == 0) {
                double w0 = open_now_ms();
                if (bench_tree_wait(tree, L"watch.md", 1, 3000)) watch_ms = open_now_ms() - w0;
                DeleteFileW(watch_path);
            }
        }
        xie_tree_destroy(tree);
    }

    /* The link index over the same 10k files, the rows for a note that all of
     * them reference, and the Ctrl+P match (SPEC M4: scan <= 3 s). */
    double index_ms = 0.0;
    double model_ms = 0.0;
    double quick_ms = 0.0;
    int panel_rc = 1;
    if (have_target && scanned == (size_t)(dirs * per_dir) + 1) {
        panel_rc = xie_bench_panels(root, &index_ms, &model_ms, &quick_ms);
    }

    FILE *f = fopen("bench.txt", "a");
    if (f) {
        if (scanned) {
            fprintf(f, "\n%8s %9s %11s %11s %11s %11s\n", "vault", "files", "scan_ms", "build_ms",
                    "watch_ms", "total_ms");
            fprintf(f, "%8s %9zu %11.2f %11.2f %11.2f %11.2f\n", "10k", scanned, best_scan,
                    build_ms, watch_ms, best_scan + build_ms);
            fprintf(f, "\n%8s %9s %11s %11s %11s %11s\n", "index", "files", "scan_ms", "backlinks",
                    "model_ms", "quick_ms");
            fprintf(f, "%8s %9zu %11.2f %11s %11.2f %11.2f\n", "10k", scanned, index_ms,
                    panel_rc == 0 ? "50" : "?", model_ms, quick_ms);
        } else {
            fprintf(f, "\nvault bench: could not create/scan 10k files\n");
        }
        fclose(f);
    }

    smoke_rmtree(root);
    if (created < dirs * per_dir) return 1;
    if (!have_target) return 1;
    if (scanned < (size_t)(dirs * per_dir) + 1) return 1;
    if (best_scan > 3000.0) return 1;
    if (panel_rc != 0) return 1;
    return watch_ms <= 1000.0 ? 0 : 1;
}
/* -------------------------------------------------- open benchmark */

static double open_now_ms(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* A document with `lines` lines and about `bytes` bytes, CRLF, cycling through
 * the block kinds the scanner has. SPEC §3 asks for "1 MB / 30k lines"; the old
 * bench built 89k short paragraph lines, which is a different block table (and
 * a different layout cache). Fixed-width lines keep the line count exact. */
static char *bench_document(size_t bytes, size_t lines, size_t *out_len)
{
    if (!out_len || lines == 0) return NULL;
    size_t cap = bytes + lines * 40 + 256;
    char *text = (char *)malloc(cap);
    if (!text) return NULL;

    static const char *const prefixes[] = {"# Heading ", "- item ",  "> quote ",
                                           "paragraph ", "#### h4 ", "---- "};
    size_t n = 0;
    for (size_t i = 0; i < lines; i++) {
        if (n + 64 >= cap) break;
        const char *prefix = prefixes[i % (sizeof(prefixes) / sizeof(prefixes[0]))];
        int written = _snprintf(text + n, cap - n, "%s%05zu", prefix, i);
        if (written < 0) break;
        size_t len = (size_t)written;
        /* 33 bytes + CRLF = 35 bytes: 30k lines is ~1.0 MB, and the line does
         * not wrap at the 900-DIP viewport. */
        while (len < 33) text[n + len++] = (char)('a' + (int)(i % 26));
        text[n + len++] = '\r';
        text[n + len++] = '\n';
        n += len;
    }
    text[n] = 0;
    *out_len = n;
    return text;
}

static int bench_double_cmp(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Nearest-rank percentile of an already sorted array, p in (0, 1]. */
static double bench_percentile(const double *sorted, size_t n, double p)
{
    if (n == 0) return 0.0;
    size_t index = (size_t)(p * (double)n + 0.999999);
    if (index >= n) index = n - 1;
    return sorted[index];
}

static void bench_paint_source(xie_editor *ed, offscreen *off, const xie_palette *pal)
{
    ID2D1RenderTarget_BeginDraw(off->rt);
    ID2D1RenderTarget_Clear(off->rt, &k_bg);
    xie_ed_paint(ed, off->rt, pal, XIE_TEXT_X, XIE_TEXT_Y);
    ID2D1RenderTarget_EndDraw(off->rt, NULL, NULL);
}

/* SPEC §3 "keystroke -> screen (P95) <= 16 ms" and "stable 60 fps while
 * scrolling". A frame is timed as the work one frame does: the edit or scroll,
 * the lazy block table and viewport layouts, then a real paint into a 900x620
 * target. Percentiles over 200 samples, because an average hides the slow
 * frame a user actually feels (CODING_STANDARDS §2). */
static int xie_bench_frames(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    size_t len = 0;
    char *text = bench_document(1024u * 1024u, 30000, &len);
    if (!text) return 1;

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, text, len);
    free(text);
    xie_ed_viewport(&ed, 900.0f, 600.0f);
    ed.caret = ed.anchor = 0;
    ed.caret_on = 1;

    offscreen off;
    if (app_offscreen_new(900, 620, &off) != 0) {
        xie_ed_free(&ed);
        return 1;
    }
    xie_palette pal;
    app_make_palette(off.rt, &pal);

    /* Warm-up: block table, viewport layouts, glyph cache. */
    for (int i = 0; i < 3; i++) {
        xie_ed_prepare_view(&ed);
        bench_paint_source(&ed, &off, &pal);
    }

    enum { SAMPLES = 200 };
    double keys[SAMPLES];
    for (size_t i = 0; i < SAMPLES; i++) {
        double t0 = open_now_ms();
        xie_ed_char(&ed, L'a');
        xie_ed_prepare_view(&ed);
        bench_paint_source(&ed, &off, &pal);
        keys[i] = open_now_ms() - t0;
    }

    ed.scroll = 0.0f;
    xie_ed_prepare_view(&ed);
    bench_paint_source(&ed, &off, &pal);
    double scroll[SAMPLES];
    for (size_t i = 0; i < SAMPLES; i++) {
        double t0 = open_now_ms();
        xie_ed_wheel(&ed, -1.0f);
        xie_ed_prepare_view(&ed);
        bench_paint_source(&ed, &off, &pal);
        scroll[i] = open_now_ms() - t0;
    }

    qsort(keys, SAMPLES, sizeof(keys[0]), bench_double_cmp);
    qsort(scroll, SAMPLES, sizeof(scroll[0]), bench_double_cmp);

    double key_p95 = bench_percentile(keys, SAMPLES, 0.95);
    double scroll_p95 = bench_percentile(scroll, SAMPLES, 0.95);

    FILE *f = fopen("bench.txt", "a");
    int wrote = 0;
    if (f) {
        fprintf(f, "\n%8s %11s %11s %11s %11s\n", "frame", "samples", "p50_ms", "p95_ms", "max_ms");
        fprintf(f, "%8s %11d %11.2f %11.2f %11.2f\n", "keystroke", SAMPLES,
                bench_percentile(keys, SAMPLES, 0.50), key_p95, keys[SAMPLES - 1]);
        fprintf(f, "%8s %11d %11.2f %11.2f %11.2f\n", "scroll", SAMPLES,
                bench_percentile(scroll, SAMPLES, 0.50), scroll_p95, scroll[SAMPLES - 1]);
        wrote = !ferror(f);
        fclose(f);
    }
    printf("      frame p95: keystroke %.2f ms, scroll %.2f ms\n", key_p95, scroll_p95);

    xie_ed_free(&ed);
    app_release_palette(&pal);
    app_offscreen_free(&off);

    /* 16 ms for a keystroke, 16.67 ms for a scroll frame (60 Hz). A row that
     * could not be written is a failure: the gate reads the exit code. */
    if (!wrote) return 1;
    if (key_p95 > 16.0) return 1;
    if (scroll_p95 > 16.67) return 1;
    return 0;
}

/* Private bytes / working set of this process. The bench's memory row and the
 * IME soak both sample it; test_core has its own copy because it is a separate
 * binary. */
static int app_process_memory(unsigned long long *private_bytes, unsigned long long *working_bytes)
{
    PROCESS_MEMORY_COUNTERS_EX counters;
    ZeroMemory(&counters, sizeof(counters));
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&counters,
                              sizeof(counters))) {
        return -1;
    }
    if (private_bytes) *private_bytes = (unsigned long long)counters.PrivateUsage;
    if (working_bytes) *working_bytes = (unsigned long long)counters.WorkingSetSize;
    return 0;
}

/* SPEC §3 "resident memory with a 10 MB document <= 150 MB". Private bytes is
 * the number a leak moves; the working set is what Task Manager calls resident,
 * and the budget is applied to it. */
static int xie_bench_memory(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    size_t len = 0;
    char *text = bench_document(10u * 1024u * 1024u, 300000, &len);
    if (!text) return 1;

    xie_editor ed;
    xie_ed_init(&ed, dw, fmt);
    xie_ed_set_text(&ed, text, len);
    free(text);
    xie_ed_viewport(&ed, 900.0f, 600.0f);
    ed.caret = ed.anchor = 0;
    (void)xie_ed_prepare_view(&ed);

    unsigned long long private_bytes = 0, working_bytes = 0;
    int ok = app_process_memory(&private_bytes, &working_bytes) == 0;
    double private_mb = (double)private_bytes / (1024.0 * 1024.0);
    double working_mb = (double)working_bytes / (1024.0 * 1024.0);
    size_t lines = xie_ed_line_count(&ed);

    FILE *f = fopen("bench.txt", "a");
    int wrote = 0;
    if (f) {
        fprintf(f, "\n%8s %9s %11s %11s\n", "memory", "lines", "private_mb", "working_mb");
        fprintf(f, "%8s %9zu %11.1f %11.1f\n", "10 MB", lines, private_mb, working_mb);
        wrote = !ferror(f);
        fclose(f);
    }
    printf("      10 MB memory: private %.1f MB, working %.1f MB\n", private_mb, working_mb);

    xie_ed_free(&ed);
    if (!ok || !wrote) return 1;
    return working_mb <= 150.0 ? 0 : 1;
}

/* Milliseconds since this process was created (loader included). */
static double bench_process_age_ms(void)
{
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return -1.0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER c, n;
    c.LowPart = created.dwLowDateTime;
    c.HighPart = created.dwHighDateTime;
    n.LowPart = now.dwLowDateTime;
    n.HighPart = now.dwHighDateTime;
    return (double)(n.QuadPart - c.QuadPart) / 10000.0; /* 100 ns units */
}

/* SPEC §3 "cold start to input <= 300 ms". Create the real window (hidden, like
 * the smoke harness) and take the process age when CreateWindowEx returns: that
 * is the end of WM_CREATE, with the device stack, the editor and its first
 * viewport in place and the message loop next. The vault scan is asynchronous
 * and is not part of "can type". */
static double xie_bench_cold_start(void)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!app_register_class(inst) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return -1.0;

    HWND hwnd = CreateWindowExW(0, XIE_CLASS_NAME, L"xie", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, 1100, 760, NULL, NULL, inst, NULL);
    if (!hwnd) return -1.0;

    double ms = bench_process_age_ms();
    DestroyWindow(hwnd);
    g.hwnd = NULL;
    return ms;
}

/* ------------------------------------------------ IME soak (SPEC §3) */

static unsigned long long soak_handle_count(void)
{
    DWORD n = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &n) ? (unsigned long long)n : 0;
}

/* SPEC §3's Chinese-IME row has parts a headless harness can honestly own:
 * composition never reaches the buffer until commit, the composition geometry
 * is finite for every character position, and ten minutes of continuous
 * composing / committing / cancelling neither crashes nor leaks. The real
 * Microsoft Pinyin candidate window still needs a human (test/manual.md). */
int xie_ime_soak(double seconds)
{
    g.headless = 1;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    g.dpi = 96;
    g.scale = 1.0f;
    if (FAILED(app_create_devices())) {
        CoUninitialize();
        return 2;
    }

    /* A few hundred lines in the block kinds, so the composition is laid out
     * on headings, lists and quotes as well as paragraphs. The Chinese text
     * arrives through the commit path, like a real IME result. */
    static const char seed_unit[] = "# heading\n"
                                    "\n"
                                    "paragraph with words and numbers 0123456789\n"
                                    "\n"
                                    "- item one\n"
                                    "- item two\n"
                                    "\n"
                                    "> quoted line\n"
                                    "\n";
    const size_t unit_len = sizeof(seed_unit) - 1;
    const size_t target = 8192;
    char *seed = (char *)malloc(target + unit_len + 1);
    if (!seed) {
        app_release_all();
        CoUninitialize();
        return 2;
    }
    size_t seed_len = 0;
    while (seed_len + unit_len <= target) {
        memcpy(seed + seed_len, seed_unit, unit_len);
        seed_len += unit_len;
    }

    xie_editor ed;
    xie_ed_init(&ed, g.dw_factory, g.fmt_body);
    xie_ed_set_text(&ed, seed, seed_len);
    xie_ed_viewport(&ed, 700.0f, 400.0f);

    static const WCHAR *const words[] = {L"\u4E2D\u6587", L"\u8F93\u5165", L"\u6D4B\u8BD5",
                                         L"\u597D"};
    const unsigned long long leak_budget = 8ull * 1024ull * 1024ull;

    double start = open_now_ms();
    double last_reset = start;
    double next_sample = start;
    unsigned long long baseline = 0, peak = 0;
    unsigned long long handles_before = soak_handle_count();
    unsigned long long handles_warm = handles_before;
    unsigned long long cycles = 0, commits = 0, cancels = 0, resets = 0;
    unsigned int rng = 0x2545F491u ^ (unsigned int)GetCurrentProcessId();
    int rc = 0;

    for (;;) {
        double now = open_now_ms();
        if (now - start >= seconds * 1000.0) break;

        /* Keep the document bounded: committing for ten minutes would
         * otherwise make the buffer (and the history) grow with time and hide
         * a leak. Reset between cycles, never while composing. */
        if (now - last_reset >= 2000.0) {
            xie_ed_set_text(&ed, seed, seed_len);
            xie_ed_viewport(&ed, 700.0f, 400.0f);
            last_reset = now;
            resets++;
        }

        unsigned int x = rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng = x;

        size_t nlines = xie_ed_line_count(&ed);
        if (nlines == 0) {
            printf("ime soak FAIL: the editor lost its lines\n");
            rc = 1;
            break;
        }
        size_t start_offset = 0, line_len = 0;
        xie_ed_line_span(&ed, (size_t)(x >> 8) % nlines, &start_offset, &line_len);
        ed.caret = ed.anchor = start_offset; /* a line start is a code point boundary */
        ed.pref_x = -1.0f;
        if (x & 1) xie_ed_wheel(&ed, (x & 2) ? 1.0f : -1.0f);
        xie_ed_prepare_view(&ed);

        size_t before_len = ed.buf.len;
        unsigned int before_fp = xie_doc_fingerprint(ed.buf.data ? ed.buf.data : "", ed.buf.len);

        xie_ed_ime_start(&ed);
        if (!xie_ed_composing(&ed)) {
            printf("ime soak FAIL: composition did not start\n");
            rc = 1;
            break;
        }

        UINT32 ncomp = 1 + (x >> 8) % 8;
        WCHAR comp[8];
        for (UINT32 k = 0; k < ncomp; k++) comp[k] = (WCHAR)(L'a' + ((x >> ((k * 3) % 16)) % 26));

        int bad = 0;
        const char *why = "";
        float bad_x = 0.0f, bad_y = 0.0f, bad_h = 0.0f;
        UINT32 bad_at = 0, bad_k = 0;
        for (UINT32 k = 1; k <= ncomp && !bad; k++) {
            xie_ed_ime_compose(&ed, comp, k);
            if (!xie_ed_composing(&ed)) {
                bad = 1;
                why = "composition ended early";
                bad_k = k;
            }
            if (!bad && ed.buf.len != before_len) {
                bad = 1;
                why = "composition changed the buffer length";
                bad_k = k;
            }
            if (!bad &&
                xie_doc_fingerprint(ed.buf.data ? ed.buf.data : "", ed.buf.len) != before_fp) {
                bad = 1;
                why = "composition changed the buffer";
                bad_k = k;
            }
            /* The candidate anchor the IME asks for is per character
             * (IMR_QUERYCHARPOSITION, ADR-0005): x must advance with the
             * composition and stay finite. A layout that silently failed
             * would leave every anchor at 0, which is what this catches. */
            float first_x = 0.0f, prev_x = 0.0f;
            for (UINT32 at = 0; at <= k && !bad; at++) {
                float px = 0.0f, py = 0.0f, ph = 0.0f;
                xie_ed_composition_point(&ed, at, &px, &py, &ph);
                if (!(px >= -2.0f && px <= 5000.0f) || !(py >= -64.0f && py <= 100000.0f) ||
                    !(ph > 0.0f && ph <= 200.0f)) {
                    bad = 1;
                    why = "composition geometry is out of range";
                    bad_at = at;
                    bad_k = k;
                    bad_x = px;
                    bad_y = py;
                    bad_h = ph;
                } else if (at == 0) {
                    first_x = px;
                } else if (px < prev_x - 0.5f) {
                    bad = 1;
                    why = "composition anchor moves backwards";
                    bad_at = at;
                    bad_k = k;
                    bad_x = px;
                }
                prev_x = px;
            }
            if (!bad && k >= 2 && prev_x <= first_x) {
                bad = 1;
                why = "composition anchor does not advance with the string";
                bad_at = k;
                bad_k = k;
                bad_x = prev_x;
            }
        }
        if (bad) {
            printf("ime soak FAIL: %s at cycle %llu (k=%u at=%u x=%.2f y=%.2f h=%.2f)\n", why,
                   cycles, bad_k, bad_at, bad_x, bad_y, bad_h);
            rc = 1;
            break;
        }

        if (x & 1) {
            const WCHAR *word = words[(x >> 4) % (sizeof(words) / sizeof(words[0]))];
            UINT32 wlen = (UINT32)wcslen(word);
            xie_ed_ime_result(&ed, word, wlen);
            if (xie_ed_composing(&ed) || ed.buf.len <= before_len) {
                printf("ime soak FAIL: result did not commit\n");
                rc = 1;
                break;
            }
            commits++;
        } else {
            xie_ed_ime_compose(&ed, NULL, 0);
            if (xie_ed_composing(&ed) || ed.buf.len != before_len) {
                printf("ime soak FAIL: cancel changed the buffer\n");
                rc = 1;
                break;
            }
            cancels++;
        }

        if ((x & 7) == 0) xie_ed_prepare_view(&ed);
        if ((x & 15) == 0) xie_ed_undo(&ed);
        if ((x & 31) == 0) xie_ed_redo(&ed);
        cycles++;

        if (open_now_ms() >= next_sample) {
            unsigned long long bytes = 0;
            if (app_process_memory(&bytes, NULL) != 0) {
                printf("ime soak FAIL: could not read process memory\n");
                rc = 1;
                break;
            }
            if (now - start >= 3000.0) {
                if (baseline == 0) {
                    baseline = bytes;
                    handles_warm = soak_handle_count();
                }
                if (bytes > peak) peak = bytes;
            }
            next_sample = open_now_ms() + 250.0;
        }
    }

    if (xie_ed_composing(&ed)) xie_ed_ime_compose(&ed, NULL, 0);

    double elapsed = (open_now_ms() - start) / 1000.0;
    unsigned long long handles_after = soak_handle_count();

    if (rc == 0) {
        if (baseline == 0 || peak == 0) {
            printf("ime soak FAIL: the run was too short to sample memory after warm-up\n");
            rc = 1;
        } else if (peak - baseline > leak_budget) {
            rc = 1;
        } else if (handles_after > handles_warm + 4) {
            rc = 1;
        }
    }

    if (rc == 0) {
        printf("ime soak: %.1f s, %llu cycles (%llu commits, %llu cancels, %llu resets)\n", elapsed,
               cycles, commits, cancels, resets);
        printf("ime soak: private baseline %.1f MB, peak %.1f MB; handles %llu -> %llu\n",
               (double)baseline / (1024.0 * 1024.0), (double)peak / (1024.0 * 1024.0),
               handles_before, handles_after);
        printf("ime soak OK\n");
    } else {
        printf(
            "ime soak FAIL: %.1f s, %llu cycles, private %.1f -> %.1f MB, handles %llu -> %llu\n",
            elapsed, cycles, (double)baseline / (1024.0 * 1024.0), (double)peak / (1024.0 * 1024.0),
            handles_before, handles_after);
    }

    xie_ed_free(&ed);
    free(seed);
    app_release_all();
    CoUninitialize();
    return rc;
}

/* The open path also records the file in the recent list (an INI rewrite) and
 * rebuilds the File menu before it can be considered done (ADR-0015). Time the
 * INI half here so the printed open number is the real user cost; the menu
 * rebuild is a SetMenu/DrawMenuBar on a window the bench does not have and is
 * sub-millisecond. */
static double bench_recent_save_ms(const WCHAR *settings_path)
{
    xie_settings settings;
    xie_settings_init(&settings);
    xie_settings_set_window(&settings, 0, 0, 1100, 760, 0);
    for (int i = 0; i < XIE_SETTINGS_RECENT_MAX; i++) {
        wchar_t recent[64];
        _snwprintf(recent, 64, L"C:\\Notes\\recent-%02d.md", i);
        recent[63] = 0;
        xie_settings_add_recent(&settings, recent);
    }

    double t0 = open_now_ms();
    xie_settings_save(&settings, settings_path);
    double ms = open_now_ms() - t0;
    xie_settings_free(&settings);
    DeleteFileW(settings_path);
    return ms;
}

/* "Open a 1 MB document, first frame <= 100 ms" (SPEC 3). Measures the work
 * between opening the file and the frame appearing: read, decode (BOM + EOL),
 * install, lay out the visible lines, paint that frame into a real target, and
 * rewrite the recent list. The window's own `app_open_path` does the same
 * stages; the bench has no window, so the final present is replaced by an
 * offscreen WIC paint of the same xie_ed_paint calls.
 * Appends to bench.txt, which the keystroke bench has just truncated. */
static int xie_bench_open(IDWriteFactory *dw, IDWriteTextFormat *fmt)
{
    FILE *f = fopen("bench.txt", "a");
    if (!f) return 1;

    WCHAR path[MAX_PATH];
    WCHAR settings_path[MAX_PATH];
    if (app_scratch_path(path, MAX_PATH, L"xie-bench-open.md") != 0 ||
        app_scratch_path(settings_path, MAX_PATH, L"xie-bench-settings.ini") != 0) {
        fclose(f);
        return 1;
    }

    /* 1 MB, 30k lines, CRLF: the SPEC §3 document, not 89k one-line
     * paragraphs (which is a different block table and layout cache). */
    size_t n = 0;
    char *big = bench_document(1024u * 1024u, 30000, &n);
    if (!big) {
        fclose(f);
        return 1;
    }
    if (smoke_put(path, big, n) != 0) {
        free(big);
        fclose(f);
        return 1;
    }
    free(big);

    /* Three runs, report the best: the first one pays for cold file cache.
     * Read and decode are timed separately here (unlike app_read_image, which
     * fuses them) because this table reports the split. */
    double best = 1e9, t_read = 0, t_decode = 0, t_install = 0, t_frame = 0;
    double t_recent = 0;
    double pv_frame = 1e9, pv_update = 1e9;
    size_t nlines = 0;

    /* The preview columns time a real frame, not just layout: a WIC target gets
     * the same xie_pv_paint calls the window makes. */
    offscreen off;
    xie_palette pv_pal;
    int have_off = app_offscreen_new(900, 620, &off) == 0;
    if (have_off) app_make_palette(off.rt, &pv_pal);

    for (int run = 0; run < 3; run++) {
        double t0 = open_now_ms();

        char *bytes = NULL;
        size_t len = 0;
        DWORD err = 0;
        if (xie_sys_read(path, &bytes, &len, &err) != 0) break;
        double t1 = open_now_ms();

        xie_file_image img;
        xie_file_image_init(&img);
        if (xie_file_decode(bytes, len, &img) != 0) {
            free(bytes);
            break;
        }
        free(bytes);
        double t2 = open_now_ms();

        xie_editor ed;
        xie_ed_init(&ed, dw, fmt);
        xie_ed_set_text(&ed, img.text, img.len);
        xie_ed_viewport(&ed, 900.0f, 600.0f);
        double t3 = open_now_ms();

        /* What the first frame needs before it can draw: the block table, and a
         * text layout for each line on screen. xie_ed_prepare_view builds the
         * block table itself on a stale table, so counting it first here would
         * charge the build to this stage twice. */
        (void)xie_ed_prepare_view(&ed);
        double t4 = open_now_ms();

        /* Paint that frame: layout alone is not "to screen". */
        if (have_off) {
            ID2D1RenderTarget_BeginDraw(off.rt);
            ID2D1RenderTarget_Clear(off.rt, &k_bg);
            xie_ed_paint(&ed, off.rt, &pv_pal, XIE_TEXT_X, XIE_TEXT_Y);
            ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);
        }
        double t_paint = open_now_ms();

        /* The recent-list rewrite the window performs before the first frame. */
        t_recent = bench_recent_save_ms(settings_path);

        /* Ctrl+E first frame: build the display model, measure the blocks on
         * screen, draw them. The block table is already built, as it is after
         * any source paint. */
        xie_preview pv;
        xie_pv_init(&pv, &ed, dw);
        xie_pv_viewport(&pv, 900.0f, 600.0f);
        double t5 = open_now_ms();
        if (have_off) {
            ID2D1RenderTarget_BeginDraw(off.rt);
            ID2D1RenderTarget_Clear(off.rt, &k_bg);
            xie_pv_paint(&pv, off.rt, &pv_pal, XIE_TEXT_X, XIE_TEXT_Y);
            ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);
        } else {
            xie_pv_prepare(&pv);
        }
        double t6 = open_now_ms();

        /* One edit near the top, then the next preview frame: the block table
         * is rebuilt, the edited block re-laid out, and one paint draws it.
         * This is the acceptance "change one line, one frame". */
        size_t edit_start = 0, edit_len = 0;
        xie_ed_line_span(&ed, 2, &edit_start, &edit_len);
        ed.caret = ed.anchor = edit_start;
        xie_ed_char(&ed, L'x');
        double t7 = open_now_ms();
        if (have_off) {
            ID2D1RenderTarget_BeginDraw(off.rt);
            ID2D1RenderTarget_Clear(off.rt, &k_bg);
            xie_pv_paint(&pv, off.rt, &pv_pal, XIE_TEXT_X, XIE_TEXT_Y);
            ID2D1RenderTarget_EndDraw(off.rt, NULL, NULL);
        } else {
            xie_pv_prepare(&pv);
        }
        double t8 = open_now_ms();
        xie_pv_free(&pv);

        double frame_ms = t6 - t5;
        double update_ms = t8 - t7;
        if (frame_ms < pv_frame) pv_frame = frame_ms;
        if (update_ms < pv_update) pv_update = update_ms;

        nlines = xie_ed_line_count(&ed);
        t_read = t1 - t0;
        t_decode = t2 - t1;
        t_install = t3 - t2;
        t_frame = (t4 - t3) + (t_paint - t4);
        double total = (t_paint - t0) + t_recent;
        if (total < best) best = total;

        xie_ed_free(&ed);
        xie_file_image_free(&img);
    }

    DeleteFileW(path);

    if (have_off) {
        app_release_palette(&pv_pal);
        app_offscreen_free(&off);
    }

    if (best < 1e8) {
        fprintf(f, "\n%8s %11s %11s %11s %11s %11s %11s %11s %11s %11s\n", "file", "open_ms",
                "read", "decode", "install", "recent", "first frame", "preview", "pv update",
                "lines");
        fprintf(f, "%8s %11.2f %11.2f %11.2f %11.2f %11.2f %11.2f %11.2f %11.2f %11zu\n", "1 MB",
                best, t_read, t_decode, t_install, t_recent, t_frame, pv_frame, pv_update, nlines);
    }
    int wrote = !ferror(f);
    fclose(f);

    /* SPEC §3: 1 MB / 30k lines to first frame is budgeted at 100 ms. The
     * budget lives in the target so the gate reads an exit code. A row that
     * could not be written is a failure too, and so is a run without the
     * offscreen target: layout without a painted frame is not "to screen". */
    return (have_off && best < 1e8 && best <= 100.0 && wrote) ? 0 : 1;
}

int xie_window_run(HINSTANCE inst, int show)
{
    g.inst = inst;
    g.headless = 0;
    g.dpi = 96;
    g.scale = 1.0f;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 1;

    if (!app_register_class(inst)) return 1;

    HWND hwnd = CreateWindowExW(0, XIE_CLASS_NAME, L"xie", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, 1100, 760, NULL, NULL, inst, NULL);
    if (!hwnd) return 1;

    ShowWindow(hwnd, show);
    /* The saved rect was applied while the window was hidden; the maximized
     * state is a show decision and belongs after ShowWindow. A launch that
     * asked for minimized stays minimized. */
    if (g.settings.win_maximized && show != SW_SHOWMINIMIZED) {
        ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    }
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
