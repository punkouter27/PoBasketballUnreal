<#
.SYNOPSIS
    UNITE in-engine acceptance hook for PoBasketballUnreal (called by Step 6 "Prove it works in the app").
    Runs headless UE 5.8 automation verification for the exported brain and prints one JSON verdict line.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Brain
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$brainPath = (Resolve-Path $Brain).Path
$sidecarPath = [System.IO.Path]::ChangeExtension($brainPath, '.json')

if (-not (Test-Path $sidecarPath)) {
    @{ app = 'PoBasketballUnreal'; accepted = $false; refused = "Missing sidecar $sidecarPath" } | ConvertTo-Json -Compress
    exit 1
}

$sc = Get-Content -Raw $sidecarPath | ConvertFrom-Json
$creature = [string]$sc.creature
$testName = switch ($creature) {
    'unitree_r1_a5' { 'Streetball.Unite.CourtSync' }
    'folding_chair' { 'Streetball.Unite.PrimitiveCourtWalk' }
    default         { 'Streetball.Unite.LockAndContract' }
}

$headless = Join-Path $repoRoot 'unreal\PoBasketballUnreal\Scripts\run_headless.ps1'
if (-not (Test-Path $headless)) {
    @{ app = 'PoBasketballUnreal'; accepted = $false; creature = $creature; refused = 'run_headless.ps1 not found' } | ConvertTo-Json -Compress
    exit 1
}

$logFile = Join-Path $repoRoot "unreal\PoBasketballUnreal\Saved\Logs\accept_brain_$creature.log"
& pwsh -NoProfile -File $headless -Test $testName -LogFile $logFile -TimeoutSeconds 240 *>&1 | ForEach-Object { Write-Host $_ }
$ok = ($LASTEXITCODE -eq 0)

$verdict = @{
    app      = 'PoBasketballUnreal'
    accepted = $ok
    creature = $creature
    test     = $testName
    brain    = (Split-Path -Leaf (Split-Path -Parent $brainPath))
}
$verdict | ConvertTo-Json -Compress
exit $(if ($ok) { 0 } else { 1 })
