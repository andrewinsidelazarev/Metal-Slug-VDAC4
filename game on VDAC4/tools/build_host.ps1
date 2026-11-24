param([switch]$Profile)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$pythonExe = 'C:\Users\andre\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe'
$cmakeExe = 'E:\zx\esp\.espressif\tools\cmake\4.0.3\bin\cmake.exe'
Set-Location -LiteralPath $projectRoot
& "$PSScriptRoot/fetch_sources.ps1"
& $pythonExe tools/prepare_roms.py
if ($LASTEXITCODE) { throw 'ROM validation failed' }
& $pythonExe tools/compact_codegen.py
if ($LASTEXITCODE) { throw 'Codegen preparation failed' }
$prepared=Test-Path -LiteralPath "$projectRoot/build/native/generated/recomp_00.c"
if ($prepared) {
    & $pythonExe tools/generate_target_lookup.py
    if ($LASTEXITCODE) { throw 'Target dispatcher generation failed' }
    foreach($script in 'target_runtime.py','target_audio.py','target_video.py','native_modules.py','build_loader_art.py','build_id.py') {
        & $pythonExe "tools/$script"
        if($LASTEXITCODE) {throw "Host preparation failed: $script"}
    }
}
& $pythonExe tools/fetch_opus.py
if ($LASTEXITCODE) { throw 'Audio dependencies failed' }
& $cmakeExe -S host -B build/native -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE) { throw 'Host configure failed' }
& $cmakeExe --build build/native --config Release --parallel 4
if ($LASTEXITCODE) { throw 'Host build failed' }
if ($Profile) {
    & $pythonExe tools/profile_entries.py
    if ($LASTEXITCODE) { throw 'Union of attract/gameplay profiles failed' }
    & $cmakeExe --build build/native --config Release --parallel 4
    if ($LASTEXITCODE) { throw 'Profiled rebuild failed' }
}
if ($Profile -or -not $prepared) {
    foreach($script in 'generate_target_lookup.py','target_runtime.py','target_audio.py','target_video.py','native_modules.py','build_loader_art.py','build_id.py') {
        & $pythonExe "tools/$script"
        if($LASTEXITCODE) {throw "Host preparation failed: $script"}
    }
    & $cmakeExe -S host -B build/native
    if($LASTEXITCODE) {throw 'Module configure failed'}
    & $cmakeExe --build build/native --config Release --parallel 4
    if($LASTEXITCODE) {throw 'Module host build failed'}
}
