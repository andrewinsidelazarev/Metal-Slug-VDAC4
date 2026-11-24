$ErrorActionPreference='Stop'
$projectRoot=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $projectRoot
$env:PATH='C:/Users/andre/AppData/Local/Programs/Git/mingw64/bin;'+$env:PATH
. E:/zx/esp/idf-env.ps1
$pythonExe=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe'
& $pythonExe "$env:IDF_PATH/tools/idf.py" -C tests/qemu -B build/qemu -D IDF_TARGET=esp32s3 build
if($LASTEXITCODE) {throw 'QEMU fixture build failed'}
if(Test-Path -LiteralPath "$projectRoot/build/regression/code3-555f290e/mslug.app.elf") {
    & 'C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe' "$PSScriptRoot/verify_xtensa.py" --fragmentation-regression
    if($LASTEXITCODE) {throw 'Previous CODE3 allocation failure was not reproduced'}
}
& 'C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe' "$PSScriptRoot/verify_xtensa.py" --stack-regression
if($LASTEXITCODE) {throw 'Previous logic stack failure was not reproduced'}
& 'C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe' "$PSScriptRoot/verify_xtensa.py" --spi-blocked
if($LASTEXITCODE) {throw 'Ignored Evo SPI was not rejected'}
& 'C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe' "$PSScriptRoot/verify_xtensa.py"
if($LASTEXITCODE) {throw 'Actual Xtensa application/modules failed in ESP32-S3 QEMU'}
