/* M1 host: Win32 window + Direct2D + DirectWrite, hosting xie_editor.
 * Owns devices, DPI conversion, the IME plumbing and the message-to-command
 * translation; all document state lives in xie_editor (ADR-0003). */
#include "compat.h"
#include "com_guids.h"
#include "editor.h"
#include "window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windowsx.h>
#include <wincodec.h>

#define XIE_CLASS_NAME L"XieMainWindow"
#define XIE_TEXT_X 40.0f
#define XIE_TEXT_Y 32.0f
#define XIE_TIMER_CARET 1

typedef struct {
    HINSTANCE inst;
    HWND hwnd;
    ID2D1Factory *d2d_factory;
    IDWriteFactory *dw_factory;
    ID2D1HwndRenderTarget *rt;
    ID2D1SolidColorBrush *brush_text;
    ID2D1SolidColorBrush *brush_sel;
    ID2D1SolidColorBrush *brush_accent;
    IDWriteTextFormat *fmt_body;
    IDWriteTextFormat *fmt_debug;
    xie_editor ed;
    UINT dpi;
    float scale; /* dpi / 96: DIP -> client pixel */
    int dragging;
} App;

static App g;
static int g_debug;
static int g_ime_syncs;
/* Calibration offsets (DIPs) applied to the IME anchor while F12 is on:
 * Alt+arrows nudge it, Alt+0 resets. Lets us measure what the IME assumes
 * instead of guessing it. */
static int g_cand_dx;
static int g_cand_dy;

static const char kSample[] =
    "# xie\n"
    "\n"
    "M1: \xe5\x85\x89\xe6\xa0\x87\xe3\x80\x81\xe9\x80\x89\xe5\x8c\xba"
    "\xe3\x80\x81\xe4\xb8\xad\xe6\x96\x87\xe8\xbe\x93\xe5\x85\xa5\xe6\xb3\x95\xe3\x80\x82\n"
    "\n"
    "\xe5\x9c\xa8\xe8\xbf\x99\xe9\x87\x8c\xe6\x89\x93\xe4\xb8\x80\xe6\xae\xb5"
    "\xe4\xb8\xad\xe6\x96\x87\xe8\xaf\x95\xe8\xaf\x95\xef\xbc\x9a"
    "\xe4\xbb\x8a\xe5\xa4\xa9\xe5\xa4\xa9\xe6\xb0\x94\xe4\xb8\x8d\xe9\x94\x99"
    "\xef\xbc\x8c\xe6\x9d\xa5\xe5\x86\x99\xe7\x82\xb9\xe4\xb8\x9c\xe8\xa5\xbf\xe3\x80\x82\n"
    "\n"
    "- \xe5\x88\x97\xe8\xa1\xa8\xe9\xa1\xb9\xe4\xb8\x80\n"
    "- \xe5\x88\x97\xe8\xa1\xa8\xe9\xa1\xb9\xe4\xba\x8c\n"
    "\n"
    "> \xe5\xbc\x95\xe7\x94\xa8\n";

/* ---------------------------------------------------------------- DPI */

typedef UINT (WINAPI *PfnGetDpiForWindow)(HWND);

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

static void app_release_rt(void)
{
    if (g.brush_text) { ID2D1SolidColorBrush_Release(g.brush_text); g.brush_text = NULL; }
    if (g.brush_sel) { ID2D1SolidColorBrush_Release(g.brush_sel); g.brush_sel = NULL; }
    if (g.brush_accent) { ID2D1SolidColorBrush_Release(g.brush_accent); g.brush_accent = NULL; }
    if (g.rt) { ID2D1HwndRenderTarget_Release(g.rt); g.rt = NULL; }
}

static void app_release_all(void)
{
    app_release_rt();
    xie_ed_free(&g.ed);
    if (g.fmt_body) { IDWriteTextFormat_Release(g.fmt_body); g.fmt_body = NULL; }
    if (g.fmt_debug) { IDWriteTextFormat_Release(g.fmt_debug); g.fmt_debug = NULL; }
    if (g.dw_factory) { IDWriteFactory_Release(g.dw_factory); g.dw_factory = NULL; }
    if (g.d2d_factory) { ID2D1Factory_Release(g.d2d_factory); g.d2d_factory = NULL; }
}

