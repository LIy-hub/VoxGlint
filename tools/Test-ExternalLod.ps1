[CmdletBinding()]
param(
    [string]$EngineRoot = $env:UE_ROOT,
    [string]$ProjectPath,
    [string]$OutputDirectory,
    [string]$GradleUserHome,
    [string]$VoxyJar,
    [string]$DhJar,
    [string]$SodiumJar,
    [switch]$FilesystemDdc,
    [switch]$Offline
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $repo 'ue-renderer\EnginePatches\Initialize-SourceEngine.ps1')
$EngineRoot = Resolve-VoxGlintEngine $EngineRoot
if (!$ProjectPath) {
    $ProjectPath = Join-Path $repo 'ue-renderer\MinecraftUEViewer.uproject'
}
$project = (Resolve-Path -LiteralPath $ProjectPath).Path
if ([bool]$VoxyJar -ne [bool]$DhJar -or ($SodiumJar -and !$VoxyJar)) {
    throw 'Pass both -VoxyJar and -DhJar to verify the upstream JAR signatures.'
}
if ($VoxyJar) {
    $VoxyJar = (Resolve-Path -LiteralPath $VoxyJar).Path
    $DhJar = (Resolve-Path -LiteralPath $DhJar).Path
    if ($SodiumJar) { $SodiumJar = (Resolve-Path -LiteralPath $SodiumJar).Path }
}
$editor = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
if (!$OutputDirectory) {
    $run = (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8)
    $OutputDirectory = Join-Path $repo "ue-renderer\Saved\ExternalLodValidation\$run"
}
$output = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
Write-Host "Evidence directory $output"

function Invoke-VoxGlintSuite {
    param(
        [string]$Name,
        [string[]]$LaunchArguments,
        [string[]]$RequiredSuites
    )

    $suite = (New-Item -ItemType Directory -Path (Join-Path $output $Name)).FullName
    $log = Join-Path $suite 'Automation.log'
    $report = Join-Path $suite 'Report'
    $arguments = @(
        ('"{0}"' -f $project)
        '-unattended -nop4 -NoSplash -NoLiveCoding -NoCrashDialog -NoSound -Multiprocess'
        '-forcelogflush -stdout -FullStdOutLogOutput'
        ('-AbsLog="{0}"' -f $log)
        ('-ReportExportPath="{0}"' -f $report)
        ('-UserDir="{0}"' -f (Join-Path $suite 'User'))
        ('-PyramidTestDir="{0}"' -f (Join-Path $suite 'Pyramid'))
        ('-ClipmapEvidence="{0}"' -f (Join-Path $suite 'ClipmapEvidence'))
        '-TestExit="Automation Test Queue Empty"'
    ) + $LaunchArguments
    if ($FilesystemDdc) {
        $arguments += '-ddc=InstalledNoZenLocalFallback'
    }
    $launch = @{
        FilePath = $editor
        ArgumentList = $arguments
        WindowStyle = 'Hidden'
        PassThru = $true
        RedirectStandardOutput = (Join-Path $suite 'stdout.log')
        RedirectStandardError = (Join-Path $suite 'stderr.log')
    }
    $runner = Start-Process @launch
    try {
        if (!$runner.WaitForExit(1200000)) {
            Stop-Process -InputObject $runner -ErrorAction SilentlyContinue
            throw "Suite $Name timed out. See $log"
        }
        $index = Join-Path $report 'index.json'
        if (!(Test-Path -LiteralPath $index -PathType Leaf)) {
            throw "Suite $Name exited $($runner.ExitCode) without an automation report. See $log"
        }
        $results = Get-Content -LiteralPath $index -Raw | ConvertFrom-Json
        foreach ($prefix in $RequiredSuites) {
            if (!($results.tests | Where-Object { $_.fullTestPath.StartsWith($prefix) })) {
                throw "Suite $Name did not run any $prefix tests. See $index"
            }
        }
        # The GPU readbacks return success with an informational event on unsupported RHIs.
        # A D3D12/SM6 validation must distinguish that path from real readback results.
        foreach ($test in $results.tests) {
            if ($test.fullTestPath -notmatch '^MinecraftUEViewer\.(VoxelGI\.GPU\.|Water\.P2CasterRaster$)') { continue }
            foreach ($entry in $test.entries) {
                if ($entry.event.message -match 'requires? (deferred )?SM5 or above') {
                    throw "Skipped GPU validation $($test.fullTestPath): $($entry.event.message) See $index"
                }
            }
        }
        if ($runner.ExitCode -ne 0 -or $results.failed -or $results.notRun -or $results.inProcess) {
            throw "Suite $Name exited $($runner.ExitCode), failed $($results.failed), not run $($results.notRun), unfinished $($results.inProcess). See $index"
        }
        Write-Host "$Name passed $($results.tests.Count) tests ($($results.succeededWithWarnings) with warnings)"
    } finally {
        $runner.Dispose()
    }
}

