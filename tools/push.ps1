# Push with the gh token, bypassing git's credential helpers.
#
# Why: git runs credential helpers through sh, and the DSH Windows sandbox
# cannot start sh ("couldn't create signal pipe, Win32 error 5"). git then
# fails with "could not read Username" even though gh is logged in. This
# script passes the token as a Basic auth header through git's environment
# config, so no helper is involved and the token never appears on the command
# line.
#
#   .\tools\push.ps1                     # origin/master
#   .\tools\push.ps1 -Remote origin -Branch master
#
# The commit gate is not bypassed: commits still go through commit.ps1. The
# script is unsigned, so run it the same way:
#   powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\push.ps1
param(
    [string]$Remote = 'origin',
    [string]$Branch = 'master'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

Push-Location $root
try {
    # A preflight separates "no network / bad token" from "git cannot use the
    # credential helper": before this script, both looked like one opaque push
    # failure and cost several attempts to tell apart.
    $login = gh api user --jq .login 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "gh api user failed (GitHub unreachable or gh token invalid): $login`nNothing was pushed. Check the network and run: gh auth login"
    }

    $token = (gh auth token).Trim()
    if (-not $token) {
        throw 'gh auth token is empty. Run: gh auth login'
    }

    # Basic auth: any user name works with a PAT, the token is the password.
    $basic = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes("x-access-token:$token"))

    # git reads GIT_CONFIG_COUNT / KEY_n / VALUE_n as an extra config layer.
    # Using it keeps the token out of argv (visible in process listings) and
    # works without sh.
    $env:GIT_TERMINAL_PROMPT = '0'
    $env:GIT_CONFIG_COUNT = '1'
    $env:GIT_CONFIG_KEY_0 = 'http.extraheader'
    $env:GIT_CONFIG_VALUE_0 = "AUTHORIZATION: basic $basic"

    git push $Remote $Branch
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
