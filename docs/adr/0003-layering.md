# ADR-0003：分层 —— 纯引擎 / 字体接口 / 平台层，参考 quiet.md

- 状态：接受
- 日期：2026-12-07

## 背景

用户明确表示喜欢 [quiet.md](https://github.com/s1dashu/quiet-md) 的设计。它的关键取舍（据其 README 与架构文）：

- Cargo workspace 两个 crate：`crates/core`（`fdl_core`，约 1 万行，**GPUI-free**：文档模型、DocxXML 解析/序列化、撤销、版本历史）+ 应用 crate（块树、编辑内核、GPU 渲染）。
- 一篇文档在内存里是**block 树**，在磁盘上是一份 DocxXML；编辑器把树画成**虚拟化列表**，只渲染可见块，百万字文档每帧约 6ms。
- UI 层只把键鼠事件翻译成 Core 的方法调用；Core 的模型不变量（永远合法、可存盘、可撤销）用随机 fuzz 压。
- GitHub: <https://github.com/s1dashu/quiet-md>；架构综述：<https://deepwiki.com/s1dashu/quiet-md>

我们不能复用它的 Rust/GPUI，但可以直接继承它的**分层与职责划分**。

## 决定

四层，依赖单向向下：

```
xie_app   设置、文件对话框、启动流程、窗口生命周期
  xie_ui     Win32 消息、IME、树/面板/视口、D2D 绘制
    xie_font   C 函数表：测量、排版、命中测试、绘制字形（接口，无实现）
      xie_core  文本缓冲、行索引、md4c 解析 → 块表、撤销、链接索引（不 include windows.h）
```

- **`xie_core` 不 include `windows.h`、不碰 COM、不碰 DWrite**。只依赖 `md4c` 与标准 C 库。可编成 CLI 测试二进制，将来可编 WASM。
- **`xie_font` 是窄接口**：`measure/ layout_block / hit_test / caret_rect`，用结构体函数表。真实实现 `xie_font_dwrite`；测试实现 `xie_font_fake`（等宽假字体）用于无头测试。
- **`xie_ui`** 只做三件事：把消息变成 core 命令、把 core 的输出变成绘制调用、持有窗口资源。
- 与 quiet.md 一致的：编辑器状态全在 core；UI 无状态（除视口滚动量与 IME 组合串）。

## 与 quiet.md 的关键差异（必须记住）

| | quiet.md | 本项目 |
|---|---|---|
| 权威文档 | block 树，落盘 DocxXML | **`.md` 文本缓冲**，block 表是派生视图 |
| 编辑 | 直接改 block 树 | 改文本 + 重解析（空闲期全量，按键当帧块内即时排版） |
| 后果 | 样式可存在于树上 | **任何特性都必须能往返成 Markdown 文本**，不允许内存独有格式 |

这条差异决定了很多事：不能有"样式但不落文本"的富文本能力；表格/任务列表只能取其 md4c 能往返的子集。

## 后果

- 核心可用无头 fuzz：随机插入/删除后断言 `buffer` 可重新解析、块表覆盖全文本、撤销回原点后逐字节等于初始。
- 渲染层可以整体替换（例如将来换 SDL3 + Skia）而不动 core。
- 代价：多一层函数表间接调用；排版结果要跨层传，用 `struct xie_block_layout` 承载。

## 更新（2026-12-08）

上面的分层图与依赖写于 T3 之前。现在 `xie_core` 只依赖标准 C 库：md4c 没有引入，预览由块表
派生的显示模型渲染（ADR-0012）。`xie_font` 这一层也还没有落地——界面直接用 DWrite，等 M5
需要无头字体测例时再抽。

设置持久化（`src/ui/settings.c`）与文件对话框一样落在 ui：它们都是 Win32 profile/commdlg
的平台调用，app 只保留启动分派与进程级入口，避免 ui 反向依赖 app（#4 评审修复）。

