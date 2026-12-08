# xie

Windows 上自用的 Markdown 源码编辑器。纯 C（C11），自绘，本地文件优先。

- 设计文档：[SPEC.md](SPEC.md)、[GLOSSARY.md](GLOSSARY.md)、[docs/adr/](docs/adr/)
- 参考实现：<https://github.com/s1dashu/quiet-md>（Rust + GPUI；我们只借分层与职责划分，不借语言与存储格式）

## 构建

需要 `gcc`、`mingw32-make`、`cmake` 在 PATH 上。Scoop 装 `mingw-winlibs` 会自动把
`%USERPROFILE%\scoop\apps\mingw-winlibs\current\bin` 加进用户 PATH（它不用 shim）。

```powershell
cmake --preset default
cmake --build build
```

PATH 是旧的（比如从更新前的终端启动的进程）就先刷新：

```powershell
$env:PATH = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine')
```

## 检查

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1   # 构建 + 自检 + 性能预算
git config core.hooksPath .githooks                                   # 让 pre-commit 跑 -Fast
```

`--shot out.png` 会把一帧渲染成 PNG，便于不看屏幕就核对绘制结果。

## 运行

```powershell
build\xie.exe            # 窗口
build\xie.exe --smoke    # 无窗口自检：建 D2D/DWrite 设备并排版一段文本，返回 0 即通过
```

## 当前状态

M1 进行中。已完成：设备创建、文本排版、窗口骨架、DPI 感知、按需重绘、光标、点选与拖动选区、
方向键/Home/End/Ctrl+左右、Backspace/Delete、剪贴板（C/X/V）、中文输入法组合串内联绘制与候选框跟随、滚轮滚动、`F12` 调试覆盖层、`--smoke` 自检。

**中文输入法已在真机验证通过**（候选框定位的坑与解法见 [ADR-0005](docs/adr/0005-ime-candidate-position.md)）。

未做：打开/保存文件、撤销、Markdown 着色、滚动条。手工验收清单见 [test/manual-m1.md](test/manual-m1.md)。

## 目录

```
src/core/buffer.c       文本缓冲（纯 C，无 Windows 依赖）
src/ui/editor.c         光标、选区、剪贴板、IME、UTF-8↔UTF-16、绘制
src/ui/window.c         Win32 窗口、消息循环、IME 管道、D2D 资源
src/app/main.c          入口、DPI 感知、--smoke 分派
src/ui/com_guids.c      mingw 缺失的 IID 定义（见 ADR-0001）
_probe/d2dtest.c        真机可行性探针（保留作证据）
```
