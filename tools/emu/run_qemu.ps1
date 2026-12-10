param(
    [int]$Port = 8765,
    [switch]$BuildOnly
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$build = "$root\build_qemu"

# Load ESP-IDF v6.2
. C:\Espressif\tools\Microsoft.v6.2.PowerShell_profile.ps1 *> $null

Write-Host "=== 1. Build clawputer-adv for ESP32-S3 (8MB, NO PSRAM) ==="
idf.py -C $root -B $build -D SDKCONFIG="$build\sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.qemu" build
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "=== 2. Pack 8MB QEMU Flash Image ==="
Push-Location $build
python -m esptool --chip esp32s3 merge-bin --pad-to-size 8MB -o qemu_flash.bin "@flash_args"
$esptoolRc = $LASTEXITCODE
Pop-Location
if ($esptoolRc -ne 0) { exit $esptoolRc }

if ($BuildOnly) {
    Write-Host "[ok] Built $build\qemu_flash.bin"
    exit 0
}

$qemu = Get-ChildItem C:\Espressif\tools -Recurse -Filter qemu-system-xtensa.exe -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
if (-not $qemu) {
    Write-Error "qemu-system-xtensa.exe not found under C:\Espressif\tools"
}

Write-Host "=== 3. Start QEMU + WebSocket Bridge (http://127.0.0.1:$Port/) ==="
node "$root\tools\emu\bridge.mjs" $qemu "$build\qemu_flash.bin" $Port
