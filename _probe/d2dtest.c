#include <windows.h>
#define COBJMACROS
#include <d2d1.h>
#include <dwrite.h>
#include <stdio.h>

static const IID kIID_IDWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};

int main(void)
{
    HRESULT hr;
    ID2D1Factory *d2d = NULL;
    IDWriteFactory *dw = NULL;
    IDWriteTextFormat *fmt = NULL;
    IDWriteTextLayout *layout = NULL;
    const WCHAR *text = L"\u4e2d\u6587 mixed latin text";

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    printf("CoInitializeEx 0x%08lx\n", (unsigned long)hr);

    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory, NULL,
                           (void **)&d2d);
    printf("D2D1CreateFactory 0x%08lx (%s)\n", (unsigned long)hr, d2d ? "ok" : "null");

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &kIID_IDWriteFactory, (IUnknown **)&dw);
    printf("DWriteCreateFactory 0x%08lx (%s)\n", (unsigned long)hr, dw ? "ok" : "null");

    if (dw) {
        hr = IDWriteFactory_CreateTextFormat(dw, L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             16.0f, L"zh-CN", &fmt);
        printf("CreateTextFormat 0x%08lx (%s)\n", (unsigned long)hr, fmt ? "ok" : "null");
    }
    if (dw && fmt) {
        hr = IDWriteFactory_CreateTextLayout(dw, text, (UINT32)wcslen(text), fmt, 400.0f, 1000.0f,
                                             &layout);
        printf("CreateTextLayout 0x%08lx (%s)\n", (unsigned long)hr, layout ? "ok" : "null");
        if (layout) {
            DWRITE_TEXT_METRICS m;
            IDWriteTextLayout_GetMetrics(layout, &m);
            printf("layout width=%.1f height=%.1f lines=%u\n", m.width, m.height, m.lineCount);
        }
    }
    if (layout) IDWriteTextLayout_Release(layout);
    if (fmt) IDWriteTextFormat_Release(fmt);
    if (dw) IDWriteFactory_Release(dw);
    if (d2d) ID2D1Factory_Release(d2d);
    CoUninitialize();
    return 0;
}
