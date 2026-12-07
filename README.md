# qm

Windows 上自用的 Markdown 源码编辑器。纯 C（C11），自绘，本地文件优先。

- 设计文档：[SPEC.md](SPEC.md)、[GLOSSARY.md](GLOSSARY.md)、[docs/adr/](docs/adr/)
- 参考实现：<https://github.com/s1dashu/quiet-md>（Rust + GPUI；我们只借分层与职责划分，不借语言与存储格式）

## 构建

需要 Scoop 的 mingw-w64 gcc（本机已有 15.2.0），CMake 3.20+。

```powershell
$env:PATH = 'C:\Users\Neo\scoop\shims;' + $env:PATH
cmake -S . -B build -G "MinGW Makefiles" `
  -DCMAKE_C_COMPILER="C:\Users\Neo\scoop\apps\gcc\current\bin\gcc.exe" `
  -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## 运行

```powershell
build\qm.exe            # 窗口
build\qm.exe --smoke    # 无窗口自检：建 D2D/DWrite 设备并排版一段文本，返回 0 即通过
```

## 当前状态

M1 进行中。已通过：设备创建、文本排版、窗口骨架、DPI 感知、按需重绘、`--smoke` 自检。
未做：光标、选区、中文输入法组合串、打开/保存、撤销。

## 目录

```
src/app/main.c          入口、DPI 感知、--smoke 分派
src/ui/window.c         Win32 窗口 + D2D 渲染 + DWrite 排版
src/ui/com_guids.c      mingw 缺失的 IID 定义（见 ADR-0001）
src/ui/compat.h         COBJMACROS / 包含顺序约定
_probe/d2dtest.c        真机可行性探针（保留作证据）
```
