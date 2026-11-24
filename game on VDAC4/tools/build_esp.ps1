$ErrorActionPreference='Stop'
$projectRoot=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $projectRoot
$hostPython='C:\Users\andre\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe'
foreach($script in 'fetch_opus.py','generate_target_lookup.py','target_runtime.py','target_video.py','build_loader_art.py','prom_hot_pages.py','build_id.py') {
    & $hostPython "$PSScriptRoot/$script"
    if($LASTEXITCODE) {throw "Preparation failed: $script"}
}
& $hostPython "$PSScriptRoot/lift_cpp.py"
if($LASTEXITCODE) {throw 'C++ generation failed'}
& $hostPython "$PSScriptRoot/build_cpp_modules.py"
if($LASTEXITCODE) {throw 'Native modules failed'}
$env:PATH='C:/Users/andre/AppData/Local/Programs/Git/mingw64/bin;'+$env:PATH
. E:\zx\esp\idf-env.ps1
$pythonExe=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe'
& $pythonExe "$env:IDF_PATH/tools/idf.py" -C "$projectRoot/target/esp" -B "$projectRoot/build/esp" -D IDF_TARGET=esp32s3 mslug.app.elf
if($LASTEXITCODE) {throw 'Game ELF failed'}
& $hostPython 'E:/zx/R-Type VDAC4/Source/Tools/vdac4_check_symbols.py' "$projectRoot/build/esp/mslug.app.elf"
if($LASTEXITCODE) {throw 'VDAC4 ELF ABI/symbol/section check failed'}
& $hostPython "$PSScriptRoot/check_target_alignment.py"
if($LASTEXITCODE) {throw 'Firmware-packed ELF section alignment failed'}
& $hostPython "$PSScriptRoot/check_target_audio.py"
if($LASTEXITCODE) {throw 'Target must use offline FLAC/PCM without YM synthesis'}
& $hostPython "$PSScriptRoot/build_launcher.py"
if($LASTEXITCODE) {throw 'SPG build failed'}
