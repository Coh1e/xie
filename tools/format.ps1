# Reformat every tracked .c/.h with the repo's .clang-format.
#   .\tools\format.ps1
# check.ps1 runs the same tool in check mode; this script is the fix command it
# names when a file is not clean.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'clang-format-tool.ps1')

$root = Split-Path -Parent $PSScriptRoot
$exe = Get-ClangFormat
if (-not $exe) {
    throw 'clang-format not found: install LLVM, pip install clang-format, or set CLANG_FORMAT'
}

Push-Location $root
try {
    $files = @(git ls-files -- '*.c' '*.h')
    foreach ($rel in $files) {
        & $exe -i --style=file $rel
        if ($LASTEXITCODE -ne 0) { throw "clang-format failed on $rel" }
    }
    'formatted {0} C file(s)' -f $files.Count
} finally {
    Pop-Location
}
