# PowerShell 7. Prefer the project-local 5.5.6 installation when present.
$ErrorActionPreference = 'Stop'
Set-Location (Join-Path $PSScriptRoot '..')
if (Test-Path '.pio/idf556/tools/idf.py') {
    $env:IDF_PATH = "$PWD\.pio\idf556"
    $env:IDF_TOOLS_PATH = "$PWD\.pio\tools"
    $env:IDF_PYTHON_ENV_PATH = "$PWD\.pio\py55"
    $env:ESP_ROM_ELF_DIR = "$env:IDF_TOOLS_PATH\tools\esp-rom-elfs\20260528"
    $env:PATH = @(
        "$env:IDF_PYTHON_ENV_PATH\Scripts"
        "$env:IDF_TOOLS_PATH\tools\cmake\3.30.2\bin"
        "$env:IDF_TOOLS_PATH\tools\xtensa-esp-elf\esp-14.2.0_20260121\xtensa-esp-elf\bin"
        'C:\Espressif\tools\ninja\1.12.1'
        $env:PATH
    ) -join ';'
}
if (!$env:IDF_PATH -or !(Test-Path "$env:IDF_PATH/tools/idf.py")) {
    throw 'Activate an ESP-IDF v5.5.6 PowerShell environment first'
}
$env:IDF_TARGET = 'esp32s3'
if (!$args.Count) { $args = @('build') }
python "$env:IDF_PATH/tools/idf.py" @args
if ($LASTEXITCODE) { throw "idf.py failed ($LASTEXITCODE)" }
if ($args -contains 'build') {
    & "$PSScriptRoot/package_firmware.ps1"
}
