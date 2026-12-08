# Locate clang-format for the format gate and tools/format.ps1.
# Dot-source this file, then call Get-ClangFormat; it returns $null when nothing
# is found. $env:CLANG_FORMAT wins so a machine can pin one version, which
# matters because two clang-format versions can disagree about the same file.
function Get-ClangFormat {
    if ($env:CLANG_FORMAT -and (Test-Path -LiteralPath $env:CLANG_FORMAT)) {
        return $env:CLANG_FORMAT
    }

    $cmd = Get-Command clang-format -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    # Visual Studio Code's C/C++ extension bundles clang-format, so a machine
    # with the extension needs no separate LLVM install.
    $bundled = Get-ChildItem "$env:USERPROFILE\.vscode\extensions\ms-vscode.cpptools-*\LLVM\bin\clang-format.exe" `
        -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
    if ($bundled) { return $bundled }

    foreach ($path in @('C:\Program Files\LLVM\bin\clang-format.exe',
            'C:\Program Files (x86)\LLVM\bin\clang-format.exe')) {
        if (Test-Path -LiteralPath $path) { return $path }
    }
    return $null
}
