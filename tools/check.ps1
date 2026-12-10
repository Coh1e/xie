# The commit gate: configure, run the CMake checks (UTF-8, dead API, format),
# build, then core tests + headless smoke, plus the bench budgets and a short
# fuzz unless -Fast.
#   .\tools\check.ps1         full
#   .\tools\check.ps1 -Fast   skips bench + fuzz (pre-commit hook)
#
# This script is orchestration only: every check is a CMake target, and each
# target enforces its own budget by exit code (AGENTS: tooling is a target).
# The exe is a GUI-subsystem binary, so it is launched through cmd, which waits
# for GUI apps reliably under a confined token.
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

function Invoke-BuildTarget {
    param([string]$Build, [string]$Target, [string]$What)
    & cmd.exe /c "cmake --build $Build --target $Target"
    if ($LASTEXITCODE -ne 0) {
        throw "$What failed (exit $LASTEXITCODE)"
    }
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

    # cmd keeps the targets' diagnostics visible instead of PowerShell turning
    # stderr into a NativeCommandError.
    Invoke-BuildTarget -Build $build -Target 'utf8-check' -What 'utf8 check (a text file is not valid UTF-8)'
    Invoke-BuildTarget -Build $build -Target 'dead-api-check' -What 'dead api check (a declared xie_* function has no caller in src/)'
    Invoke-BuildTarget -Build $build -Target 'format-check' -What 'format check (run: cmake --build build --target format)'

    cmake --build $build | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }

    # Core tests stay in ctest; the UI self-check, bench and fuzz are build
    # targets so the same commands work by hand.
    & cmd.exe /c "ctest --test-dir $build --output-on-failure -R core"
    if ($LASTEXITCODE -ne 0) { throw 'core tests failed' }

    Invoke-BuildTarget -Build $build -Target 'smoke-check' -What 'smoke check (xie --smoke)'

    if (-not $Fast) {
        # bench-check enforces every SPEC §3 budget (keystroke, open, frame
        # P95s, memory, cold start, 10k-file scans) and writes build\bench.txt.
        Invoke-BuildTarget -Build $build -Target 'bench-check' -What 'bench (a SPEC §3 budget was exceeded)'
        # The acceptance run is fuzz-10m; the gate runs 30 s of the same walk.
        Invoke-BuildTarget -Build $build -Target 'fuzz-check' -What 'fuzz (test_core --fuzz 30)'
        'check OK  (smoke, fuzz 30 s, bench budgets)'
    } else {
        'check OK  (smoke)'
    }
} finally {
    Pop-Location
}
