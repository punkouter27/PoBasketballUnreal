<#
.SYNOPSIS
  Acceptance check for a UNITE v3.2 Unitree R1 brain in PoBasketballUnreal (RULES.md R14, R41, R46).

.DESCRIPTION
  Used by PoPunkouterSoftware/scripts/global/unite_pipeline.py or by hand:
    powershell -File Scripts/accept_brain.ps1 -Brain <path to .onnx> [-Skill walk|stand] [-Install] [-NoBuild]
  Prints ONE JSON verdict line:
    {"app":"PoBasketballUnreal","accepted":true|false,"refused":null|"<reason>","policy_steps":N,"falls":N,...}
#>
param(
    [Parameter(Mandatory = $true)][string]$Brain,
    [ValidateSet('walk', 'stand')][string]$Skill = 'walk',
    [switch]$Install,
    [switch]$NoBuild,
    [switch]$AllowDev,
    [int]$TimeoutS = 300
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$UeRoot = if ($env:UE_ROOT) { $env:UE_ROOT } else { 'C:\Program Files\Epic Games\UE_5.8' }
$ProjDir = Join-Path $Root 'unreal\PoBasketballUnreal'
$Proj = Join-Path $ProjDir 'PoBasketballUnreal.uproject'
$Log = Join-Path $ProjDir 'Saved\Logs\PoBasketballUnreal.log'
$BrainPath = (Resolve-Path $Brain).Path

function Write-Verdict($obj, [int]$code) {
    Write-Output ($obj | ConvertTo-Json -Compress -Depth 5)
    exit $code
}

if (-not $NoBuild) {
    $dll = Join-Path $ProjDir 'Binaries\Win64\UnrealEditor-PoBasketballUnreal.dll'
    $built = if (Test-Path $dll) { (Get-Item $dll).LastWriteTimeUtc } else { [datetime]::MinValue }
    $newer = Get-ChildItem (Join-Path $ProjDir 'Source') -Recurse -File | Where-Object { $_.LastWriteTimeUtc -gt $built } | Select-Object -First 1
    if ($newer) {
        Write-Host "building PoBasketballUnrealEditor ($($newer.Name) is newer than the module)"
        & (Join-Path $UeRoot 'Engine\Build\BatchFiles\Build.bat') PoBasketballUnrealEditor Win64 Development "-Project=$Proj" -WaitMutex -NoHotReloadFromIDE | Select-String 'Result:'
        if ($LASTEXITCODE -ne 0) {
            Write-Verdict @{ app = 'PoBasketballUnreal'; accepted = $false; refused = $null; error = "editor build failed ($LASTEXITCODE)"; brain = $BrainPath } 2
        }
    }
}

if (Test-Path $Log) { Remove-Item $Log -Force }
$exe = Join-Path $UeRoot 'Engine\Binaries\Win64\UnrealEditor.exe'
$devFlag = if ($AllowDev) { ' -StreetballUniteAllowDev' } else { '' }
$argList = "`"$Proj`" -game -windowed -ResX=960 -ResY=540 -ForceRes -nosound -nosplash -unattended -StreetballR1SelfTest -StreetballR1Brain=`"$BrainPath`"$devFlag"
$p = Start-Process -FilePath $exe -ArgumentList $argList -PassThru
if (-not $p.WaitForExit($TimeoutS * 1000)) {
    Stop-Process -Id $p.Id -Force
    Write-Verdict @{ app = 'PoBasketballUnreal'; accepted = $false; refused = $null; error = "self-test did not finish in $TimeoutS s"; brain = $BrainPath; log = $Log } 2
}
if (-not (Test-Path $Log)) {
    Write-Verdict @{ app = 'PoBasketballUnreal'; accepted = $false; refused = $null; error = 'no game log written'; brain = $BrainPath } 2
}

$lines = Get-Content $Log
$lines | Select-String 'policy incompatible, refused|\[StreetballR1SelfTest\]' | ForEach-Object { Write-Host $_.Line }
$refusedLine = $lines | Select-String 'policy incompatible, refused' | Select-Object -First 1
$refused = if ($refusedLine) { $refusedLine.Line } else { $null }
$m = $lines | Select-String '\[StreetballR1SelfTest\] unitree_r1_a5 policy (loaded|NOT loaded), (\d+) policy steps, (\d+) falls' | Select-Object -First 1
$loaded = $false; $steps = 0; $falls = 0
if ($m) {
    $g = $m.Matches[0].Groups
    $loaded = ($g[1].Value -eq 'loaded')
    $steps = [int]$g[2].Value
    $falls = [int]$g[3].Value
}
$done = [bool]($lines | Select-String '\[StreetballR1SelfTest\] done')
$accepted = ($null -eq $refused) -and $loaded -and ($steps -gt 0) -and $done

if ($accepted -and $Install) {
    $srcDir = Split-Path $BrainPath -Parent
    $pkgName = Split-Path $srcDir -Leaf
    if (-not $pkgName -or $pkgName -eq 'brains') { $pkgName = "r1_$Skill" }
    $destDir = Join-Path $Root "unite\brains\$pkgName"
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
    Copy-Item $BrainPath (Join-Path $destDir 'policy.onnx') -Force
    $sc = [System.IO.Path]::ChangeExtension($BrainPath, '.json')
    if (Test-Path $sc) { Copy-Item $sc (Join-Path $destDir 'policy.json') -Force }
    $card = [System.IO.Path]::ChangeExtension($BrainPath, '.training.json')
    if (Test-Path $card) { Copy-Item $card (Join-Path $destDir 'policy.training.json') -Force }
    $trainLog = Join-Path $srcDir 'train_log.csv'
    if (Test-Path $trainLog) { Copy-Item $trainLog (Join-Path $destDir 'train_log.csv') -Force }
}

$verdict = [ordered]@{ app = 'PoBasketballUnreal'; accepted = $accepted; refused = $refused; loaded = $loaded; policy_steps = $steps; falls = $falls; selftest_done = $done; brain = $BrainPath; log = $Log }
Write-Verdict $verdict ($(if ($accepted) { 0 } else { 1 }))
