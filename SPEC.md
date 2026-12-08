# SPEC — xie（自用）

> 一句话：Windows 上纯 C 写的、自绘的、本地文件优先的 Markdown 源码编辑器 + 预览 + 极简笔记树 + backlink。

## 1. 目标

1. 打开一个 `.md` 就能写，中文输入零顿挫。
2. 一个笔记根，极简树 + `Ctrl+P` 跳转，backlink 面板告诉你"谁引用了我"。
3. 只依赖系统组件（D2D/DWrite/IMM32/Win32）；目前没有第三方依赖——原计划的 `md4c` 没有引入，
   预览由块表派生的显示模型渲染（ADR-0012）。无 C++、无 WebView、无运行时安装。

## 2. 非目标（v1 明确不做）

WYSIWYG 块编辑、数学公式、Mermaid、图片渲染、语法高亮着色（源码视图只做结构着色；预览里的
粗体/斜体/行内代码是显示模型的行内片段，不是 token 高亮）、多标签页、多窗口、插件、同步、
全文搜索、文件新建/删除/重命名/拖拽、重命名改写链接、`[文字](路径.md)` 解析、锚点/别名、标签、
导出、打印、无障碍（UIA）完整支持、i18n。

## 3. 验收数字

| 指标 | 目标 |
|---|---|
| 打开 1 MB / 3 万行 `.md` | ≤ 100 ms（到首帧） |
| 按键 → 屏幕（P95） | ≤ 16 ms |
| 滚动 | 稳定 60 fps，无撕裂 |
| 中文 IME | 微软拼音连续输入 10 分钟不崩；组合串内联显示；候选框跟随光标 |
| 常驻内存（10 MB 文档） | ≤ 150 MB |
| 冷启动到可输入 | ≤ 300 ms |

## 4. 里程碑

### M1 骨架与输入（先当 prototype 跑）
窗口（Per-Monitor V2 DPI）、打开/保存（UTF-8、原子写）、DWrite 自绘文本、光标与点选、`Ctrl+S`、**中文 IME 内联组合**。
**DoD**：用微软拼音连续输入/删除/选中 10 分钟不崩；组合串下划线正确；候选框跟着光标走；文件被正确保存且行尾风格不变。

### M2 块模型与渲染
自研行级扫描器 → 块表（带源区间，见 ADR-0007），块级布局缓存，视口虚拟化（只排相交块 ±1 屏），按键当帧块内即时排版 + 空闲期全量重扫描，按块类型做结构着色（标题加粗加大、引用左侧竖线、代码块等宽底纹）。`md4c` 推迟到预览（T5）再 vendor：它不给源区间。
**DoD**：3 万行文档滚动 60 fps；编辑任一位置时只有所在块重排（用计数器验证）；验收表前两项达标。

### M3 预览
同一 D2D 管道渲染，`Ctrl+E` 在中间区切换，预览与编辑同步滚动（按源区间对齐）。预览由块表派生的
**显示模型**渲染：块标记不画，表格拆单元格，任务列表画复选框（ADR-0012；`md4c` 不引入）。
**DoD**：改一行，预览对应块更新；切换 < 1 帧；表格/任务列表/引用/代码块渲染正确。

### M4 库、树与 backlink
笔记根选择与设置持久化、递归树（含折叠状态、watcher 刷新）、`Ctrl+P` 模糊跳转、索引（全量+增量）、backlink 面板（入链含上下文行 / 出链 / 未解析 / 键冲突警告）。
**DoD**：1 万文件根目录扫描完成 ≤ 3 s 且不阻塞 UI；外部新建文件 1 s 内出现在树里；键冲突时面板明确提示。

### M5 打磨与达标
原子写与外部冲突处理（覆盖/重载）、撤销/重做（动作合并、保存点）、最近文件、窗口几何持久化、`test_core` 无头测试与 fuzz、全部验收数字实测。

## 5. 仓库结构

```
CMakeLists.txt
SPEC.md  GLOSSARY.md  docs/adr/
src/core/        buffer.c blocks.c display.c fileio.c document.c undo.c   (纯 C，无 windows.h)
src/font/        xie_font.h  (接口)  fake_font.c  (测试用)
src/platform/dwrite/  font_dwrite.c
src/ui/          window.c editor.c preview.c utf8.h ime.c view.c tree.c panels.c com_guids.c
src/app/         main.c settings.c
test/            test_core.c
_probe/          d2dtest.c  (真机验证探针，保留作证据)
```

## 6. 构建

```powershell
cmake -S . -B build -G "MinGW Makefiles" `
  -DCMAKE_C_COMPILER="$(where.exe gcc)"
cmake --build build
```

## 7. 测试策略

- `test_core`：无窗口、无 D2D，用 `fake_font` 跑解析/块表/显示模型/撤销/索引。
- 不变量（每轮 fuzz 断言）：块表覆盖全文本且无重叠；显示块与源块 1:1；任意随机编辑后重新解析
  不崩；撤销回原点逐字节等于初值；出链索引与重新全量扫描结果一致。
- UI 手工验收清单写在 `test/manual.md`（M1 起建立，按里程碑累加）。

## 8. 已知风险

| 风险 | 缓解 |
|---|---|
| 自绘 + IME（最大） | M1 先做，不过关就整体重估（回到 RichEdit 方案） |
| DWrite 每块一个 `TextLayout` 的创建开销 | 块级缓存 + 只重建脏块；M2 用计数器验证 |
| md4c 全量重解析在超大文档上的开销 | 已不引入 md4c（ADR-0012）。预览的显示模型随文本重建，块哈希让未变块的 layout 复用；`--bench` 实测 1 MB 编辑后一帧 3.9 ms，首帧 3.0 ms |
| mingw 的 COM 头坑（见 ADR-0001） | `com_guids.c` + `COBJMACROS` 约定 + 一条编译冒烟测试 |