static HRESULT app_create_devices(void)
{
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   &IID_ID2D1Factory, NULL,
                                   (void **)&g.d2d_factory);
    if (FAILED(hr)) return hr;

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                             &XIE_IID_IDWriteFactory,
                             (IUnknown **)&g.dw_factory);
    if (FAILED(hr)) return hr;

    hr = IDWriteFactory_CreateTextFormat(g.dw_factory, L"Segoe UI", NULL,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"zh-CN", &g.fmt_body);
    if (FAILED(hr)) return hr;

    IDWriteTextFormat_SetLineSpacing(g.fmt_body, DWRITE_LINE_SPACING_METHOD_UNIFORM,
                                     24.0f, 18.0f);

    IDWriteFactory_CreateTextFormat(g.dw_factory, L"Consolas", NULL,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-US", &g.fmt_debug);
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

    D2D1_COLOR_F text_color = {0.14f, 0.14f, 0.16f, 1.0f};
    D2D1_COLOR_F sel_color = {0.72f, 0.82f, 0.96f, 1.0f};
    D2D1_COLOR_F accent = {0.16f, 0.42f, 0.86f, 1.0f};

    ID2D1RenderTarget *rt = (ID2D1RenderTarget *)g.rt;
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &text_color, NULL, &g.brush_text);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &sel_color, NULL, &g.brush_sel);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &accent, NULL, &g.brush_accent);
    return S_OK;
}

/* Viewport in DIPs: Direct2D lays out in DIPs, the client rect is in pixels. */
static void app_layout_viewport(void)
{
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    float w = (float)(rc.right - rc.left) / g.scale - XIE_TEXT_X * 2.0f;
    float h = (float)(rc.bottom - rc.top) / g.scale - XIE_TEXT_Y * 2.0f;
    if (w < 80.0f) w = 80.0f;
    if (h < 40.0f) h = 40.0f;

    if (g.ed.layout_width != w) {
        g.ed.layout_width = w;
    }
    xie_ed_viewport(&g.ed, w, h);
}

static void app_paint_debug(ID2D1RenderTarget *rt);

