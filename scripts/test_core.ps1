param([switch]$Mqtt)
$ErrorActionPreference='Stop'
Set-Location (Join-Path $PSScriptRoot '..')
$idf = @('.pio/idf556',$env:IDF_PATH,"$HOME/.platformio/packages/framework-espidf") | Where-Object {$_ -and (Test-Path "$_/components/json/cJSON/cJSON.c")} | Select-Object -First 1
if (!$idf) {throw 'Use ESP-IDF 5.5 with the cJSON submodule installed'}
$dir = "$idf/components/json/cJSON"
New-Item -ItemType Directory -Force .pio | Out-Null
python -m ziglang cc -std=c17 -Wall -Wextra -Isrc "-I$dir" src/thermal.c src/calibration.c src/render.c "$dir/cJSON.c" test/core.c -o .pio/core.exe
if ($LASTEXITCODE) {throw 'Host build failed'}
& ./.pio/core.exe
if ($LASTEXITCODE) {throw 'Host checks failed'}
if ($Mqtt) {
    python -m ziglang cc -std=c17 -Wall -Wextra -Isrc "-I$dir" src/thermal.c src/calibration.c "$dir/cJSON.c" test/sim.c -o .pio/sim.exe
    if ($LASTEXITCODE) {throw 'Simulation build failed'}
    if (Test-Path .pio/broker) { $env:PYTHONPATH="$PWD/.pio/broker;$env:PYTHONPATH" }
    python -B test/mqtt_loopback.py
    if ($LASTEXITCODE) {throw 'MQTT loopback failed'}
}
