param(
    [string]$EngineRoot = $env:UE_ROOT,
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MinecraftUEViewer.uproject')).Path
$root = Split-Path -Parent $project
. (Join-Path $root 'EnginePatches\Initialize-SourceEngine.ps1')
$EngineRoot = Resolve-VoxGlintEngine $EngineRoot
if (!(Test-Path -LiteralPath (Join-Path $root 'Content\UltraDynamicSky\Materials\Weather\UltraDynamicWeather_Parameters.uasset'))) {
    throw 'Install Fab V10 into this project before assembling local weather.'
}
if (!$SkipBuild) {
    & (Join-Path $PSScriptRoot 'Prepare-FrameGenerationPlugins.ps1')
    Initialize-VoxGlintEngine $EngineRoot $project
}
$editor = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
if (!(Test-Path -LiteralPath $editor)) { throw "UnrealEditor-Cmd.exe not found at $editor" }
$script = Join-Path $PSScriptRoot 'install_fab_uds_udw_suite.py'
$log = Join-Path $root 'Saved\Logs\InstallLocalWeather.log'
& $editor $project -run=pythonscript "-script=$script" -EnablePlugins=PythonScriptPlugin -nullrhi -unattended -NoSplash -NoSound -NoLiveCoding -NoCrashDialog "-AbsLog=$log"
if ($LASTEXITCODE -or !(Select-String -LiteralPath $log -SimpleMatch 'VoxGlint local Fab suite ready' -Quiet)) {
    throw "Local weather assembly failed. See $log"
}
Write-Host "VoxGlint local Fab suite ready. Log $log"
