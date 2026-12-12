param(
    [Parameter(Mandatory)][string]$Port,
    [ValidateSet('DISPLAY_STATE', 'STATE')][string]$Command = 'DISPLAY_STATE',
    [ValidateRange(1, 60)][int]$TimeoutSeconds = 5
)

$ErrorActionPreference = 'Stop'
$serial = [System.IO.Ports.SerialPort]::new($Port, 115200, 'None', 8, 'One')
$serial.DtrEnable = $false
$serial.RtsEnable = $false
$serial.WriteTimeout = 1500
$serial.ReadTimeout = 250
$serial.NewLine = "`n"
$tag = if ($Command -eq 'STATE') { 'state' } else { $Command }

try {
    $serial.Open()
    $serial.WriteLine('')
    $serial.WriteLine($Command)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $TimeoutSeconds) {
        try { $line = $serial.ReadLine() }
        catch [TimeoutException] { continue }
        if (!$line.StartsWith('CPJSON:', [StringComparison]::Ordinal)) {
            continue
        }
        try { $record = $line.Substring(7) | ConvertFrom-Json }
        catch { continue }
        if ($record.tag -eq $tag) {
            $record | ConvertTo-Json -Compress
            return
        }
    }
    throw "No $tag reply from $Port within $TimeoutSeconds seconds."
} finally {
    $serial.Dispose()
}
