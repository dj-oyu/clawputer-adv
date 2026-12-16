param(
    [switch]$SkipQuint,
    [switch]$ArenaExperiment,
    [string]$PoolIdfPath
)
if ($PoolIdfPath) { $ArenaExperiment = $true }
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path

Write-Host "=== 1. Harness Lint / Format / Spec Parity ==="
python "$root\tools\harness\check.py"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $SkipQuint) {
    Write-Host "=== 2. Quint Specification Tests & Invariants ==="
    npx -y @informalsystems/quint test "$root\spec\clawputer_test.qnt"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    npx -y @informalsystems/quint run "$root\spec\clawputer.qnt" --invariant=safety --max-steps=40 --max-samples=2000 --verbosity=1
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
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

# Keep incoming PC script/result storage isolated from the regular notebook.
$remoteNoteExe = "$outDir/cp_remote_note_test.exe"
& $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=undefined -fno-sanitize-trap=undefined `
    -I"$root/components/cp_note/include" `
    "$root/components/cp_note/cp_remote_note.c" "$root/test/host/cp_remote_note_test.c" -o $remoteNoteExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $remoteNoteExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 3b. Cache the upstream objects against the source, headers and compiler.
$qjsDir = "$root\components\quickjs-ng\upstream"
$qjsCcFlags = @("-std=c11", "-O1", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD", "-DWIN32_LEAN_AND_MEAN", "-I$qjsDir")
$zigVersion = & $zig version
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$headerHashes = Get-ChildItem -LiteralPath $qjsDir -Filter "*.h" -File | Sort-Object Name | ForEach-Object {
    "$($_.Name) $((Get-FileHash -LiteralPath $_.FullName).Hash)"
}
$cacheInputs = (@($zig, $zigVersion, [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture) +
    $qjsCcFlags + $headerHashes) -join "`n"
foreach ($f in @("dtoa", "libregexp", "libunicode", "quickjs")) {
    $obj = "$outDir\qjs\$f.o"
    $stamp = "$obj.inputs"
    $source = "$qjsDir\$f.c"
    if ($f -eq "quickjs") {
        $source = "$outDir\qjs\quickjs_host.c"
        python "$root\components\quickjs-ng\arena_experiment.py" $source --host
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    $sourceHash = (Get-FileHash -LiteralPath $source).Hash
    $inputs = "$cacheInputs`n$sourceHash"
    if ((Test-Path -LiteralPath $obj) -and (Test-Path -LiteralPath $stamp) -and
        [IO.File]::ReadAllText($stamp) -ceq $inputs) {
        continue
    }
    $stagedObj = "$obj.$PID.tmp"
    try {
        & $zig cc @qjsCcFlags -c $source -o $stagedObj
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        [IO.File]::Move($stagedObj, $obj, $true)
        [IO.File]::WriteAllText($stamp, $inputs)
    } finally {
        if (Test-Path -LiteralPath $stagedObj) { Remove-Item -LiteralPath $stagedObj }
    }
}
$qjsObjs = @(
    "$outDir\qjs\dtoa.o",
    "$outDir\qjs\libregexp.o",
    "$outDir\qjs\libunicode.o",
    "$outDir\qjs\quickjs.o"
)

# 3c. cp_qjs oneshot sandbox tests
$qjsFlags = @()
if ($ArenaExperiment) {
    $source = "$outDir\qjs\quickjs_experiment.c"
    python "$root\components\quickjs-ng\arena_experiment.py" $source
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $qjsFlags = @("-DCP_QJS_ARENA_EXPERIMENT=1")
    $qjsObjs[-1] = "$outDir\qjs\quickjs_experiment.o"
    & $zig cc @qjsCcFlags -c $source -o $qjsObjs[-1]
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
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
    @qjsFlags @qjsObjs `
    -o $qjsExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $qjsExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($PoolIdfPath) {
    # Test callback ownership and allocation failures against ESP-IDF's TLSF implementation.
    $heap = Join-Path $PoolIdfPath "components\heap"
    $poolExe = "$outDir\cp_qjs_pool_test.exe"
    & $zig cc -std=c11 -O1 -I"$heap\tlsf\include" -c "$heap\tlsf\tlsf.c" -o "$outDir\tlsf.o"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & $zig cc -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic `
        -fsanitize=undefined -fno-sanitize-trap=undefined `
        -I"$root\components\cp_core\include" -I"$root\components\cp_qjs\include" `
        -I"$qjsDir" -I"$heap\include" -I"$heap\tlsf\include" `
        "$root\components\cp_core\cp_core.c" "$root\components\cp_qjs\cp_qjs_hw.c" `
        "$root\test\host\cp_qjs_pool_test.c" "$outDir\tlsf.o" @qjsFlags @qjsObjs -o $poolExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & $poolExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    # Run the 32-bit VM with a simulated 32 KiB concurrent reservation on Win64.
    if ($env:OS -eq "Windows_NT" -and [Environment]::Is64BitProcess) {
        $pool32Exe = "$outDir\cp_qjs_pool_test32.exe"
        & $zig cc -target x86-windows-gnu -std=c11 -O1 -D_GNU_SOURCE -DQUICKJS_NG_BUILD `
            -DWIN32_LEAN_AND_MEAN -I"$root\components\cp_core\include" `
            -I"$root\components\cp_qjs\include" -I"$qjsDir" -I"$heap\tlsf\include" `
            "$root\components\cp_core\cp_core.c" "$root\components\cp_qjs\cp_qjs_hw.c" `
            "$root\test\host\cp_qjs_pool_test.c" "$heap\tlsf\tlsf.c" @qjsFlags `
            "$qjsDir\dtoa.c" "$qjsDir\libregexp.c" "$qjsDir\libunicode.c" $source -o $pool32Exe
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $pool32Exe
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}

# 3d. cp_note notebook session tests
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
    @qjsFlags @qjsObjs `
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
