param(
    [string]$OutputDirectory,
    [string]$EngineRoot = $(if ($env:UE_ROOT) { $env:UE_ROOT } else { Join-Path $env:ProgramFiles 'Epic Games\UE_5.8' }),
    [string]$ProjectPath = (Join-Path $PSScriptRoot '..\MinecraftUEViewer.uproject'),
    [switch]$OfflineBudget,
    [switch]$RealSave,
    [string]$SaveDirectory,
    [string]$Dimension = 'minecraft:overworld',
    [ValidateSet(128, 256, 512)][int]$Radius = 128,
    [string]$CacheDirectory,
    [ValidateCount(3, 3)][double[]]$CameraBlock,
    [double]$CameraYaw
)

$ErrorActionPreference = 'Stop'
$editor = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'
$project = (Resolve-Path -LiteralPath $ProjectPath).Path
$RealSave = $RealSave -or ![string]::IsNullOrWhiteSpace($SaveDirectory)
if (!$OutputDirectory) {
    $folder = if ($RealSave) { 'RealSave' } else { 'Synthetic' }
    $OutputDirectory = Join-Path (Split-Path $project -Parent) "Saved\ClipmapQuality\$folder"
}
if (Test-Path -LiteralPath $OutputDirectory) { throw "Output already exists: $OutputDirectory" }
$output = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
$profile = Join-Path $output 'Profile'
$log = Join-Path $output 'Run.log'
$trace = Join-Path $output 'gpu.utrace'
$console = @(
    'r.DynamicGlobalIlluminationMethod 0', 'r.ReflectionMethod 0', 'r.VolumetricFog 0',
    'r.MegaLights.Allowed 0',
    'r.EyeAdaptationQuality 0', 'r.AntiAliasingMethod 2', 'r.ScreenPercentage 100',
    'r.DynamicRes.OperationMode 0', 'r.VSync 0', 'r.OneFrameThreadLag 1', 'r.GTSyncType 0',
    'r.GPUCsvStatsEnabled 1', 'r.ProfileGPU.ShowUI 0', 't.MaxFPS 0'
)
if ($OfflineBudget) {
    $console += @('r.AmbientOcclusionLevels 0', 'r.TranslucentLightingVolume 0')
}
$console += 'Automation RunTests MinecraftVoxelClipmap.RenderQuality'
$cli = '"{0}" /Engine/Maps/Entry?game=/Script/Engine.GameModeBase -game -RenderOffscreen -windowed -ResX=2560 -ResY=1440 -ForceRes -d3d12 -sm6 -noraytracing -unattended -Multiprocess -NoSplash -NoSound -NoLiveCoding -NoCrashDialog -NoPauseWhenUnfocused -csvGpuStats -csvCompression=0 -AbsLog="{1}" -UserDir="{2}" -ClipmapEvidence="{3}" -trace=gpu,frame,counters -tracefile="{4}" -ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient -ExecCmds="{5}" -TestExit="Automation Test Queue Empty"' -f $project, $log, $profile, $output, $trace, ($console -join ',')
if ($RealSave) {
    $cli += ' -ClipmapRealSave -ClipmapDimension="{0}" -ClipmapRadius={1}' -f $Dimension, $Radius
    if ($SaveDirectory) { $cli += ' -ClipmapSave="{0}"' -f $SaveDirectory }
    if ($CacheDirectory) { $cli += ' -ClipmapCache="{0}"' -f $CacheDirectory }
    $invariant = [System.Globalization.CultureInfo]::InvariantCulture
    if ($CameraBlock) {
        foreach ($axis in 0..2) {
            $cli += ' -ClipmapCamera{0}={1}' -f 'XYZ'[$axis], $CameraBlock[$axis].ToString($invariant)
        }
    }
    $cli += ' -ClipmapCameraYaw={0}' -f $CameraYaw.ToString($invariant)
}
$viewer = Start-Process -FilePath $editor -ArgumentList $cli -WindowStyle Hidden -PassThru
$timeoutMs = if ($RealSave) { 1020000 } else { 360000 }
if (!$viewer.WaitForExit($timeoutMs)) {
    Stop-Process -InputObject $viewer
    throw "Quality capture timed out. See $log"
}
if ($viewer.ExitCode -ne 0 -or !(Select-String -LiteralPath $log -SimpleMatch 'Test Completed. Result={Success} Name={RenderQuality}' -Quiet)) {
    throw "Quality capture failed. See $log"
}
Write-Output $output
