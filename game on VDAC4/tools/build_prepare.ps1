$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
. E:\zx\esp\idf-env.ps1
$pythonExe = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe'
& $pythonExe "$env:IDF_PATH/tools/idf.py" -C "$projectRoot/target/prepare" -B "$projectRoot/build/prepare" -D IDF_TARGET=esp32s3 msmem.app.elf
if ($LASTEXITCODE) { throw 'Memory preparation ELF failed' }
Copy-Item -LiteralPath "$projectRoot/build/prepare/msmem.app.elf" -Destination "$projectRoot/build/launcher/msmem.elf"
