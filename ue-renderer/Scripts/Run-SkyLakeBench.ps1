param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet(23, 24, 25, 26, 27, 28)][int]$Protocol = 28,
    [string]$EngineRoot = $(if ($env:UE_ROOT) { $env:UE_ROOT } else { Join-Path $env:ProgramFiles 'Epic Games\UE_5.8' }),
    [string]$ProjectPath,
    [ValidateRange(1024, 65534)][int]$Port = 39782,
    [int]$ResX = 1920,
    [int]$ResY = 1080,
    [switch]$PresetsOnly,
    [switch]$HighOnly,
    [ValidateRange(0, 1)][int]$WaterP1 = 1,
    [ValidateRange(1, 5)][int]$Rounds = 3,
    [switch]$RasterOnly,
    [switch]$GpuEvents,
    [switch]$GpuTrace,
    [string[]]$BenchCase,
    [ValidateSet('Clear', 'Clouds', 'Motion', 'Layers', 'Day', 'Moon', 'Fog', 'AuroraProbe', 'AuroraMotion', 'AuroraLighting', 'AuroraBudget', 'AuroraVideo', 'Stage3Gpu', 'Stage3Visual', 'Stage3Sweep', 'Stage3Yaw')][string]$NightSkyCase,
    [ValidateRange(50, 100)][int]$RenderPercent = 80,
    [ValidateSet('Default', 'Black', 'Airglow', 'Galaxy', 'Dim', 'Hero')][string]$NightSkyLayer = 'Default',
    [ValidateSet('Off', 'Art', 'Physical')][string]$Aurora = 'Off',
    [ValidateRange(0.0, 20.0)][double]$AuroraIntensity = 8.0,
    [ValidateRange(0.0, 1.0)][double]$AuroraFilamentStrength = 0.63,
    [ValidateRange(-800.0, 800.0)][double]$AuroraBeltOffsetKm = 0.0,
    [ValidateRange(-1.0, 86400.0)][double]$AuroraClock = -1.0,
    [ValidateSet('Normal', 'Clear', 'Cirrus', 'Volume', 'Both', 'Plane')][string]$CloudFixture = 'Normal',
    [ValidateSet('All', 'MoonClouds', 'NewMoonClouds', 'NightHorizon', 'HaloArc', 'CloudTop', 'CloudTopNewMoon')][string]$VisualCase = 'All',
    [switch]$NativeCloudFallback,
    [ValidateRange(-1.0, 2.0)][double]$NightCloudSHStrength = -1.0,
    [ValidateRange(-1.0, 2.0)][double]$NightMoonHalo22Intensity = -1.0,
    [ValidateRange(-1.0, 1.0)][double]$NightCloudIridescenceStrength = -1.0
)

$ErrorActionPreference = 'Stop'
$editor = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'
$project = (Resolve-Path -LiteralPath $(if ($ProjectPath) { $ProjectPath } else { Join-Path $PSScriptRoot '..\MinecraftUEViewer.uproject' })).Path
$python = Get-Command python -CommandType Application | Select-Object -First 1
$ports = if ($Protocol -lt 27) { @($Port, ($Port + 1)) } else { @($Port) }
if (Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $ports -State Listen -ErrorAction SilentlyContinue) {
    throw "Benchmark port is in use ($($ports -join ', '))."
}
if (Test-Path -LiteralPath $OutputDirectory) { throw "Output already exists: $OutputDirectory" }
$output = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
$shots = (New-Item -ItemType Directory -Path (Join-Path $output 'shots')).FullName
$log = Join-Path $output 'renderer.log'
$quality = Join-Path $output 'quality.txt'
$profile = (New-Item -ItemType Directory -Path (Join-Path $output 'renderer-user')).FullName

