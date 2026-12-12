param(
    [Parameter(Mandatory)][string]$Port,
    [Parameter(Mandatory)][string]$Output,
    [ValidateRange(1, 60)][int]$TimeoutSeconds = 20
)

$ErrorActionPreference = 'Stop'
$width = 240
$height = 135
$pixels = [byte[]]::new($width * $height * 2)
$serial = [System.IO.Ports.SerialPort]::new($Port, 115200, 'None', 8, 'One')
$serial.DtrEnable = $false
$serial.RtsEnable = $false
$serial.ReadTimeout = 250
$serial.WriteTimeout = 1500
$serial.NewLine = "`n"
$serial.ReadBufferSize = 65536
$begin = $null
$display = $null
$complete = $false
$nextRow = 0
try {
    $serial.Open()
    $serial.WriteLine('')
    $serial.WriteLine('DISPLAY_STATE')
    $serial.WriteLine('CAPTURE_MAIN')
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $TimeoutSeconds) {
        try { $line = $serial.ReadLine().TrimEnd("`r") }
        catch [TimeoutException] { continue }
        if ($line.StartsWith('CPJSON:')) {
            $record = $line.Substring(7) | ConvertFrom-Json
            switch ($record.tag) {
                'DISPLAY_STATE' { $display = $record }
                'CAPTURE_BEGIN' {
                    if ($begin -or $record.width -ne $width -or $record.height -ne $height) {
                        throw 'Unexpected capture dimensions or duplicate header.'
                    }
                    $begin = $record
                }
                'CAPTURE_END' {
                    if (!$record.ok) { throw "Capture failed ($($record.error))." }
                    if (!$begin -or $nextRow -ne $height) { throw 'Incomplete capture.' }
                    $complete = $true
                }
            }
            if ($complete) { break }
        } elseif ($begin -and $line -match '^CPCAP:(\d+),(\d+),(\d+),(\d+),([A-Za-z0-9+/=]+)$') {
            $rows = [int]$Matches[4]
            if ([int]$Matches[1] -ne 0 -or [int]$Matches[2] -ne $nextRow -or
                [int]$Matches[3] -ne $width -or $rows -le 0 -or $nextRow + $rows -gt $height) {
                throw 'Unexpected strip coordinates.'
            }
            $strip = [Convert]::FromBase64String($Matches[5])
            if ($strip.Length -ne $width * $rows * 2) { throw 'Invalid strip size.' }
            [Array]::Copy($strip, 0, $pixels, $nextRow * $width * 2, $strip.Length)
            $nextRow += $rows
        }
    }
} finally {
    $serial.Dispose()
}
if (!$complete -or !$display.elf_sha256) { throw "No complete build-identified capture from $Port." }

# BMP rows run top-down. Expand the firmware's little-endian RGB565 to BGR24.
$image = [byte[]]::new($width * $height * 3)
for ($i = 0; $i -lt $width * $height; $i++) {
    $sample = [int]$pixels[2 * $i] -bor ([int]$pixels[2 * $i + 1] -shl 8)
    $blue = $sample -band 31
    $green = ($sample -shr 5) -band 63
    $red = $sample -shr 11
    $image[3 * $i] = ($blue -shl 3) -bor ($blue -shr 2)
    $image[3 * $i + 1] = ($green -shl 2) -bor ($green -shr 4)
    $image[3 * $i + 2] = ($red -shl 3) -bor ($red -shr 2)
}
$path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$writer = [IO.BinaryWriter]::new([IO.File]::Open($path, [IO.FileMode]::CreateNew))
try {
    $writer.Write([uint16]0x4d42)
    $writer.Write([int](54 + $image.Length))
    $writer.Write([int]0)
    $writer.Write([int]54)
    $writer.Write([int]40)
    $writer.Write([int]$width)
    $writer.Write([int](-$height))
    $writer.Write([uint16]1)
    $writer.Write([uint16]24)
    $writer.Write([int]0)
    $writer.Write([int]$image.Length)
    for ($i = 0; $i -lt 4; $i++) { $writer.Write([int]0) }
    $writer.Write($image)
} finally { $writer.Dispose() }
@{ path = $path; screen = $begin.screen; elf_sha256 = $display.elf_sha256 } | ConvertTo-Json -Compress
