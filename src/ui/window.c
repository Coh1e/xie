/* M1 skeleton: Win32 window + Direct2D + DirectWrite, pure C.
 * Proves the render stack inside a real window; caret, selection and the
 * IME composition string come next. */
#include "compat.h"
#include "com_guids.h"
#include "window.h"

#include <stdio.h>

#define QM_CLASS_NAME L"QmMainWindow"

typedef struct {
    HINSTANCE inst;
    HWND hwnd;
    ID2D1Factory *d2d_factory;
    IDWriteFactory *dw_factory;
    ID2D1HwndRenderTarget *rt;
    ID2D1SolidColorBrush *brush_title;
    ID2D1SolidColorBrush *brush_body;
    IDWriteTextFormat *fmt_title;
    IDWriteTextFormat *fmt_body;
    IDWriteTextLayout *layout_title;
    IDWriteTextLayout *layout_body;
    UINT dpi;
} App;

static App g;

static const WCHAR kTitle[] = L"qm";
static const WCHAR kBody[] =
    L"\u81ea\u7ed8 Markdown \u7f16\u8f91\u5668 \u00b7 M1 \u9aa8\u67b6\n\n"
    L"\u8fd9\u662f Direct2D + DirectWrite \u5728\u7eaf C \u4e0b\u7684\u6700\u5c0f\u53ef\u8fd0\u884c\u9aa8\u67b6\uff1a"
    L"\u7a97\u53e3\u3001\u6309\u9700\u91cd\u7ed8\u3001DPI \u611f\u77e5\u3002\n\n"
    L"\u4e0b\u4e00\u6b65\uff1a\u5149\u6807\u3001\u9009\u533a\u3001\u4e2d\u6587\u8f93\u5165\u6cd5\u7ec4\u5408\u4e32\u3002\n";

static void app_release_rt(void)
{
    if (g.brush_title) { ID2D1SolidColorBrush_Release(g.brush_title); g.brush_title = NULL; }
    if (g.brush_body)  { ID2D1SolidColorBrush_Release(g.brush_body);  g.brush_body  = NULL; }
    if (g.layout_title) { IDWriteTextLayout_Release(g.layout_title); g.layout_title = NULL; }
    if (g.layout_body)  { IDWriteTextLayout_Release(g.layout_body);  g.layout_body  = NULL; }
    if (g.rt) { ID2D1HwndRenderTarget_Release(g.rt); g.rt = NULL; }
}

static void app_release_all(void)
{
    app_release_rt();
    if (g.fmt_title) { IDWriteTextFormat_Release(g.fmt_title); g.fmt_title = NULL; }
    if (g.fmt_body)  { IDWriteTextFormat_Release(g.fmt_body);  g.fmt_body  = NULL; }
    if (g.dw_factory) { IDWriteFactory_Release(g.dw_factory); g.dw_factory = NULL; }
    if (g.d2d_factory) { ID2D1Factory_Release(g.d2d_factory); g.d2d_factory = NULL; }
}

static void app_rebuild_layouts(void)
{
    if (!g.rt || !g.dw_factory) return;

    if (g.layout_title) { IDWriteTextLayout_Release(g.layout_title); g.layout_title = NULL; }
    if (g.layout_body)  { IDWriteTextLayout_Release(g.layout_body);  g.layout_body  = NULL; }

    D2D1_SIZE_F size = ID2D1RenderTarget_GetSize((ID2D1RenderTarget *)g.rt);
    float max_width = size.width - 96.0f;
    if (max_width < 120.0f) max_width = 120.0f;

    IDWriteFactory_CreateTextLayout(g.dw_factory, kTitle,
        (UINT32)(sizeof(kTitle) / sizeof(kTitle[0]) - 1), g.fmt_title,
        max_width, 400.0f, &g.layout_title);

    IDWriteFactory_CreateTextLayout(g.dw_factory, kBody,
        (UINT32)(sizeof(kBody) / sizeof(kBody[0]) - 1), g.fmt_body,
        max_width, size.height, &g.layout_body);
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
    rtp.dpiX = 0.0f;
    rtp.dpiY = 0.0f;
    rtp.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    rtp.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;

    D2D1_HWND_RENDER_TARGET_PROPERTIES htp;
    htp.hwnd = g.hwnd;
    htp.pixelSize = pixel_size;
    htp.presentOptions = D2D1_PRESENT_OPTIONS_NONE;

    HRESULT hr = ID2D1Factory_CreateHwndRenderTarget(g.d2d_factory, &rtp, &htp, &g.rt);
    if (FAILED(hr)) return hr;

    D2D1_COLOR_F title_color = {0.13f, 0.13f, 0.15f, 1.0f};
    D2D1_COLOR_F body_color  = {0.24f, 0.24f, 0.26f, 1.0f};
    ID2D1RenderTarget *rt = (ID2D1RenderTarget *)g.rt;
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &title_color, NULL, &g.brush_title);
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &body_color, NULL, &g.brush_body);

    app_rebuild_layouts();
    return S_OK;
}

