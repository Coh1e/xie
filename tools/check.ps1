# The commit gate: configure, run the CMake checks (UTF-8, dead API, format),
# build, then ctest, plus the bench budget unless -Fast.
#   .\tools\check.ps1         full
#   .\tools\check.ps1 -Fast   skips the bench budget (pre-commit hook)
#
# The checks themselves are CMake targets (CMakeLists.txt); this script only
# drives them and parses the bench output. The exe is a GUI-subsystem binary:
# `Start-Process -Wait` and .NET Process.WaitForExit can hang on it under a
# confined token, so run it through cmd, which waits for GUI apps reliably.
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

Push-Location $root
try {
    $build = 'build' # the same tree `cmake --preset default` configures, and the one humans run

    # One build directory for the human and the gate. The preset is the single
    # source of the configure flags (MinGW Makefiles, Release, binaryDir build),
    # so `build\xie.exe` is always the binary this gate just checked. Reconfigure
    # every run (cheap) so a build tree created before a target existed picks it
    # up.
    cmake --preset default | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'configure failed (cmake --preset default)' }

    # The checks are CMake targets. cmd keeps their diagnostics visible instead
    # of PowerShell turning stderr into a NativeCommandError.
    & cmd.exe /c "cmake --build $build --target utf8-check"
    if ($LASTEXITCODE -ne 0) { throw 'utf8 check failed: a text file is not valid UTF-8' }

    & cmd.exe /c "cmake --build $build --target dead-api-check"
    if ($LASTEXITCODE -ne 0) {
        throw 'dead api check failed: a declared xie_* function has no caller in src/'
    }

    & cmd.exe /c "cmake --build $build --target format-check"
    if ($LASTEXITCODE -ne 0) {
        throw 'format check failed; run: cmake --build build --target format'
    }

    cmake --build $build | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }

    & cmd.exe /c "ctest --test-dir $build --output-on-failure"
    if ($LASTEXITCODE -ne 0) { throw 'ctest failed' }

    $exe = Join-Path $root (Join-Path $build 'xie.exe')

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
