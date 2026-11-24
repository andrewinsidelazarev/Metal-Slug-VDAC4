$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$sources = Get-Content -LiteralPath (Join-Path $projectRoot 'sources.lock.json') -Raw | ConvertFrom-Json
$checkout = Join-Path $projectRoot 'third_party/metalslug'
if (-not (Test-Path -LiteralPath (Join-Path $checkout '.git'))) {
    & git clone --no-checkout $sources.metalslug.url $checkout
    if ($LASTEXITCODE) { throw 'Source clone failed' }
    & git -C $checkout checkout --detach $sources.metalslug.commit
    if ($LASTEXITCODE) { throw 'Pinned source checkout failed' }
    & git -C $checkout submodule update --init --recursive
    if ($LASTEXITCODE) { throw 'Source dependencies failed' }
}
$commit = & git -C $checkout rev-parse HEAD
if ($commit -ne $sources.metalslug.commit) { throw 'Metal Slug source revision differs from sources.lock.json' }
$runtime = Join-Path $checkout 'neogeorecomp'
$commit = & git -C $runtime rev-parse HEAD
if ($commit -ne $sources.neogeorecomp.commit) { throw 'neogeorecomp source revision differs from sources.lock.json' }
$patch = Join-Path $projectRoot $sources.patch
& git -C $runtime apply --reverse --check $patch 2>$null
if ($LASTEXITCODE) {
    & git -C $runtime apply --check $patch
    if ($LASTEXITCODE) { throw 'Local headers conflict with the VDAC4 adaptation patch' }
    & git -C $runtime apply $patch
    if ($LASTEXITCODE) { throw 'VDAC4 adaptation patch failed' }
}
