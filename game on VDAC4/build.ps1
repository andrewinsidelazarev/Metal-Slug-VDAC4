param([switch]$Profile, [switch]$Verify, [switch]$Measure,[switch]$Target)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
$pythonExe = 'C:\Users\andre\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe'
$cmakeBin = 'E:\zx\esp\.espressif\tools\cmake\4.0.3\bin'
& ./tools/build_host.ps1 -Profile:$Profile
if ($LASTEXITCODE) { throw 'Host build failed' }
& "$cmakeBin/ctest.exe" --test-dir build/native -C Release --output-on-failure
if ($LASTEXITCODE) { throw 'Platform tests failed' }
& $pythonExe -m unittest discover -s tests -p 'test_*.py'
if ($LASTEXITCODE) { throw 'ROM conversion tests failed' }
& $pythonExe tools/pack_assets.py
if ($LASTEXITCODE) { throw 'Streaming DAT preparation failed' }
if(!(Test-Path -LiteralPath build/video-tools/imageio_ffmpeg)) {
    & $pythonExe -m pip install --target build/video-tools imageio-ffmpeg==0.6.0
    if($LASTEXITCODE) {throw 'Offline ffmpeg tool preparation failed'}
}
& $pythonExe tools/build_audio_bank.py
if ($LASTEXITCODE) {throw 'Offline ROM sound recording failed'}
& $pythonExe tools/check_audio_bank.py
if ($LASTEXITCODE) {throw 'FLAC/PCM readback verification failed'}
& $pythonExe tests/audio_mix_check.py
if ($LASTEXITCODE) {throw 'Music/effect mix and group controls failed'}
& $pythonExe tools/check_audio_shadow.py
if ($LASTEXITCODE) {throw 'ROM sound protocol verification failed'}
& $pythonExe tools/ensure_hq.py
if ($LASTEXITCODE) { throw 'Offline HQ conversion failed' }
& $pythonExe tools/pack_assets.py
if ($LASTEXITCODE) { throw 'HQ DAT preparation failed' }
& $pythonExe tools/verify_dat.py
if ($LASTEXITCODE) { throw 'Streaming DAT verification failed' }
& $pythonExe tools/check_hq_cells.py
if ($LASTEXITCODE) { throw 'HQ recipe/font verification failed' }
& $pythonExe tools/preview_hq.py
if ($LASTEXITCODE) { throw 'HQ reference scaling failed' }
& $pythonExe tools/check_hq_grid.py
if ($LASTEXITCODE) { throw 'HQ font grid verification failed' }
& $pythonExe tools/build_platform.py
if ($LASTEXITCODE) { throw 'Xtensa platform build failed' }
if ($Verify) {
    & $pythonExe tools/verify_host.py
    if ($LASTEXITCODE) { throw '68000 verification failed; profile and rebuild if entries are missing' }
}
if ($Measure) {
    & $pythonExe tools/measure_xtensa.py
    if ($LASTEXITCODE) { throw 'Xtensa code build failed' }
}
if($Target) {
    $env:MS_GPU_DUMP='build/gpu-hq'
    $env:MS_GPU_REPEAT_CHECK='1'
    & build/native/Release/mslug_hq_host.exe --headless --rom-path build/roms --frames 12000 --input third_party/metalslug/tests/play_long.txt *> build/hq-host.log
    if($LASTEXITCODE) {throw 'Streaming HQ game checks failed'}
    Remove-Item Env:/MS_GPU_DUMP,Env:/MS_GPU_REPEAT_CHECK
    & $pythonExe tools/render_hq_frames.py
    if($LASTEXITCODE) {throw 'HQ display list rendering failed'}
    & ./tools/build_prepare.ps1
    if($LASTEXITCODE) {throw 'Preparation module failed'}
    & ./tools/build_esp.ps1
    if($LASTEXITCODE) {throw 'VDAC4 target build failed'}
    & $pythonExe tools/check_launcher.py
    if($LASTEXITCODE) {throw 'Z80 loader verification failed'}
    & $pythonExe tools/check_loader.py
    if($LASTEXITCODE) {throw 'FT812 loader visuals failed'}
    & $pythonExe tools/verify_integration.py
    if($LASTEXITCODE) {throw 'Target-source integration verification failed'}
    & ./tools/test_xtensa.ps1
    if($LASTEXITCODE) {throw 'Actual Xtensa application verification failed'}
    & $pythonExe tools/package_game.py
    if($LASTEXITCODE) {throw 'Game packaging failed'}
}
Write-Host 'Built verification tools and streaming assets. Use -Target to build/package the VDAC4 SPG and five ELFs.'
