# ADR-0002：语言与依赖边界 —— 只写 C

- 状态：接受
- 日期：2026-12-07

## 背景

用户要求"**C 优先，C++ 非必要不引入**"。这条约束比它听起来更强：它砍掉了几乎所有现成的 GUI 底座。

| 常见方案 | 实际语言 | 结果 |
|---|---|---|
| Qt6 / QML | C++ | 出局 |
| Dear ImGui | C++ | 出局 |
| Skia / Blend2D | C++（有 C API 但库本身是 C++ 运行时） | 出局 |
| Slint / RmlUi | C++ | 出局 |
| GPUI | Rust | 出局 |

## 决定

1. **源码只允许 C11**。仓库内不出现 `.cpp`/`.cc`/`.cxx` 目标文件。
2. **允许链接导出 C ABI 的库**，哪怕其实现语言不是 C。Windows 的 D2D/DWrite/IMM32 本身就是 COM 的 C ABI，属此列。
3. **允许第三方 C 库**，但必须能 vendor 源码或静态链接，且不引入构建期代码生成器。v1 只有 `md4c`（Markdown 解析）与 `wcwidth` 式的少量小工具。
4. **逃生口**：若某天真必须引入 C++，只能是一个**独立静态库、导出 C ABI、单独一份 ADR**；主程序仍然只写 C。v1 的代码不得为将来留 C++ 接口形状。
5. 构建：CMake `LANGUAGES C` + Ninja（或 MinGW Makefiles）+ mingw-w64 gcc 15.2。

## 后果

- 没有 RAII、没有模板、没有 `std::string`：所有资源手动管，统一用 `xie_release()` 包装 `IUnknown::Release`，所有分配点集中。
- 没有异常：所有可能失败的调用返回 `HRESULT` 或错误码，`goto cleanup` 风格的清理。
- 接口用函数表（`struct xie_font_vtbl`）代替虚函数。
- 好处：编译快、二进制小、依赖面窄；mingw 15.2 对 C11 + COM 支持完整（已实测）。

## 被否掉的方案

- "只写 C，但用 C++ 编译"：会把 ABI、异常、模板实例化的复杂度偷偷带回来，违背约束原意。
- 用 MSVC 家族换取更完整的 SDK：mingw 15.2 已经提供 `d2d1.h`/`dwrite.h`/`d3d11.h` 与导入库，实测可链接，不值得多装 4 GB。
