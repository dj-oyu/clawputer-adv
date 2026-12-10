$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path

$cf = Get-Command clang-format -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $cf) {
    $cf = Get-ChildItem "C:\Espressif\tools\esp-clang\*\esp-clang\bin\clang-format.exe" -ErrorAction SilentlyContinue |
          Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $cf) {
    Write-Error "clang-format not found."
}

$files = Get-ChildItem -Path "$root\components", "$root\main", "$root\test" -Recurse -Include *.c,*.h -ErrorAction SilentlyContinue |
         Where-Object { $_.FullName -notmatch '\\(upstream|mu|mu_ttf|ime_core|skk_core|minimp3|opus)\\' } |
         Select-Object -ExpandProperty FullName
if ($files.Count -eq 0) {
    Write-Host "[fmt] No C/H files found."
    exit 0
}
& $cf -i @files
Write-Host "[fmt] Formatted $($files.Count) file(s) using $cf"