static void app_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);

    if (SUCCEEDED(app_ensure_rt()) && g.rt) {
        ID2D1RenderTarget *rt = (ID2D1RenderTarget *)g.rt;
        ID2D1HwndRenderTarget_BeginDraw(g.rt);

        D2D1_COLOR_F bg = {0.98f, 0.98f, 0.97f, 1.0f};
        ID2D1RenderTarget_Clear(rt, &bg);

        if (g.layout_title && g.brush_title) {
            D2D1_POINT_2F at = {48.0f, 40.0f};
            ID2D1RenderTarget_DrawTextLayout(rt, at, g.layout_title,
                (ID2D1Brush *)g.brush_title, D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
        if (g.layout_body && g.brush_body) {
            D2D1_POINT_2F at = {48.0f, 92.0f};
            ID2D1RenderTarget_DrawTextLayout(rt, at, g.layout_body,
                (ID2D1Brush *)g.brush_body, D2D1_DRAW_TEXT_OPTIONS_NONE);
        }

        HRESULT hr = ID2D1RenderTarget_EndDraw(rt, NULL, NULL);
        if (hr == (HRESULT)D2DERR_RECREATE_TARGET) {
            app_release_rt();
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    EndPaint(hwnd, &ps);
}

static HRESULT app_create_devices(void)
{
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   &IID_ID2D1Factory, NULL,
                                   (void **)&g.d2d_factory);
    if (FAILED(hr)) return hr;

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                             &QM_IID_IDWriteFactory,
                             (IUnknown **)&g.dw_factory);
    if (FAILED(hr)) return hr;

    hr = IDWriteFactory_CreateTextFormat(g.dw_factory, L"Segoe UI", NULL,
            DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 26.0f, L"zh-CN", &g.fmt_title);
    if (FAILED(hr)) return hr;

    return IDWriteFactory_CreateTextFormat(g.dw_factory, L"Segoe UI", NULL,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"zh-CN", &g.fmt_body);
}

static void app_on_size(void)
{
    if (!g.rt) return;
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    D2D1_SIZE_U size;
    size.width = (UINT32)(rc.right - rc.left);
    size.height = (UINT32)(rc.bottom - rc.top);
    if (size.width == 0 || size.height == 0) return;
    ID2D1HwndRenderTarget_Resize(g.rt, &size);
    app_rebuild_layouts();
}

static LRESULT CALLBACK app_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g.hwnd = hwnd;
        if (FAILED(app_create_devices())) {
            MessageBoxW(hwnd, L"\u521d\u59cb\u5316 Direct2D/DirectWrite \u5931\u8d25",
                        L"qm", MB_ICONERROR);
            return -1;
        }
        return 0;

    case WM_SIZE:
        app_on_size();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_DPICHANGED: {
        g.dpi = (UINT)LOWORD(wp);
        RECT *rc = (RECT *)lp;
        SetWindowPos(hwnd, NULL, rc->left, rc->top,
                     rc->right - rc->left, rc->bottom - rc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (g.rt) {
            ID2D1HwndRenderTarget_SetDpi(g.rt, (float)g.dpi, (float)g.dpi);
            app_rebuild_layouts();
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        app_paint(hwnd);
        return 0;

    case WM_DESTROY:
        app_release_all();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int qm_smoke(void)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 2;

    int rc = 2;
    if (SUCCEEDED(app_create_devices())) {
        IDWriteTextLayout *layout = NULL;
        hr = IDWriteFactory_CreateTextLayout(g.dw_factory, kBody,
                (UINT32)(sizeof(kBody) / sizeof(kBody[0]) - 1), g.fmt_body,
                600.0f, 2000.0f, &layout);
        if (SUCCEEDED(hr) && layout) {
            DWRITE_TEXT_METRICS metrics;
            if (SUCCEEDED(IDWriteTextLayout_GetMetrics(layout, &metrics)) &&
                metrics.width > 0.0f && metrics.height > 0.0f) {
                rc = 0;
            }
            IDWriteTextLayout_Release(layout);
        }
    }
    app_release_all();
    CoUninitialize();
    return rc;
}

int qm_window_run(HINSTANCE inst, int show)
{
    g.inst = inst;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return 1;

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = app_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = NULL;
    wc.lpszClassName = QM_CLASS_NAME;

    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(0, QM_CLASS_NAME, L"qm",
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

