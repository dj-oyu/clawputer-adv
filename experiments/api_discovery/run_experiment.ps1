param(
    [string[]]$Tasks = @("T1", "T2", "T3", "T4", "T5"),
    [int]$EvalPort = 18766,
    [string]$Model = "auto"
)
$ErrorActionPreference = "Stop"
$OutputEncoding = [System.Text.UTF8Encoding]::new()

$expDir = $PSScriptRoot
$root = (Resolve-Path "$expDir\..\..").Path
$logsDir = Join-Path $expDir "logs"
$runsDir = Join-Path $expDir "runs"
$promptsDir = Join-Path $expDir "prompts"
$flashBin = Join-Path $root "build_qemu\qemu_flash.bin"

if (-not (Test-Path $flashBin)) {
    throw "Missing $flashBin. Run tools/emu/run_qemu.ps1 -BuildOnly first."
}

# Check Sync-Strata (:8080)
try {
    $m = Invoke-RestMethod -Uri "http://127.0.0.1:8080/v1/models" -TimeoutSec 3 -ErrorAction Stop
    Write-Host "[exp] Sync-Strata ready: $($m.data[0].id)" -ForegroundColor Green
} catch {
    throw "Sync-Strata is not responding on http://127.0.0.1:8080/v1/models. Start Sync-Strata (e.g. 'sync up') first."
}

$qemuExe = Get-ChildItem C:\Espressif\tools -Recurse -Filter qemu-system-xtensa.exe -ErrorAction SilentlyContinue |
           Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
if (-not $qemuExe) { throw "qemu-system-xtensa.exe not found under C:\Espressif\tools" }

$wslIp = (Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
          Where-Object { $_.InterfaceAlias -like "*WSL*" } |
          Select-Object -First 1 -ExpandProperty IPAddress)
if (-not $wslIp) { $wslIp = "127.0.0.1" }

New-Item -ItemType Directory -Force -Path $logsDir, $runsDir | Out-Null

$piDir = "D:\apps\pi-sandbox"
$proxyPort = 18082
$egressPort = 18890
$token = [Convert]::ToBase64String((1..24 | ForEach-Object { Get-Random -Maximum 256 }))

$modelId = if ($Model -eq "auto") { $m.data[0].id } else { $Model }
$expModels = Join-Path $expDir ".exp-models.json"
(Get-Content (Join-Path $piDir "models.json") -Raw).Replace("__WSL_HOST_IP__:18080", "${wslIp}:${proxyPort}").Replace("__STRATA_MODEL_ID__", $modelId) |
    Set-Content -Path $expModels -Encoding UTF8

Write-Host "[exp] Starting isolated pi-proxy on :$proxyPort / egress :$egressPort ..." -ForegroundColor Cyan
$env:PI_API_PROXY_PORT = "$proxyPort"
$env:PI_EGRESS_PROXY_PORT = "$egressPort"
$env:PI_PROXY_TOKEN = $token
$env:PI_LOG_DIR = Join-Path $piDir "logs"
$env:PI_WORKSPACE = $runsDir
$env:PI_ALLOWLIST = Join-Path $piDir "allowlist.json"
$proxyProc = Start-Process -FilePath (Join-Path $piDir "pi-proxy.exe") -PassThru -NoNewWindow
Start-Sleep -Milliseconds 600

Write-Host "[exp] Starting blindfolded esp-emu eval server on http://${wslIp}:${EvalPort}/eval ..." -ForegroundColor Cyan
$srvProc = Start-Process -FilePath "node" `
    -ArgumentList "`"$root\tools\emu\eval_server.mjs`" `"$qemuExe`" `"$flashBin`" `"$logsDir`" $EvalPort" `
    -PassThru -NoNewWindow