static void app_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);

    if (SUCCEEDED(app_ensure_rt()) && g.rt) {
        ID2D1RenderTarget *rt = (ID2D1RenderTarget *)g.rt;
        ID2D1HwndRenderTarget_BeginDraw(g.rt);

        D2D1_COLOR_F bg = {0.98f, 0.98f, 0.97f, 1.0f};
        ID2D1RenderTarget_Clear(rt, &bg);

        xie_ed_paint(&g.ed, rt, g.brush_text, g.brush_sel, g.brush_accent,
                     XIE_TEXT_X, XIE_TEXT_Y);

        if (g_debug) app_paint_debug(rt);

        HRESULT hr = ID2D1RenderTarget_EndDraw(rt, NULL, NULL);
        if (hr == (HRESULT)D2DERR_RECREATE_TARGET) {
            app_release_rt();
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    EndPaint(hwnd, &ps);
}

/* ---------------------------------------------------------------- IME */

/* Client point of the caret's top-left, in pixels. */
static POINT app_caret_client_pixel(void)
{
    float cx, cy, ch;
    xie_ed_caret_metrics(&g.ed, &cx, &cy, &ch);

    POINT pt;
    pt.x = (LONG)((XIE_TEXT_X + cx) * g.scale);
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
        LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, buf,
                                              (DWORD)(sizeof(buf) - sizeof(WCHAR)));
        if (bytes >= 0) {
            UINT32 n = (UINT32)(bytes / (LONG)sizeof(WCHAR));
            buf[n] = 0;
            xie_ed_ime_compose(&g.ed, buf, n);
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

/* Screen rect of the caret (plus calibration offsets), in pixels. */
static void ime_anchor(HWND hwnd, POINT *origin, RECT *rect)
{
    float cx, cy, ch;
    xie_ed_caret_metrics(&g.ed, &cx, &cy, &ch);

    origin->x = (LONG)((XIE_TEXT_X + cx) * g.scale) + (LONG)(g_cand_dx * g.scale);
    origin->y = (LONG)((XIE_TEXT_Y + cy - g.ed.scroll) * g.scale) + (LONG)(g_cand_dy * g.scale);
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

    wchar_t buf[512];
    swprintf(buf, 512,
             L"dpi=%u scale=%.2f  composing=%d comp_len=%u  ime_syncs=%d\n"
             L"caret px=(%ld,%ld)  screen=(%ld,%ld)  scroll=%.1f\n"
             L"layout_w=%.1f  cand_off=(%d,%d)  sel_rects=%d   [Ctrl/Shift+wheel while composing]",
             g.dpi, g.scale, xie_ed_composing(&g.ed), g.ed.comp_len, g_ime_syncs,
             (long)c.x, (long)c.y, (long)s.x, (long)s.y, g.ed.scroll,
             g.ed.layout_width, g_cand_dx, g_cand_dy, xie_ed_last_sel_rects());

    IDWriteTextLayout *lay = NULL;
    IDWriteFactory_CreateTextLayout(g.dw_factory, buf, (UINT32)wcslen(buf),
                                    g.fmt_debug, 880.0f, 160.0f, &lay);
    if (!lay) return;

    D2D1_RECT_F box;
    box.left = 8.0f;
    box.top = 6.0f;
    box.right = 660.0f;
    box.bottom = 74.0f;
    ID2D1RenderTarget_FillRectangle(rt, &box, (ID2D1Brush *)g.brush_sel);

    D2D1_POINT_2F at;
    at.x = 14.0f;
    at.y = 10.0f;
    ID2D1RenderTarget_DrawTextLayout(rt, at, lay, (ID2D1Brush *)g.brush_text,
                                     D2D1_DRAW_TEXT_OPTIONS_NONE);
    IDWriteTextLayout_Release(lay);

    /* Red dot at the client pixel handed to the IME. */
    D2D1_RECT_F dot;
    dot.left = (float)c.x / g.scale - 4.0f;
    dot.top = (float)c.y / g.scale - 4.0f;
    dot.right = (float)c.x / g.scale + 4.0f;
    dot.bottom = (float)c.y / g.scale + 4.0f;
    ID2D1RenderTarget_FillRectangle(rt, &dot, (ID2D1Brush *)g.brush_accent);
}

/* Microsoft Pinyin is a TSF IME: it ignores CANDIDATEFORM and instead asks the
 * hosting app where characters of the composition sit, through
 * IMR_QUERYCHARPOSITION. Answering it is what actually places the candidate. */
static BOOL ime_query_char_position(IMECHARPOSITION *info)
{
    float x, y, h;
    xie_ed_composition_point(&g.ed, info->dwCharPos, &x, &y, &h);

    POINT pt;
    pt.x = (LONG)((XIE_TEXT_X + x) * g.scale) + (LONG)(g_cand_dx * g.scale);
    pt.y = (LONG)((XIE_TEXT_Y + y - g.ed.scroll) * g.scale) + (LONG)(g_cand_dy * g.scale);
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
    float x, y, h;
    xie_ed_caret_metrics(&g.ed, &x, &y, &h);
    RECT rc;
    rc.left = (LONG)((XIE_TEXT_X + x) * g.scale) - 2;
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
            MessageBoxW(hwnd, L"\u521d\u59cb\u5316 Direct2D/DirectWrite \u5931\u8d25",
                        L"xie", MB_ICONERROR);
            return -1;
        }
        xie_ed_init(&g.ed, g.dw_factory, g.fmt_body);
        xie_ed_set_text(&g.ed, kSample, sizeof(kSample) - 1);
        app_layout_viewport();
        SetTimer(hwnd, XIE_TIMER_CARET, 530, NULL);
        return 0;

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
        SetWindowPos(hwnd, NULL, rc->left, rc->top,
                     rc->right - rc->left, rc->bottom - rc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        app_update_dpi(hwnd);
        if (g.rt) ID2D1HwndRenderTarget_SetDpi(g.rt, (float)g.dpi, (float)g.dpi);
        app_layout_viewport();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(32513))); /* IDC_IBEAM */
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
            app_invalidate_caret();
        }
        return 0;

    case WM_SETFOCUS:
        g.ed.caret_on = 1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_KILLFOCUS:
        g.ed.caret_on = 0;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_KEYDOWN: {
        if (wp == VK_F12) {
            g_debug = !g_debug;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (xie_ed_composing(&g.ed)) {
            /* Alt+arrows calibrate the IME anchor while composing. */
            if (g_debug && (GetKeyState(VK_MENU) & 0x8000) != 0) {
                const int step = 4;
                switch (wp) {
                case VK_UP: g_cand_dy -= step; break;
                case VK_DOWN: g_cand_dy += step; break;
                case VK_LEFT: g_cand_dx -= step; break;
                case VK_RIGHT: g_cand_dx += step; break;
                case '0': g_cand_dx = 0; g_cand_dy = 0; break;
                default: return DefWindowProcW(hwnd, msg, wp, lp);
                }
                ime_sync(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;
        }
        int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        xie_ed_key(&g.ed, (UINT)wp, ctrl, shift);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_CHAR:
        if (xie_ed_composing(&g.ed)) return 0;
        xie_ed_char(&g.ed, (WCHAR)wp);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        SetCapture(hwnd);
        g.dragging = 1;
        int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        xie_ed_click(&g.ed, (float)GET_X_LPARAM(lp) / g.scale,
                     (float)GET_Y_LPARAM(lp) / g.scale,
                     XIE_TEXT_X, XIE_TEXT_Y, shift);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g.dragging) {
            xie_ed_click(&g.ed, (float)GET_X_LPARAM(lp) / g.scale,
                         (float)GET_Y_LPARAM(lp) / g.scale,
                         XIE_TEXT_X, XIE_TEXT_Y, 1);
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
        /* IME swallows Alt+arrows, so calibration rides the wheel instead:
         * Ctrl+wheel nudges vertically, Shift+wheel horizontally. */
        if (g_debug && xie_ed_composing(&g.ed) &&
            (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            g_cand_dy -= (delta / 120) * 4;
            ime_sync(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_debug && xie_ed_composing(&g.ed) &&
            (GetKeyState(VK_SHIFT) & 0x8000) != 0) {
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
        xie_ed_ime_start(&g.ed);
        ime_sync(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_IME_COMPOSITION:
        ime_read(hwnd, lp);
        ime_sync(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_IME_NOTIFY:
        if (wp == IMN_OPENCANDIDATE || wp == IMN_CHANGECANDIDATE) {
            ime_sync(hwnd);
        }
        return 0;

    case WM_IME_REQUEST:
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

    case WM_DESTROY:
        KillTimer(hwnd, XIE_TIMER_CARET);
        app_release_all();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int xie_smoke(void)
{
    if (xie_ed_selftest() != 0) return 3;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    int rc = 2;
    g.dpi = 96;
    g.scale = 1.0f;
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
            if (s != expect) { rc = 7; break; }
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
        SUCCEEDED(IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng,
                                                   NULL, &encoder)) &&
        SUCCEEDED(IWICBitmapEncoder_Initialize(encoder, (IStream *)stream,
                                               WICBitmapEncoderNoCache)) &&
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

int xie_shot(const char *path, const xie_shot_ops *ops)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    g.dpi = 96;
    g.scale = 1.0f;
    if (FAILED(app_create_devices())) {
        CoUninitialize();
        return 2;
    }

    const UINT32 W = 900, H = 620;
    int rc = 1;
    IWICImagingFactory *wic = NULL;
    IWICBitmap *bmp = NULL;
    ID2D1RenderTarget *rt = NULL;

    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IWICImagingFactory, (void **)&wic)) &&
        SUCCEEDED(IWICImagingFactory_CreateBitmap(wic, W, H, &GUID_WICPixelFormat32bppPBGRA,
                                                  WICBitmapCacheOnLoad, &bmp))) {
        D2D1_RENDER_TARGET_PROPERTIES rtp;
        rtp.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
        rtp.pixelFormat.format = DXGI_FORMAT_UNKNOWN;
        rtp.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
        rtp.dpiX = 96.0f;
        rtp.dpiY = 96.0f;
        rtp.usage = D2D1_RENDER_TARGET_USAGE_NONE;
        rtp.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;

        if (SUCCEEDED(ID2D1Factory_CreateWicBitmapRenderTarget(g.d2d_factory, bmp, &rtp, &rt))) {
            D2D1_COLOR_F c_text = {0.14f, 0.14f, 0.16f, 1.0f};
            D2D1_COLOR_F c_sel = {0.72f, 0.82f, 0.96f, 1.0f};
            D2D1_COLOR_F c_accent = {0.16f, 0.42f, 0.86f, 1.0f};
            ID2D1SolidColorBrush *br_text = NULL, *br_sel = NULL, *br_accent = NULL;
            ID2D1RenderTarget_CreateSolidColorBrush(rt, &c_text, NULL, &br_text);
            ID2D1RenderTarget_CreateSolidColorBrush(rt, &c_sel, NULL, &br_sel);
            ID2D1RenderTarget_CreateSolidColorBrush(rt, &c_accent, NULL, &br_accent);

            xie_editor ed;
            xie_ed_init(&ed, g.dw_factory, g.fmt_body);
            xie_ed_set_text(&ed, kSample, sizeof(kSample) - 1);
            xie_ed_viewport(&ed, (float)W - XIE_TEXT_X * 2.0f, (float)H - XIE_TEXT_Y * 2.0f);
            ed.anchor = 0;      /* show a selection in the shot */
            ed.caret = 40;
            if (ed.caret > ed.buf.len) ed.caret = ed.buf.len;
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
            }

            ID2D1RenderTarget_BeginDraw(rt);
            D2D1_COLOR_F bg = {0.98f, 0.98f, 0.97f, 1.0f};
            ID2D1RenderTarget_Clear(rt, &bg);
            xie_ed_paint(&ed, rt, br_text, br_sel, br_accent, XIE_TEXT_X, XIE_TEXT_Y);
            ID2D1RenderTarget_EndDraw(rt, NULL, NULL);

            rc = wic_save_png(bmp, path);

            xie_ed_free(&ed);
            if (br_text) ID2D1SolidColorBrush_Release(br_text);
            if (br_sel) ID2D1SolidColorBrush_Release(br_sel);
            if (br_accent) ID2D1SolidColorBrush_Release(br_accent);
        }
    }

    if (rt) ID2D1RenderTarget_Release(rt);
    if (bmp) IWICBitmap_Release(bmp);
    if (wic) IWICImagingFactory_Release(wic);

    app_release_all();
    CoUninitialize();
    return rc;
}

int xie_bench(void)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    g.dpi = 96;
    g.scale = 1.0f;
    if (FAILED(app_create_devices())) {
        CoUninitialize();
        return 2;
    }

    xie_ed_bench(g.dw_factory, g.fmt_body);

    app_release_all();
    CoUninitialize();
    return 0;
}
int xie_window_run(HINSTANCE inst, int show)
{
    g.inst = inst;
    g.dpi = 96;
    g.scale = 1.0f;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 1;

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = app_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32513));
    wc.hbrBackground = NULL;
    wc.lpszClassName = XIE_CLASS_NAME;

    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(0, XIE_CLASS_NAME, L"xie",
                                WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1100, 760,
                                NULL, NULL, inst, NULL);
    if (!hwnd) return 1;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
