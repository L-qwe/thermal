# Example: ./scripts/Get-ThermalPoint.ps1 -X 15 -Y 10 -BaseUrl http://192.168.4.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateRange(0, 31)][int]$X,
    [Parameter(Mandatory)][ValidateRange(0, 23)][int]$Y,
    [string]$BaseUrl = 'http://192.168.4.1',
    [ValidateRange(0, 2147483647)][int]$MaxAgeMs = 250
)

$ErrorActionPreference = 'Stop'
$url = $BaseUrl.TrimEnd('/') + '/api/frame'
$response = Invoke-WebRequest -Uri $url -TimeoutSec 5
$state = [string]($response.Headers['X-Sensor-State'] -join '')
if ($state -ne 'ready') { throw "探头未就绪，状态为 '$state'。" }
if ($response.StatusCode -ne 200 -or $response.RawContentLength -ne 1632) {
    throw '未收到完整的 1632 字节热帧。'
}
$age = [int]::Parse(($response.Headers['X-Frame-Age-Ms'] -join ''))
if ($age -lt 0 -or $age -gt $MaxAgeMs) { throw "热帧已失效，帧龄为 $age ms。" }

[byte[]]$data = $response.Content
$index = $Y * 32 + $X
$mask = 1 -shl ($index % 8)
if (($data[1536 + ($index -shr 3)] -band $mask) -eq 0) {
    throw "坐标 ($X, $Y) 是无效测温点。"
}

# Signed little-endian Q50, independent of host byte order.
$offset = 2 * $index
$raw = [int]$data[$offset] + 256 * $data[$offset + 1]
if ($raw -ge 32768) { $raw -= 65536 }
[pscustomobject]@{
    x = $X
    y = $Y
    temperature_c = $raw / 50.0
    frame_seq = [uint32]::Parse(($response.Headers['X-Frame-Seq'] -join ''))
    frame_age_ms = $age
}
