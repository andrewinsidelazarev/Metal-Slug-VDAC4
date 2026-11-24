# Быстрая сборка только приложения (MSLUG.ELF и _MSLUG.SPG): модули кода MSCODE0-4 не пересобираются.
# Годится, когда менялись только target/esp/main, src, include. Полная сборка — tools/build_esp.ps1.
$ErrorActionPreference='Stop'
$projectRoot=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $projectRoot
$hostPython='C:\Users\andre\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe'
& $hostPython "$PSScriptRoot/build_id.py"
if($LASTEXITCODE) {throw 'Preparation failed: build_id.py'}
$env:PATH='C:/Users/andre/AppData/Local/Programs/Git/mingw64/bin;'+$env:PATH
. E:\zx\esp\idf-env.ps1
$pythonExe=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe'
& $pythonExe "$env:IDF_PATH/tools/idf.py" -C "$projectRoot/target/esp" -B "$projectRoot/build/esp" -D IDF_TARGET=esp32s3 mslug.app.elf
if($LASTEXITCODE) {throw 'Game ELF failed'}
& $hostPython 'E:/zx/R-Type VDAC4/Source/Tools/vdac4_check_symbols.py' "$projectRoot/build/esp/mslug.app.elf"
if($LASTEXITCODE) {throw 'VDAC4 ELF ABI/symbol/section check failed'}
& $hostPython "$PSScriptRoot/check_target_alignment.py"
if($LASTEXITCODE) {throw 'Firmware-packed ELF section alignment failed'}
& $hostPython "$PSScriptRoot/build_launcher.py"
if($LASTEXITCODE) {throw 'SPG build failed'}
