# Run in a PowerShell 7 terminal with the ESP-IDF 5.5 environment active.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
$project = Get-Content -Raw (Join-Path $build 'project_description.json') | ConvertFrom-Json
if ($project.project_name -ne 'thermal' -or $project.target -ne 'esp32s3') {
    throw 'Expected ESP-IDF thermal build for ESP32-S3'
}
$prefix = "Thermal_v$($project.project_version)"
$factory = Join-Path $dist "$($prefix)_factory.bin"
$ota = Join-Path $dist "$($prefix)_ota.bin"
New-Item -ItemType Directory -Force $dist | Out-Null
Push-Location $build
try {
    $argsList = ((Get-Content -Raw 'flash_args').Trim() -split '\s+')
    python -m esptool --chip esp32s3 merge_bin -o $factory @argsList
    if ($LASTEXITCODE) { throw 'Image merge failed' }
    Copy-Item -LiteralPath $project.app_bin -Destination $ota
    $image = [IO.File]::ReadAllBytes($factory)
    $app = [IO.File]::ReadAllBytes($ota)
    if ($app.Length -gt 0x600000 -or $app[0] -ne 0xe9 -or $image[0] -ne 0xe9 -or
        $image.Length -lt (0x20000 + $app.Length)) {throw 'Unexpected firmware layout'}
    $embedded = [byte[]]::new($app.Length)
    [Array]::Copy($image,0x20000,$embedded,0,$app.Length)
    if (![Linq.Enumerable]::SequenceEqual[byte]($embedded,$app)) {throw 'Application slot mismatch'}
    $files = foreach ($file in @($factory,$ota)) {
        [ordered]@{
            filename = Split-Path $file -Leaf
            size = (Get-Item -LiteralPath $file).Length
            sha256 = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
            md5 = (Get-FileHash -LiteralPath $file -Algorithm MD5).Hash.ToLowerInvariant()
        }
    }
    $files | ConvertTo-Json | Set-Content (Join-Path $dist 'manifest.json') -Encoding utf8
    $files | ForEach-Object { [PSCustomObject]$_ } | Format-Table filename,size,md5
} finally {
    Pop-Location
}
