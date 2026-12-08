# AGENTS.md

Windows 原生 Markdown 编辑器：纯 C11 + Win32 + Direct2D/DirectWrite，自绘、按需重绘。自用为主。

- 设计与验收：`SPEC.md`
- 术语：`GLOSSARY.md`（改代码时用这里的词，别造近义词）
- 决策与理由：`docs/adr/`（改这些决定要写新 ADR，不要静默推翻）

## 构建与验证

要求 `gcc` / `mingw32-make` / `cmake` 在 PATH 上（Scoop 的 `mingw-winlibs` 会把它们加进用户 PATH）。
传给 agent 的 shell 如果 PATH 是旧的，先重新读一次用户 PATH，别在 CMake 里写死编译器路径。

```powershell
cmake --preset default
cmake --build build
build\xie.exe --smoke      # 无窗口自检，退出码 0 即通过
```

窗口类行为只能人工验证，清单在 `test/manual-m1.md`。

## 验证入口

- `tools/check.ps1` —— 构建 + 自检 + 死 API 检查；不带参数还会跑性能预算（`-Fast` 跳过 bench）
- `--smoke` 无窗口自检；`--bench` 把分段耗时写到 `bench.txt`
- `--shot out.png [--type <文本>] [--select <a>,<b>] [--scroll <dips>]` —— 把一帧渲染成 PNG。
  **看界面用这个，不要让人去截图**；带上状态参数就能核对选区、滚动、输入后的画面
- `F12` 打开调试覆盖层（dpi、光标坐标、选区矩形数、IME 锚点偏移）

## 硬约束

- **只写 C**，不引入 C++ 翻译单元（ADR-0002）。第三方库只允许 C ABI 或 vendor 源码，当前只有 `md4c`（尚未接入）。
- `src/core/` **不得 include `windows.h`** 或任何 COM 头（ADR-0003）。
- 渲染是**按需重绘**，不要加常驻帧循环（ADR-0001）。

## Agent skills

### Issue tracker

GitHub Issues in `Coh1e/xie`, via the `gh` CLI. See `docs/agents/issue-tracker.md`.

### Triage labels

Default five-role vocabulary: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: root `GLOSSARY.md` + `docs/adr/`. See `docs/agents/domain.md`.
