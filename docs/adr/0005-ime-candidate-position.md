# ADR-0005：输入法候选框定位必须回答 `IMR_QUERYCHARPOSITION`

- 状态：接受，已在真机验证（Windows 10 + 微软拼音）
- 日期：2026-12-07

## 背景

自绘编辑器要自己画组合串（`GCS_COMPSTR` 内联绘制、带下划线），同时必须把输入法的**候选框**放到光标下方。按文档最直觉的做法是 `ImmSetCandidateWindow` + `CANDIDATEFORM`，实测**完全无效**：候选框位置纹丝不动，调多少参数都没用。

## 结论

微软拼音是 **TSF 输入法**。它不读 `CANDIDATEFORM`，而是通过 `WM_IME_REQUEST` 向宿主索要文字位置：

- `IMR_QUERYCHARPOSITION` → 宿主填 `IMECHARPOSITION`（`pt` 该字符屏幕左上角、`cLineHeight` 行高、`rcDocument` 客户区屏幕矩形），返回 `TRUE`。
- `IMR_COMPOSITIONWINDOW` → 宿主返回带真实矩形的 `COMPOSITIONFORM`（`CFS_RECT`，不是 `CFS_POINT`）。

**这是唯一有效的通道。** 不回答它，候选框就落在输入法自己的推算位置上（实测偏下约 55px）。

## 踩过的坑（都不要再走一遍）

| 尝试 | 结果 |
|---|---|
| 只调 `ImmSetCandidateWindow(CANDIDATEFORM)` | 无效。位置不动，参数改了也没反应 |
| 加 `ImmSetCompositionWindow(CFS_POINT)` | 只让候选框的左边缘对齐到光标，垂直仍偏 55px |
| 改成 `CFS_RECT` 给真实矩形 | 同上，仍偏 |
| 在 `WM_IME_NOTIFY(IMN_SETCOMPOSITIONWINDOW)` 里再同步 | **无限递归 → 栈溢出闪退**（`ImmSetCompositionWindow` 会回抛这条通知） |
| 把校准偏移接到 `CANDIDATEFORM` 上 | 数字在变、候选框不动——正是这条观测证明它读的不是这个通道 |
| 回答 `IMR_QUERYCHARPOSITION` | ✅ 位置正确 |

## 实现要点

- 组合串的每个字符都要能报出屏幕坐标：按 `IMECHARPOSITION.dwCharPos`（组合串内的 UTF-16 下标）取位置，不是一律用光标位置。编辑器侧为此暴露了 `xie_ed_composition_point`。
- `ime_sync` 要有重入保护，并在 `WM_IME_STARTCOMPOSITION` / `WM_IME_COMPOSITION` / `IMN_OPENCANDIDATE` / `IMN_CHANGECANDIDATE` / 组合中滚轮时都同步一次。
- 坐标必须按窗口 DPI 由 DIP 换算到物理像素，再 `ClientToScreen`；否则 125%/150% 缩放下会整体偏移。
- 保留 `F12` 覆盖层 + `Ctrl/Shift+滚轮` 校准偏移：换输入法（搜狗、微信输入法等 IMM32 实现会读 `CANDIDATEFORM`）或换缩放时，仍有微调手段。

## 后果

- 候选框定位依赖「宿主响应 `WM_IME_REQUEST`」，这也是 Scintilla、Chrome 等自绘编辑器的做法。
- 组合串仍然由我们自己绘制，位置与光标严格一致——这是选择自绘而非 RichEdit 的代价，现在代价已付清。
