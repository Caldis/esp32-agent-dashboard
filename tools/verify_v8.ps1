# verify_v8.ps1 - Run full real-hardware UI v8 verification under exclusive COM9 ownership.
param(
    [string]$Port = "COM9",
    [switch]$NoBridge
)

$ErrorActionPreference = 'Stop'
$scriptDir = $PSScriptRoot
$withPort = Join-Path $scriptDir 'with_port.ps1'
$verifyPy = Join-Path $scriptDir 'verify_v8.py'

$cmd = {
    python $verifyPy --port $Port
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}.GetNewClosure()
$params = @{ Command = $cmd }
if ($NoBridge) { $params['NoBridge'] = $true }
& $withPort @params
exit $LASTEXITCODE
