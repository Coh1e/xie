# Commit with the pre-commit gate, on machines where the hook cannot run.
#
#   .\tools\commit.ps1 -Message "feat: ..."        run the gate, then commit
#   .\tools\commit.ps1 -MessageFile msg.txt        same, message from a file
#   .\tools\commit.ps1 -Message "..." -AllowHook   let git run the real hook
#
# Why this exists: .githooks/pre-commit is a #!/bin/sh script and git runs
# hooks through sh. Under a confined process (the DSH Windows sandbox and any
# other low-integrity launcher) sh cannot create its signal pipe and dies with
# "fatal error - couldn't create signal pipe, Win32 error 5". Git treats a hook
# that cannot spawn as a refusal, so `git commit` fails outright — and the usual
# escape, `git -c core.hooksPath= commit`, skips the gate silently.
#
# This script closes that gap the honest way: it runs the same gate the hook
# runs (tools/check.ps1 -Fast), and only if that passes does it commit with the
# hook disabled. The gate is executed, not skipped.
#
# In a normal terminal (no sandbox) the hook works, so plain `git commit` is
# still the right thing there; -AllowHook exists so CI and humans can prove
# that path still works.
param(
    [string]$Message,
    [string]$MessageFile,
    [switch]$AllowHook
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not $Message -and -not $MessageFile) {
    throw 'Pass -Message "..." or -MessageFile <path>.'
}

if ($AllowHook) {
    # Let git run .githooks/pre-commit itself.
    Push-Location $root
    try {
        if ($MessageFile) { git commit -F $MessageFile } else { git commit -m $Message }
        exit $LASTEXITCODE
    } finally { Pop-Location }
}

# 1. The gate. Same command the hook runs, -Fast so it stays a pre-commit cost.
& (Join-Path $PSScriptRoot 'check.ps1') -Fast
if ($LASTEXITCODE -ne 0) {
    throw 'check.ps1 -Fast failed; nothing was committed.'
}

# 2. Nothing staged is a mistake worth naming, not a git one-liner.
Push-Location $root
try {
    git diff --cached --quiet
    if ($LASTEXITCODE -eq 0) { throw 'nothing staged (git add first).' }

    # 3. Commit with the hook disabled: the gate above already ran it.
    if ($MessageFile) { git -c core.hooksPath= commit -F $MessageFile }
    else { git -c core.hooksPath= commit -m $Message }
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
