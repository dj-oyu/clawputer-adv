param(
    [ValidateRange(0, 65535)]
    [int]$Port = 8765,
    [switch]$BuildOnly,
    [switch]$RunOnly,
    [switch]$EvalServer,
    [string]$IdfProfile = "C:\Espressif\tools\Microsoft.v6.2.PowerShell_profile.ps1",
    [string]$QemuPath
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$build = Join-Path $root "build_qemu"
$flashBin = Join-Path $build "qemu_flash.bin"

if ($RunOnly -and $BuildOnly) {
    throw "Choose either -RunOnly or -BuildOnly."
}
if ($EvalServer -and -not $PSBoundParameters.ContainsKey("Port")) {
    $Port = 18766
}

if (-not $RunOnly) {
    if ($IdfProfile) {
        if (-not (Test-Path -LiteralPath $IdfProfile -PathType Leaf)) {
            throw "ESP-IDF profile not found at '$IdfProfile'. Set -IdfProfile or pass an empty path for an active IDF environment."
        }
        . $IdfProfile *> $null
    }
    Write-Host "=== 1. Build clawputer-adv for ESP32-S3 (8MB, NO PSRAM) ==="
    idf.py -C $root -B $build -D SDKCONFIG="$build\sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.qemu" build
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Write-Host "=== 2. Pack 8MB QEMU Flash Image ==="
    $stagedBin = "$flashBin.$PID.tmp"
    Push-Location $build
    try {
        python -m esptool --chip esp32s3 merge-bin --pad-to-size 8MB -o $stagedBin "@flash_args"
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        [IO.File]::Move($stagedBin, $flashBin, $true)
    } finally {
        Pop-Location
        if (Test-Path -LiteralPath $stagedBin) { Remove-Item -LiteralPath $stagedBin }
    }
}

if ($BuildOnly) {
    Write-Host "[ok] Built $flashBin"
    exit 0
}
if (-not (Test-Path -LiteralPath $flashBin -PathType Leaf)) {
    throw "QEMU image not found at '$flashBin'. Run this script with -BuildOnly first."
}

if (-not $QemuPath) {
    $QemuPath = (Get-Command qemu-system-xtensa -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
}
if (-not $QemuPath) {
    $QemuPath = Get-ChildItem C:\Espressif\tools -Recurse -Filter qemu-system-xtensa.exe -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $QemuPath -or -not (Test-Path -LiteralPath $QemuPath -PathType Leaf)) {
    throw "qemu-system-xtensa was not found. Set -QemuPath to the ESP32-S3 emulator executable."
}

if ($EvalServer) {
    Write-Host "=== Start QEMU + HTTP Eval Server ==="
    node "$PSScriptRoot\eval_server.mjs" $QemuPath $flashBin (Join-Path $build "eval-logs") $Port
} else {
    Write-Host "=== Start QEMU + WebSocket Bridge ==="
    node "$PSScriptRoot\bridge.mjs" $QemuPath $flashBin $Port
}
exit $LASTEXITCODE