$arguments = '"{0}" -game -RenderOffscreen -unattended -windowed -ResX={1} -ResY={2} -ForceRes -NoSplash -NoLiveCoding -NoSound -NoScreenMessages -NoPauseWhenUnfocused -NoCrashDialog -BridgeQualityTrace -BridgeQualityTraceShots="{3}" -BridgeHideDebugPanel -BridgePort={4} -BridgeQualityFile="{5}" -AbsLog="{6}" -UserDir="{7}" -ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient' -f $project, $ResX, $ResY, $shots, $Port, $quality, $log, $profile
$console = @("mc.Water.P1 $WaterP1", "mcue.Aurora.Enabled $([int]($Aurora -ne 'Off'))")
if ($NightSkyCase) {
    if ($Protocol -lt 27) { throw '-NightSkyCase requires shared-memory camera replay (protocol 27 or newer).' }
    $details = Join-Path $output 'minecraftue-graphics.txt'
    Set-Content -LiteralPath $details -Encoding ascii -Value @(
        "renderScale=$RenderPercent", 'exposureMode=0', 'localExposure=0',
        'frameGenMultiplier=0', 'motionBlur=0', 'cloudScale=100', 'cloudLayers=1'
    )
    if ($NightSkyCase -notin @('Clouds', 'Stage3Gpu', 'Stage3Visual', 'Stage3Sweep', 'Stage3Yaw')) { $console += 'r.VolumetricCloud 0' }
    if ($NightSkyCase -eq 'Day' -or $NativeCloudFallback) { $console += 'mcue.Clouds.PreviewNative 1' }
    if ($CloudFixture -ne 'Normal') {
        $fixtureIndex = [Array]::IndexOf(@('Normal','Clear','Cirrus','Volume','Both','Plane'), $CloudFixture)
        $console += "mcue.Clouds.Fixture $fixtureIndex"
    }
    $culture = [Globalization.CultureInfo]::InvariantCulture
    foreach ($name in @('NightCloudSHStrength','NightMoonHalo22Intensity','NightCloudIridescenceStrength')) {
        $value = Get-Variable -Name $name -ValueOnly
        if ($value -ge 0) { $console += "mcue.Clouds.$name $($value.ToString($culture))" }
    }
    if ($NightSkyCase -eq 'Fog') { Add-Content -LiteralPath $details -Encoding ascii -Value 'fogDensity=200' }
    if ($NightSkyLayer -ne 'Default') {
        foreach ($layer in @('Airglow', 'Galaxy', 'Dim', 'Hero')) {
            if ($layer -ne $NightSkyLayer) { $console += "mcue.NightSky.$layer 0" }
        }
    }
    $arguments += ' -BridgeWaterP2CaptureDir="{0}"' -f $shots
    if ($Aurora -ne 'Off') {
        $console += "mcue.Aurora.Palette $([int]($Aurora -eq 'Physical'))"
        $console += "mcue.Aurora.Intensity $($AuroraIntensity.ToString($culture))"
        $console += "mcue.Aurora.FilamentStrength $($AuroraFilamentStrength.ToString($culture))"
        $console += "mcue.Aurora.BeltOffsetKm $($AuroraBeltOffsetKm.ToString($culture))"
        if ($AuroraClock -ge 0) { $console += "mcue.Aurora.Clock $($AuroraClock.ToString($culture))" }
    }
    if ($NightSkyCase -eq 'AuroraVideo') {
        if ($Aurora -eq 'Off' -or $AuroraClock -ge 0) { throw 'AuroraVideo requires an active palette and a running animation clock.' }
        $arguments += ' -UseFixedTimeStep -FPS=30 -DumpMovie'
    }
    if ($NightSkyCase -eq 'Stage3Sweep') {
        $arguments += ' -UseFixedTimeStep -FPS=30 -DumpMovie'
    }
    if ($NightSkyCase -in @('AuroraProbe', 'Stage3Yaw')) {
        if ($Aurora -eq 'Off') { throw 'Select an aurora palette for AuroraProbe.' }
        $arguments += ' -BridgeAuroraProbeDir="{0}"' -f $shots
        if ($AuroraClock -lt 0) { $console += 'mcue.Aurora.Clock 720' }
    }
}
if ($GpuTrace) { $console += 'r.RDG.Events 3' }
if ($Protocol -ge 26) {
    $arguments += ' -d3d12 -sm6 -ExecCmds="{0}" -BridgeQualityTraceCsv="{1}"' -f ($console -join ","), (Join-Path $output 'frame-timings.csv')
}
if ($GpuEvents) {
    if ($Protocol -lt 26 -or !$HighOnly) { throw '-GpuEvents requires protocol 26 or newer and -HighOnly.' }
    $arguments += ' -csvGpuStats -csvCompression=0 -BridgeGpuEventFrames={0}' -f (240 * $Rounds - 30)
}
if ($GpuTrace) {
    $arguments += ' -trace=gpu,frame -tracefile="{0}"' -f (Join-Path $output 'gpu.utrace')
}
if ($RasterOnly) {
    $arguments += ' -noraytracing -ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0 -ini:Engine:[/Script/Engine.RendererSettings]:r.PathTracing=0'
}
$viewer = Start-Process -FilePath $editor -ArgumentList $arguments -WindowStyle Hidden -PassThru
try {
    # A cold shader cache has to compile the water material and its mesh-pass permutations.
    $deadline = [DateTime]::UtcNow.AddMinutes(10)
    while (!(Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $Port -OwningProcess $viewer.Id -State Listen -ErrorAction SilentlyContinue)) {
        if ($viewer.HasExited -or [DateTime]::UtcNow -ge $deadline) { throw "UE listener failed. See $log" }
        Start-Sleep -Milliseconds 400
    }
    if (Select-String -LiteralPath $log -Pattern 'M_McWater\.uasset: Failed to compile Material|Failed to compile Material /Game/Bridge/M_McWater' -Quiet) {
        throw "The water material failed to compile. See $log"
    }
    $driver = Join-Path $PSScriptRoot 'bench_sky_lake.py'
    $benchArgs = @($driver, $log, $quality, $shots, '--port', $Port, '--protocol', $Protocol)
    if ($PresetsOnly) { $benchArgs += '--presets-only' }
    if ($HighOnly -and !$NightSkyCase) { $benchArgs += @('--high-only', '--rounds', $Rounds) }
    if ($NightSkyCase) {
        $benchArgs += @('--night-sky-case', $NightSkyCase, '--rounds', $Rounds)
    }
    if ($VisualCase -ne 'All') { $benchArgs += @('--visual-case', $VisualCase) }
    foreach ($caseName in $BenchCase) { $benchArgs += @('--bench-case', $caseName) }
    & $python.Source @benchArgs | Tee-Object -FilePath (Join-Path $output 'results.txt')
    if ($LASTEXITCODE -ne 0) { throw "Sky/Lake benchmark failed. See $log" }
    $skyAndCloudMaterials = '(M_McSkyDome|M_CirrusSky|M_CloudStudy|M_EpicCloudLayers|M_McStockCloudVolume)'
    if ($NightSkyCase -and (Select-String -LiteralPath $log -Pattern "$skyAndCloudMaterials.*Failed to compile Material|Failed to compile Material.*$skyAndCloudMaterials" -Quiet)) {
        throw "A sky or cloud material failed to compile. See $log"
    }
} finally {
    if (!$viewer.HasExited) {
        Stop-Process -InputObject $viewer
        if (!$viewer.WaitForExit(10000)) { throw "Benchmark renderer did not exit: $($viewer.Id)" }
    }
}
