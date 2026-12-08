# Builds, runs the headless self-check, and guards the keystroke budget.
#   .\tools\check.ps1         full: build + --smoke + --bench budget
#   .\tools\check.ps1 -Fast   build + --smoke only (pre-commit hook)
#
# The exe is a GUI-subsystem binary: `Start-Process -Wait` and .NET
# Process.WaitForExit can hang on it under a confined token, so run it through
# cmd, which waits for GUI apps reliably.
param([switch]$Fast)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot

# The process that spawned this shell may carry a stale PATH (Scoop rewrites the
# user PATH when a package is added or replaced). Re-read it from the registry.
$env:PATH = [Environment]::GetEnvironmentVariable('Path', 'User') + ';' +
            [Environment]::GetEnvironmentVariable('Path', 'Machine')

function Invoke-Xie {
    param([string]$Exe, [string]$Arguments)
    & cmd.exe /c "`"$Exe`" $Arguments"
    return $LASTEXITCODE
}

Push-Location $root
try {
    $build = 'build-check'

    if (-not (Test-Path (Join-Path $build 'CMakeCache.txt'))) {
        cmake -S . -B $build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'configure failed' }
    }

    cmake --build $build | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }

    $exe = Join-Path $root (Join-Path $build 'xie.exe')

    # Core checks: no window, no DWrite — block table invariants and budget.
    & (Join-Path $root (Join-Path $build 'test_core.exe'))
    if ($LASTEXITCODE -ne 0) { throw "test_core failed: exit $LASTEXITCODE" }

    $code = Invoke-Xie -Exe $exe -Arguments '--smoke'
    if ($code -ne 0) { throw "smoke failed: exit $code" }

    if (-not $Fast) {
        $code = Invoke-Xie -Exe $exe -Arguments '--bench'
        if ($code -ne 0) { throw "bench failed: exit $code" }

        $last = (Get-Content bench.txt | Select-Object -Last 1).Trim()
        $us = [double](($last -split '\s+')[1])
        if ($us -gt 2000) {
            throw ("perf budget: {0:N1} us/keystroke at 100k chars, budget 2000" -f $us)
        }
        'check OK  (smoke + bench: {0:N1} us/keystroke @100k)' -f $us
    } else {
        'check OK  (smoke)'
    }
} finally {
    Pop-Location
}
