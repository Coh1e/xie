# ADR-0001：渲染底座 —— 裸 Win32 + Direct2D/DirectWrite

- 状态：接受
- 日期：2026-12-07

## 背景

目标：自用 Windows 原生 Markdown 编辑器，按键到屏幕延迟可感知地低，不做 Electron/WebView。
约束：只写 C（见 ADR-0002）；工具链是 Scoop 的 mingw-w64 gcc 15.2，没有 MSVC 与 Windows SDK 安装。

在真机上验证过（`_probe/d2dtest.c`，纯 C，mingw 链接运行通过）：`D2D1CreateFactory`、`DWriteCreateFactory`、`CreateTextFormat`、`CreateTextLayout` 全部成功，中文+拉丁混排得到 144.9×21.3 的排版结果。

## 决定

1. **窗口与消息**：裸 Win32。`RegisterClassExW` + `CreateWindowExW` + 标准消息循环。
2. **2D 绘制**：`ID2D1Factory` + `ID2D1HwndRenderTarget`（D2D 1.0）。窗口尺寸变化时 `Resize()`；`EndDraw` 返回 `D2DERR_RECREATE_TARGET` 时整体重建资源。
3. **文本**：`IDWriteFactory` + `IDWriteTextFormat` + 每块一个 `IDWriteTextLayout`；绘制用 `ID2D1RenderTarget::DrawTextLayout`。不自己写真形光栅化，字形缓存交给 DWrite。
4. **重绘调度**：按需重绘。`WM_PAINT` 驱动，`InvalidateRect` 传脏矩形。**不做常驻帧循环**——GPUI 的 120Hz 是整个界面每帧重画的代价，文本编辑器静止时不该烧 GPU。
5. **DPI**：进程级 Per-Monitor V2（`SetProcessDpiAwarenessContext(-4)`），处理 `WM_DPICHANGED`。
6. **字体**：`Segoe UI` 正文 + DWrite 自动字体回退（中文落到系统 UI 字体），不做手工字体栈。

## 后果

- 光标、选区、滚动、IME、无障碍（UIA）全部由我们负责实现——这是自绘的全部代价，也是唯一能做到低延迟的路径。
- 没有 D2D 的矩阵动画能力也无所谓：不做动画。
- 若将来需要 1.1 能力（`ID2D1DeviceContext`、swap chain、`DWrite` 2/3 的 `IDWriteTextLayout2`），mingw 头文件齐全（`d2d1_1.h`、`dwrite_3.h` 均在），可平滑升级。

## 构建注意（真机踩过的坑）

- 纯 C 调用 COM 要 `#define COBJMACROS`；mingw 的 vtbl 是 `IUnknownVtbl Base` 打头，直接用 `->lpVtbl->Release` 编译不过，必须用 `IDWriteFactory_Release(x)` 这类宏。
- `IID_IDWriteFactory` 只以 `DEFINE_GUID` 声明形式存在于 `dwrite.h`，`libdwrite.a`/`libuuid.a` 里没有定义；需在 `src/ui/com_guids.c` 自备一份。
- 链接：`-ld2d1 -ldwrite -lole32 -luuid`。

## 被否掉的方案

- **RichEdit 控件**：IME/光标免费，但没有块级排版，源码着色只能靠 `EM_SETCHARFORMAT` 拼，长文档性能差 —— 达不到延迟目标。
- **WebView2**：等于把 Chromium 拖进来，与"不要 WebView"的初衷直接冲突，且两套字体渲染对不齐。
- **SDL3 + 自绘**：窗口/IME 抽象比 Win32 多一层不确定性，而我们要的 D2D/DWrite 本来就在系统里。
- **GPUI 式帧循环**：见决定 4。