$failures = [System.Collections.Generic.List[string]]::new()
$fabricLog = Join-Path $output 'fabric-check.log'
Push-Location (Join-Path $repo 'fabric-bridge')
try {
    $gradleArguments = @()
    if ($GradleUserHome) { $gradleArguments += @('--gradle-user-home', $GradleUserHome) }
    $gradleArguments += @('check', '--console=plain')
    if ($VoxyJar) {
        $gradleArguments += @('verifyExternalLodVendor', "-PvoxyLodJar=$VoxyJar", "-PdhLodJar=$DhJar")
        if ($SodiumJar) { $gradleArguments += "-PsodiumLodJar=$SodiumJar" }
    }
    if ($Offline) { $gradleArguments += '--offline' }
    & .\gradlew.bat @gradleArguments *> $fabricLog
    if ($LASTEXITCODE -ne 0) {
        throw "Fabric check exited $LASTEXITCODE. See $fabricLog"
    }
    Write-Host "Fabric check passed. See $fabricLog"
} catch {
    $failures.Add($_.Exception.Message)
} finally {
    Pop-Location
}

$buildLog = Join-Path $output 'ue-build.log'
try {
    Initialize-VoxGlintEngine $EngineRoot $project *> $buildLog
    if (!(Test-Path -LiteralPath $editor -PathType Leaf)) { throw "Missing $editor" }
    $built = $true
} catch {
    $built = $false
    $failures.Add("UE build failed. $_ See $buildLog")
}
if ($built) {
    Write-Host "UE build passed. See $buildLog"
    try {
        $required = @('MinecraftUEViewer.', 'MinecraftVoxelClipmap.', 'MinecraftUEViewer.VoxelGI.SectionValidation',
                      'MinecraftUEViewer.VoxelGI.RollingWindow', 'MinecraftUEViewer.Water.P2CasterRaster')
        $giHeader = Join-Path $EngineRoot 'Engine\Source\Runtime\Renderer\Private\DeferredShadingRenderer.h'
        if (!(Test-VoxGlintInstalledEngine $EngineRoot) -or (Test-Path -LiteralPath $giHeader -PathType Leaf)) {
            # Some installed engines also expose the GI delegate. Match MinecraftUEViewer.Build.cs.
            foreach ($test in 'AirLight', 'BlockIntervals', 'Directions', 'IrradianceReuse',
                              'JointFilter', 'PageReuse', 'RayReference') {
                $required += "MinecraftUEViewer.VoxelGI.GPU.$test"
            }
        }
        Invoke-VoxGlintSuite -Name 'editor' -LaunchArguments @(
            '-RenderOffscreen -d3d12 -sm6 -noraytracing'
            '-ExecCmds="Automation RunTests MinecraftUEViewer+MinecraftVoxelClipmap"'
        ) -RequiredSuites $required
    } catch {
        $failures.Add($_.Exception.Message)
    }
    try {
        Invoke-VoxGlintSuite -Name 'client-dx12' -LaunchArguments @(
            '/Engine/Maps/Entry?game=/Script/Engine.GameModeBase'
            '-game -RenderOffscreen -windowed -ResX=2560 -ResY=1440 -ForceRes -d3d12 -sm6 -noraytracing'
            '-NoPauseWhenUnfocused -csvGpuStats -csvCompression=0'
            '-ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient'
            '-ExecCmds="r.DynamicGlobalIlluminationMethod 0,r.ReflectionMethod 0,r.VolumetricFog 0,r.MegaLights.Allowed 0,r.EyeAdaptationQuality 0,r.AntiAliasingMethod 2,r.ScreenPercentage 100,r.DynamicRes.OperationMode 0,r.VSync 0,r.GPUCsvStatsEnabled 1,t.MaxFPS 0,Automation RunTests MinecraftVoxelClipmap+MinecraftUEViewer.Water.LoadedSectionGeometryHandoff"'
        ) -RequiredSuites @('MinecraftVoxelClipmap.', 'MinecraftUEViewer.Water.LoadedSectionGeometryHandoff')
    } catch {
        $failures.Add($_.Exception.Message)
    }
}
if ($failures.Count) { throw ($failures -join [Environment]::NewLine) }
