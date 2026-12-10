# AGENTS.md

Windows 原生 Markdown 编辑器：纯 C11 + Win32 + Direct2D/DirectWrite，自绘、按需重绘。自用为主。

- 设计与验收：`SPEC.md`
- 术语：`GLOSSARY.md`（改代码时用这里的词，别造近义词）
- 决策与理由：`docs/adr/`（改这些决定要写新 ADR，不要静默推翻）

## 构建与验证

要求 `gcc` / `mingw32-make` / `cmake` 在 PATH 上（Scoop 的 `mingw-winlibs` 会把它们加进用户 PATH）。
**每个工具调用都是新进程**，直接调 `cmake` / `gcc` 前先刷新 PATH（`tools/check.ps1` 自己会从
注册表重读，跑它不用刷）：

```powershell
$env:PATH = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + $env:PATH
```

别在 CMake 里写死编译器路径。

```powershell
cmake --preset default
cmake --build build
cmd /c "build\xie.exe --smoke"   # 无窗口自检；GUI 子系统用 cmd 取真实退出码
```

**只有一个构建目录 `build`**：`tools/check.ps1` 用同一个 preset 构建它，所以 `build\xie.exe`
永远是最新通过门禁的二进制；没有第二个 build 目录可以选错。

默认构建会顺带跑 `utf8-check`：源码被外部工具改坏编码时，下一次 `cmake --build build` 就红，
不用等门禁。

窗口类行为只能人工验证，清单在 `test/manual.md`。`--shot` 只覆盖自绘内容；
原生菜单 / 对话框 / IME 候选框可以用 `visual-probe` skill 截真实窗口作为证据。

## 验证入口

- `tools/check.ps1` —— 构建 + 编码/格式/死 API 检查 + `ctest` core + `--smoke`；不带参数还会跑
  `--bench` 的性能/内存/冷启动预算和 30 秒无头 fuzz（`-Fast` 跳过 bench 与 fuzz）。
  脚本未签名，直接 `.\tools\check.ps1` 会被执行策略拒绝，用：
  `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1 [-Fast]`
- 检查都是 CMake target，可以单独跑：`cmake --build build --target smoke-check` /
  `bench-check`（写 `build\bench.txt`）/ `fuzz-check`（30 s）/ `fuzz-10m`（验收 10 分钟）/
  `ime-soak`（10 分钟无头 IME/组合 soak）。
- 10 分钟验收（`fuzz-10m`、`ime-soak`）在评审修复全部提交后跑一次；源码再改，旧日志只算草稿。
- `tools/commit.ps1 -Message "..."` —— 跑 `check.ps1 -Fast`，通过才提交；同样用
  `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\commit.ps1 -Message "..."`。
  pre-commit 钩子是 `sh` 脚本，沙箱里 `sh` 起不来（`Win32 error 5`），git 会直接拒绝提交；
  用这个脚本走同一条检查，别用 `git -c core.hooksPath=` 绕（那才是真的跳过检查）
- 收尾：提交后 `tools/push.ps1` 推送（同样用
  `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\push.ps1`），等 CI
  （windows-latest，跑完整 `check.ps1`，含 bench）绿再关 issue；CI 红就先修，不关。
  不要直接 `git push`：沙箱里 credential helper 会经 `sh` 启动并失败，脚本注释里有原因和做法。
- 代码评审固定在一个提交上：先 commit（必要时打 tag），再开 `code-review`；两个 review
  subagent 返回前不改源码——改了行号会漂移，结论也可能已经过时。若评审期间必须改，对最终
  HEAD 再跑一次评审。修复轮没有 hard finding 即停；judgement 项记成后续 issue。只改注释 /
  文档的修复不必整轮重评。
- 变异验证（临时改坏源码再复原）后先强制重编：删对应 `.obj`，或
  `cmake --build build --clean-first`。同一秒内复原的文件 mtime 可能不新于旧目标文件，
  make 会静默复用改坏的 obj，把"修复无效"演成假象。
- 格式：`cmake --build build --target format` 按 `.clang-format` 重排所有 `.c/.h`；
  `check.ps1` 用 `--target format-check` 拒绝未格式化的文件（找不到 clang-format 时目标打印 skip）。
  CI 用 `pip install clang-format==23.1.1` 装同一版本。版本要和 `.clang-format` 匹配
  （当前 23.1.1），可用 `$env:CLANG_FORMAT` 指定。改配置或换版本时，先挑两三个代表文件
  `--dry-run` 看清差异，再全量 `format`。
- `--smoke` 无可见窗口自检（窗口键位用隐藏窗口）；`--bench` 把分段耗时写到 `bench.txt`
- `test_core --fuzz [秒]` 是无头 core fuzz（默认 600 s）：每轮断言块表平铺、撤销回原点、
  增量索引等于重建，并检查私有内存/句柄包络。`--ime-soak [秒]` 用同样的方式压组合输入路径；
  `--startup-probe` 在真实窗口里量"进程启动 → 首帧"（含设置/树/面板/菜单），≤ 300 ms 退出 0。
  验收数字与测法见 `SPEC.md` §3.1 与 ADR-0016。
- `--shot out.png <选项>` —— 把一帧渲染成 PNG。**看界面用这个，不要让人去截图**；
  完整选项（`--file` / `--text` / `--select` / `--scroll` / `--preview` …）见 `README.md`。
  验收截图提交到 `docs/shots/`，issue 里引这个路径。
  原生菜单 / 对话框 / IME 候选框不在 `--shot` 里，用 `visual-probe` skill。
  例：`build\xie.exe --shot docs\shots\issue-7-preview-m3.png --file test\sample-m3.md --preview`
- `F12` 打开调试覆盖层（dpi、光标坐标、选区矩形数、IME 锚点偏移）

## 硬约束

- **只写 C**，不引入 C++ 翻译单元（ADR-0002）。第三方库只允许 C ABI 或 vendor 源码；当前依赖见 `SPEC.md` §1。
- **工具走 CMake target**（`cmake --build build --target <name>`），不新增检查用 `.ps1` 脚本；
  `check.ps1`、`commit.ps1`、`push.ps1` 是既有编排，不再往里加检查逻辑。
- `src/core/` **不得 include `windows.h`** 或任何 COM 头（ADR-0003）。
- **新的 UI 面板进 `src/ui/panels.c`**（#8 起）；`window.c` 只做消息翻译、绘制装配与既有
  命令，不再往它里面堆面板。
- 渲染是**按需重绘**，不要加常驻帧循环（ADR-0001）。

## Agent skills

### Issue tracker

GitHub Issues in `Coh1e/xie`, via the `gh` CLI. See `docs/agents/issue-tracker.md`.

### Triage labels

Default five-role vocabulary: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: root `GLOSSARY.md` + `docs/adr/`. See `docs/agents/domain.md`.
