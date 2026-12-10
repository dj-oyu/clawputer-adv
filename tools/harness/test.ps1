param(
    [switch]$SkipQuint
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path

Write-Host "=== 1. Harness Lint / Format / Spec Parity ==="
python "$root\tools\harness\check.py"

if (-not $SkipQuint) {
    Write-Host "=== 2. Quint Specification Tests & Invariants ==="
    npx -y @informalsystems/quint test "$root\spec\clawputer_test.qnt"
    npx -y @informalsystems/quint run "$root\spec\clawputer.qnt" --invariant=safety --max-steps=40 --max-samples=2000 --verbosity=1
}

Write-Host "=== 3. Host C11 Unit Tests (zig cc + UBSan) ==="
$zig = Get-Command zig -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $zig) {
    $zig = "$env:LOCALAPPDATA\Microsoft\WinGet\Links\zig.exe"
}
$outDir = "$root\build_host"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$exe = "$outDir\cp_core_test.exe"

& $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic `
    -fsanitize=undefined -fno-sanitize-trap=undefined `
    -I"$root\components\cp_core\include" `
    "$root\components\cp_core\cp_core.c" `
    "$root\test\host\cp_core_test.c" `
    -o $exe

& $exe
exit $LASTEXITCODE
