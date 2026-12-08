# Builds, checks text encoding, formatting and dead API, runs the headless
# self-check, and guards the keystroke budget.
#   .\tools\check.ps1         full: build + --smoke + --bench budget
#   .\tools\check.ps1 -Fast   encoding/format + build + --smoke only (pre-commit hook)
#
# The formatter itself is a CMake target (see CMakeLists.txt); this script only
# drives the build. The exe is a GUI-subsystem binary: `Start-Process -Wait` and
# .NET Process.WaitForExit can hang on it under a confined token, so run it
# through cmd, which waits for GUI apps reliably.
param([switch]$Fast)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot

# The process that spawned this shell may carry a stale PATH (Scoop rewrites the
# user PATH when a package is added or replaced). Prepend the registry copy so
# the tools it names win, but KEEP the inherited PATH: CI (msys2/setup-msys2)
# and other launchers inject their toolchain through the environment only, and
# overwriting would drop it and fail to find gcc.
$env:PATH = [Environment]::GetEnvironmentVariable('Path', 'User') + ';' +
            [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' +
            $env:PATH

function Invoke-Xie {
    param([string]$Exe, [string]$Arguments)
    & cmd.exe /c "`"$Exe`" $Arguments"
    return $LASTEXITCODE
}

# Remove a function's body so "used only by the self-check harness" counts as
# unused. Brace matching is enough for this codebase's formatting.
function Remove-Body {
    param([string]$Text, [string]$Name)
    # Only a definition at column 0 counts: a call site must not match, or this
    # would delete the caller's tail instead of the harness body.
    $m = [regex]::Match($Text, "(?m)^(?:int|void)\s+$([regex]::Escape($Name))\s*\(")
    if (-not $m.Success) { return $Text }

    $idx = $m.Index
    $start = $Text.IndexOf('{', $idx)
    if ($start -lt 0) { return $Text }
    $depth = 0
    for ($i = $start; $i -lt $Text.Length; $i++) {
        if ($Text[$i] -eq '{') { $depth++ }
        elseif ($Text[$i] -eq '}') {
            $depth--
            if ($depth -eq 0) { return $Text.Remove($idx, $i - $idx + 1) }
        }
    }
    return $Text
}

# Every tracked text file must be valid UTF-8. A PowerShell Get-Content /
# Set-Content round trip on Windows PowerShell 5.1 reads with the ANSI code page,
# and writing that back truncated a UTF-8 em dash into E2 80 3F and ate the
# following newline (ticket #2). An editor that substitutes invalid bytes hides
# the damage, so check the bytes themselves.
function Test-Utf8 {
    param([string]$Root)

    $patterns = @('*.c', '*.h', '*.md', '*.ps1', '*.txt', '*.json', '*.yml',
        '.gitattributes', '.gitignore', '.githooks/*', '.clang-format')
    $paths = @(git -C $Root ls-files -- $patterns)
    if ($LASTEXITCODE -ne 0) { throw 'git ls-files failed' }

    $strict = New-Object System.Text.UTF8Encoding($false, $true)
    $bad = @()
    foreach ($rel in $paths) {
        $full = Join-Path $Root $rel
        if (-not (Test-Path -LiteralPath $full)) { continue }
        try {
            $null = $strict.GetString([System.IO.File]::ReadAllBytes($full))
        } catch {
            $bad += $rel
        }
    }

    if ($bad.Count -gt 0) {
        foreach ($rel in $bad) { Write-Host "not utf-8: $rel" }
        throw ("{0} text file(s) are not valid UTF-8: a Set-Content round trip writes ANSI" -f $bad.Count)
    }
}

# A public function that nothing in src calls is a function that was built but
# never wired up — exactly the miss that made ticket #3 look done. Declarations
# may opt out with a "test seam" comment.
#
# The regex below is deliberately loose (any xie_* token followed by "("), which
# means a PROSE comment such as "returns XIE_SAVE_OVERWROTE (the caller writes)"
# registers as a declaration too. That is a known false positive: reword the
# comment so the name is not immediately followed by a parenthesis.
function Test-DeadApi {
    param([string]$Root)

    $declared = @{}
    Get-ChildItem (Join-Path $Root 'src') -Recurse -Filter *.h | ForEach-Object {
        $lines = Get-Content $_.FullName
        for ($i = 0; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -match '\b(xie_[A-Za-z0-9_]+)\s*\(') {
                $name = $Matches[1]
                $seam = $lines[$i] -match 'test seam'
                if (-not $seam -and $i -gt 0 -and $lines[$i - 1] -match 'test seam') { $seam = $true }
                $declared[$name] = $seam
            }
        }
    }

    $sources = @()
    Get-ChildItem (Join-Path $Root 'src') -Recurse -Filter *.c | ForEach-Object {
        $text = Get-Content $_.FullName -Raw
        foreach ($harness in 'xie_smoke', 'xie_bench', 'xie_shot') {
            $text = Remove-Body -Text $text -Name $harness
        }
        $sources += $text
    }

    $dead = @()
    foreach ($name in $declared.Keys) {
        if ($declared[$name]) { continue }
        # A definition sits at column 0; a call site is indented. Horizontal
        # whitespace only ([ ^\S\r\n], i.e. space or tab): \s also matches a
        # newline, so with \s the pattern reached back through the end of the
        # previous line and counted the column-0 definition itself as an
        # indented call. That made every declaration look used, and this whole
        # check never fired.
        $pattern = "(?m)^[ \x09]+.*\b$([regex]::Escape($name))\s*\("
        $used = $false
        foreach ($src in $sources) {
            if ([regex]::IsMatch($src, $pattern)) { $used = $true; break }
        }
        if (-not $used) { $dead += $name }
    }

    if ($dead.Count -gt 0) {
        foreach ($name in ($dead | Sort-Object)) { Write-Host "dead api: $name is declared but never called from src/" }
        throw ("{0} declared function(s) have no caller in src/" -f $dead.Count)
    }
}

Push-Location $root
try {
    Test-Utf8 -Root $root

    $build = 'build-check'

    # Configure every run: it is cheap, and it is what registers the tooling
    # targets (format-check) for a build directory created before they existed.
    cmake -S . -B $build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'configure failed' }

    # The formatter is a CMake target. CI skips it: the runner's clang-format
    # version is not pinned to the developer's, and two versions disagree about
    # unchanged files. The pre-commit gate is the enforcement point. Run it
    # through cmd so clang-format's diagnostics reach the console instead of
    # becoming a PowerShell NativeCommandError.
    if (-not $env:GITHUB_ACTIONS) {
        & cmd.exe /c "cmake --build $build --target format-check"
        if ($LASTEXITCODE -ne 0) {
            throw 'format check failed; run: cmake --build build --target format'
        }
    }

    cmake --build $build | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }

    $exe = Join-Path $root (Join-Path $build 'xie.exe')

    Test-DeadApi -Root $root

    # Core checks: no window, no DWrite — block table invariants and budget.
    & (Join-Path $root (Join-Path $build 'test_core.exe'))
    if ($LASTEXITCODE -ne 0) { throw "test_core failed: exit $LASTEXITCODE" }

    $code = Invoke-Xie -Exe $exe -Arguments '--smoke'
    if ($code -ne 0) { throw "smoke failed: exit $code" }

    if (-not $Fast) {
        $code = Invoke-Xie -Exe $exe -Arguments '--bench'
        if ($code -ne 0) { throw "bench failed: exit $code" }

        # bench.txt has two tables: the keystroke table whose rows are plain
        # numbers, then the open table whose rows start with "1 MB". The budget
        # applies to the 100000-chars row of the first one.
        $rows = @(Get-Content bench.txt | Where-Object { $_ -match '^\s*\d+\s+[\d.]+\s+[\d.]+' })
        if ($rows.Count -lt 4) { throw 'bench.txt has no keystroke table' }
        $cols = @(($rows[$rows.Count - 1] -split '\s+') | Where-Object { $_ })
        $us = [double]$cols[1]
        if ($us -gt 2000) {
            throw ("perf budget: {0:N1} us/keystroke at 100k chars, budget 2000" -f $us)
        }

        # Open budget (SPEC 3): 1 MB to first frame, <= 100 ms. A missing row
        # is a failure, not a skip: a bench that stopped emitting it must not
        # turn a real criterion into a silent pass.
        $open = @(Get-Content bench.txt | Where-Object { $_ -match '^\s*1 MB\s' })
        if ($open.Count -lt 1) { throw 'bench.txt has no 1 MB open row' }
        if ($open.Count -gt 1) {
            # bench.txt is truncated by the keystroke bench and appended to by
            # the open bench, so exactly one row is expected. More means a
            # stale file survived a failed truncate.
            throw ("bench.txt has {0} 1 MB open rows, expected 1" -f $open.Count)
        }
        $openCols = @(($open[-1] -split '\s+') | Where-Object { $_ })
        $openMs = [double]$openCols[2]
        if ($openMs -gt 100) {
            throw ("perf budget: 1 MB open {0:N2} ms to first frame, budget 100" -f $openMs)
        }
        'check OK  (smoke + bench: {0:N1} us/keystroke @100k, {1:N2} ms open @1MB)' -f $us, $openMs
    } else {
        'check OK  (smoke)'
    }
} finally {
    Pop-Location
}