try {
    # Wait for eval_server /health
    $healthy = $false
    for ($i = 0; $i -lt 40; $i++) {
        try {
            $h = Invoke-RestMethod -Uri "http://127.0.0.1:${EvalPort}/health" -TimeoutSec 1 -ErrorAction Stop
            if ($h.ok) { $healthy = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 250
    }
    if (-not $healthy) { throw "eval_server failed to start on port $EvalPort" }
    Write-Host "[exp] esp-emu eval server is healthy!" -ForegroundColor Green

    $taskList = ($Tasks -join ",") -split "," | ForEach-Object { $_.Trim() } | Where-Object { $_ }
    foreach ($task in $taskList) {
        $promptFile = Join-Path $promptsDir "$task.md"
        if (-not (Test-Path $promptFile)) { throw "Missing prompt file: $promptFile" }

        $ws = Join-Path $runsDir $task
        if (Test-Path $ws) { Remove-Item -Recurse -Force $ws }
        New-Item -ItemType Directory -Force -Path $ws | Out-Null

        # Clear previous log for this task
        $taskLog = Join-Path $logsDir "$task.jsonl"
        if (Test-Path $taskLog) { Remove-Item -Force $taskLog }

        # Blindfolded eval.mjs client (raw node:http, bypasses HTTP_PROXY)
        $evalClient = @"
#!/usr/bin/env node
import fs from 'node:fs';
import http from 'node:http';

const args = process.argv.slice(2);
let code = '';
if (args[0] === '--file' && args[1]) {
  code = fs.readFileSync(args[1], 'utf8');
} else {
  code = args.join(' ');
}
if (!code.trim()) {
  console.error('Usage: node eval.mjs "<js>" | node eval.mjs --file <script.js>');
  process.exit(1);
}
const payload = JSON.stringify({ code, run: '$task' });
const req = http.request({
  hostname: '$wslIp',
  port: $EvalPort,
  path: '/eval',
  method: 'POST',
  headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(payload) },
}, (res) => {
  let body = '';
  res.on('data', (c) => { body += c; });
  res.on('end', () => {
    console.log(body);
    try {
      const j = JSON.parse(body);
      process.exit(j.ok ? 0 : 1);
    } catch {
      process.exit(1);
    }
  });
});
req.on('error', (e) => { console.error(e.message); process.exit(1); });
req.write(payload);
req.end();
"@
        Set-Content -Path (Join-Path $ws "eval.mjs") -Value $evalClient -Encoding UTF8

        $promptText = Get-Content -Path $promptFile -Raw -Encoding UTF8
        $piConfig = Join-Path $piDir "pi-config"
        $sessionsDir = Join-Path $piDir "logs\sessions"
        $refsDir = Join-Path $piDir "refs"
        $proxyUrl = "http://${wslIp}:${egressPort}"

        Write-Host "`n=== Running pi-sandbox trial: $task ===" -ForegroundColor Yellow
        & wslc run --rm `
            --cap-drop=ALL `
            -u agent `
            -w /workspace `
            -e "STRATA_PROXY_TOKEN=$token" `
            -e "PI_PROXY_URL=http://${wslIp}:${proxyPort}" `
            -e "HTTP_PROXY=$proxyUrl" `
            -e "HTTPS_PROXY=$proxyUrl" `
            -e "http_proxy=$proxyUrl" `
            -e "https_proxy=$proxyUrl" `
            -e "NO_PROXY=localhost,127.0.0.1,$wslIp" `
            -e "no_proxy=localhost,127.0.0.1,$wslIp" `
            -v "${ws}:/workspace:rw" `
            -v "${refsDir}:/refs:ro" `
            -v "${sessionsDir}:/home/agent/.pi/agent/sessions:rw" `
            -v "${expModels}:/home/agent/.pi/agent/models.json:ro" `
            -v "$(Join-Path $piConfig 'APPEND_SYSTEM.md'):/home/agent/.pi/agent/APPEND_SYSTEM.md:ro" `
            -v "$(Join-Path $piConfig 'extensions'):/home/agent/.pi/agent/extensions:ro" `
            -v "$(Join-Path $piConfig 'skills'):/home/agent/.pi/agent/skills:ro" `
            -v "$(Join-Path $piConfig 'agents'):/home/agent/.pi/agent/agents:ro" `
            -v "$(Join-Path $piConfig 'prompts'):/home/agent/.pi/agent/prompts:ro" `
            pi-sandbox:latest `
            --provider sync-strata --model $modelId -p $promptText
    }
} finally {
    if ($srvProc -and -not $srvProc.HasExited) {
        Stop-Process -Id $srvProc.Id -Force -ErrorAction SilentlyContinue
    }
    if ($proxyProc -and -not $proxyProc.HasExited) {
        Stop-Process -Id $proxyProc.Id -Force -ErrorAction SilentlyContinue
    }
    Stop-Process -Name qemu-system-xtensa -Force -ErrorAction SilentlyContinue
}

Write-Host "`n=== Aggregating API Discovery Matrix ===" -ForegroundColor Cyan
node (Join-Path $expDir "analyze.mjs") $expDir
