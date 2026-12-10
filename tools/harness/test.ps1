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
New-Item -ItemType Directory -Force -Path "$outDir\qjs" | Out-Null

# 3a. cp_core pure-C11 unit tests
$coreExe = "$outDir\cp_core_test.exe"
& $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic `
    -fsanitize=undefined -fno-sanitize-trap=undefined `
    -I"$root\components\cp_core\include" `
    "$root\components\cp_core\cp_core.c" `
    "$root\test\host\cp_core_test.c" `
    -o $coreExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $coreExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 3b. Compile upstream QuickJS-ng v0.18.0 object cache (unmodified)
$qjsDir = "$root\components\quickjs-ng\upstream"
foreach ($f in @("dtoa", "libregexp", "libunicode", "quickjs")) {
    $obj = "$outDir\qjs\$f.o"
    if (-not (Test-Path $obj)) {
        & $zig cc -std=c11 -O1 -D_GNU_SOURCE -DQUICKJS_NG_BUILD -DWIN32_LEAN_AND_MEAN `
            -I"$qjsDir" -c "$qjsDir\$f.c" -o $obj
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}
$qjsObjs = @(
    "$outDir\qjs\dtoa.o",
    "$outDir\qjs\libregexp.o",
    "$outDir\qjs\libunicode.o",
    "$outDir\qjs\quickjs.o"
)

# 3c. cp_qjs oneshot sandbox tests
$qjsExe = "$outDir\cp_qjs_test.exe"
& $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic `
    -fsanitize=undefined -fno-sanitize-trap=undefined `
    -I"$root\components\cp_core\include" `
    -I"$root\components\cp_qjs\include" `
    -I"$qjsDir" `
    "$root\components\cp_core\cp_core.c" `
    "$root\components\cp_qjs\cp_qjs.c" `
    "$root\components\cp_qjs\cp_qjs_hw.c" `
    "$root\test\host\cp_qjs_test.c" `
    @qjsObjs `
    -o $qjsExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $qjsExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 3d. cp_note cell notebook + replay tests
$noteExe = "$outDir\cp_note_test.exe"
& $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic `
    -fsanitize=undefined -fno-sanitize-trap=undefined `
    -I"$root\components\cp_core\include" `
    -I"$root\components\cp_qjs\include" `
    -I"$root\components\cp_note\include" `
    -I"$qjsDir" `
    "$root\components\cp_core\cp_core.c" `
    "$root\components\cp_qjs\cp_qjs.c" `
    "$root\components\cp_qjs\cp_qjs_hw.c" `
    "$root\components\cp_note\cp_note.c" `
    "$root\test\host\cp_note_test.c" `
    @qjsObjs `
    -o $noteExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $noteExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 3e. cp_ime (ime_core + skk_core) tests
$imeExe = "$outDir\cp_ime_test.exe"
& $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic `
    -fsanitize=undefined -fno-sanitize-trap=undefined `
    -I"$root\components\ime_core\include" `
    -I"$root\components\skk_core\include" `
    "$root\components\ime_core\ime_core.c" `
    "$root\components\skk_core\skk_kana.c" `
    "$root\components\skk_core\skk_dict.c" `
    "$root\test\host\cp_ime_test.c" `
    -o $imeExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $imeExe
exit $LASTEXITCODE
