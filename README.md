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

只有一个构建目录 `build`（`tools/check.ps1` 也用同一个 preset 构建它），跑 `build\xie.exe`。

PATH 是旧的（比如从更新前的终端启动的进程）就先刷新；每次新进程都要刷：

```powershell
$env:PATH = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + $env:PATH
```

## 检查

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1   # 构建 + 自检 + 性能预算
git config core.hooksPath .githooks                                   # 让 pre-commit 跑 -Fast
```

`--shot out.png [--file <路径>] [--vault <目录>] [--text <文本>] [--type <文本>] [--compose <文本>]
[--select <a>,<b>] [--scroll <dips>] [--preview] [--palette <文本>]` 会把一帧渲染成 PNG，便于不看屏幕就核对绘制结果
（`--file` 渲染任意文档，`--vault` 把树侧栏渲染成指定笔记根，`--preview` 渲染预览而不是源码，
`--palette` 打开 Ctrl+P 快速跳转并键入查询）。验收截图提交在 [`docs/shots/`](docs/shots/)。

## 运行

```powershell
build\xie.exe            # 窗口
build\xie.exe --smoke    # 无窗口自检：建 D2D/DWrite 设备并排版一段文本，返回 0 即通过
```

首次启动会要求选一个笔记根目录，存进 `%APPDATA%\xie\settings.ini`；树侧栏只显示 `.md`
和含有 `.md` 的目录，折叠状态也存这个文件。打开笔记根外的文件时树不动，反向链接面板显示
“不在笔记根内”（ADR-0004）。

侧栏底部是反向链接面板：入链（带上下文行）、出链、未解析、键冲突警告；点行打开对应文件并
落到链接那一行。`Ctrl+P` 按文件名模糊跳转（ADR-0014）。

`Ctrl+E` 在当前区域切换源码 / 预览；预览只读，滚动位置按块锚点与源码同步（ADR-0012）。

## 当前状态

进度以 [SPEC.md](SPEC.md) 的里程碑和 [GitHub issues](https://github.com/Coh1e/xie/issues) 为准；
本文件只讲怎么构建、运行、验证。手工验收清单见 [test/manual.md](test/manual.md)。

## 目录

```
src/core/buffer.c       文本缓冲（纯 C，无 Windows 依赖）
src/core/blocks.c       块扫描器（平铺全文的块表，ADR-0007）
src/core/display.c      显示模型：块表 → 预览行 / 表格单元格（纯 C，ADR-0012）
src/core/fileio.c       文件字节 ↔ 缓冲文本：BOM、行尾风格（纯 C，ADR-0008）
src/core/document.c     当前文件：路径、脏标记、冲突判定、标题（纯 C）
src/core/index.c        链接索引：`[[笔记键]]` 语法、键解析与冲突（纯 C，ADR-0004/0014）
src/core/undo.c         撤销/重做：反向补丁、动作合并、保存点（纯 C，ADR-0009）
src/core/vault.c        笔记根模型：路径过滤、排序、折叠与树行（纯 C，ADR-0004）
src/ui/editor.c         光标、选区、剪贴板、IME、UTF-8↔UTF-16、源码绘制
src/ui/preview.c        预览：排版、块高、块锚点滚动、D2D 绘制（ADR-0012）
src/ui/tree.c           树侧栏：递归扫描、ReadDirectoryChangesW、防抖、绘制
src/ui/panels.c         backlink 面板与 Ctrl+P：索引 worker、watcher、行模型、绘制（ADR-0014）
src/ui/settings.c       %APPDATA%\xie\settings.ini：笔记根与折叠状态
src/ui/utf8.h           编辑器与预览共用的 UTF-8 ↔ UTF-16 助手
src/ui/sysfile.c        文件对话框、文件夹选择、读盘、原子写（Win32）
src/ui/window.c         Win32 窗口、消息循环、IME 管道、D2D 资源、打开/保存命令
src/app/main.c          入口、DPI 感知、--smoke / --shot / --bench 分派
src/ui/com_guids.c      mingw 缺失的 IID 定义（见 ADR-0001）
_probe/d2dtest.c        真机可行性探针（保留作证据）
```
