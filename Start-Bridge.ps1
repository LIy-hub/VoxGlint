param(
    [string]$EngineRoot = $env:UE_ROOT,
    [switch]$Build,
    [switch]$LocalFab,
    [string]$MinecraftArgs,
    [switch]$BridgeTrace,
    [switch]$BridgeTerrainLighting,
    [switch]$BridgeHardwareRayTracing,
    [switch]$BridgeNoHardwareRayTracing,
    [switch]$BridgeGradientNormals,
    [switch]$BridgeWaterCurves,
    [ValidateSet('Auto', 'On', 'Off')][string]$NaturalWater = 'Auto',
    [switch]$BridgeReleaseShortcut,
    [switch]$BridgeHideDebugPanel,
    [switch]$BridgeCpuHud,
    [ValidateSet('Auto', 'Baseline', 'Performance', 'Balanced', 'High', 'Ultra', 'Cinematic', 'RasterHigh', '2K_HighVisual_40Plus', '0', '1', '2', '3', '4', '5')][string]$BridgeQuality = 'High',
    [int]$BridgeHudMaxFps,
    [ValidateSet('Off', 'OnReady', 'OnRequest')][string]$PerformanceCapture = 'Off',
    [ValidatePattern('^\d+\.\d+(\.\d+)?$')][string]$MinecraftVersion,
    [ValidateSet('auto','humilis','congestus','sc','ac','ns','cb','ci','clear','legacy')][string]$VoxCloud,
    [ValidateSet('live','clear','rain','storm')][string]$VoxWeather,
    [ValidateRange(0,65535)][int]$VoxCloudSeed,
    [ValidateSet('auto','off','depression','typhoon','mature','decay')][string]$VoxCyclone,
    [ValidateRange(0,1)][int]$VoxCloudScaleMode,
    [ValidateRange(0,1)][int]$VoxLocalClouds,
    [ValidateRange(0,1)][int]$VoxCloudValley,
    [ValidateSet('0','1','preview')][string]$VoxCloudAdaptive
)

$ErrorActionPreference = 'Stop'
if ($MinecraftVersion -and !(Test-Path -LiteralPath (Join-Path $PSScriptRoot "fabric-bridge\targets\$MinecraftVersion\gradle.properties") -PathType Leaf)) {
    throw "Unsupported Minecraft version $MinecraftVersion"
}
if ($PSBoundParameters.ContainsKey('BridgeHudMaxFps')) {
    Write-Warning 'BridgeHudMaxFps 已弃用，HUD 跟随 Minecraft 的帧率设置。'
}
$project = Join-Path $PSScriptRoot 'ue-renderer\MinecraftUEViewer.uproject'
$bridgePort = 39182
$occupiedPorts = @(Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $bridgePort -State Listen -ErrorAction SilentlyContinue |
    Select-Object -ExpandProperty LocalPort -Unique)
if ($occupiedPorts.Count) {
    throw "桥接端口 $($occupiedPorts -join '、') 已被占用。请先退出占用端口的窗口。"
}
# Keep launcher builds opt-in. The source version needs a patch check on launch.
. (Join-Path $PSScriptRoot 'ue-renderer\EnginePatches\Initialize-SourceEngine.ps1')
$EngineRoot = Resolve-VoxGlintEngine $EngineRoot
$buildEditor = $Build -or !(Test-VoxGlintInstalledEngine $EngineRoot)
if ($buildEditor) {
    & (Join-Path $PSScriptRoot 'ue-renderer\Scripts\Prepare-FrameGenerationPlugins.ps1')
    Initialize-VoxGlintEngine $EngineRoot $project
}
$editor = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'
if (!(Test-Path -LiteralPath $editor -PathType Leaf)) { throw "找不到 UE 编辑器：$editor" }

# A clean public checkout needs the local UE cloud and Niagara templates.
& (Join-Path $PSScriptRoot 'Prepare-RendererAssets.ps1') -EngineRoot $EngineRoot -SkipEditorBuild:$buildEditor

foreach ($variable in 'JAVA_HOME', 'GRADLE_USER_HOME') {
    if (-not [Environment]::GetEnvironmentVariable($variable)) {
        $value = [Environment]::GetEnvironmentVariable($variable, 'User')
        if ($value) { [Environment]::SetEnvironmentVariable($variable, $value) }
    }
}

$viewerArgs = @($editor, $project, '-game', '-windowed', '-NoSplash', '-NoLoadingScreen', '-NoLiveCoding', "-BridgeQuality=$BridgeQuality")
if ($VoxCloud) { $viewerArgs += "-VoxCloud=$VoxCloud" }
if ($VoxWeather) { $viewerArgs += "-VoxWeather=$VoxWeather" }
if ($PSBoundParameters.ContainsKey('VoxCloudSeed')) { $viewerArgs += "-VoxCloudSeed=$VoxCloudSeed" }
foreach ($name in @('VoxCyclone', 'VoxCloudScaleMode', 'VoxLocalClouds', 'VoxCloudValley', 'VoxCloudAdaptive')) {
    if ($PSBoundParameters.ContainsKey($name)) { $viewerArgs += "-$name=$($PSBoundParameters[$name])" }
}
if ($LocalFab) {
    $viewerArgs += '-BridgeLocalFab'
    if ($PSBoundParameters.ContainsKey('BridgeQuality')) { $viewerArgs += '-BridgeLockLaunchQuality' }
}
if ($BridgeTrace) { $viewerArgs += '-BridgeTrace' }
# Auto is resolved by UE after loading the same player settings as a packaged launch.
if ($NaturalWater -eq 'On') { $viewerArgs += '-BridgeNaturalWater' }
elseif ($NaturalWater -eq 'Off') { $viewerArgs += '-BridgeNoNaturalWater' }
if ($BridgeWaterCurves -and $NaturalWater -ne 'On') { $viewerArgs += '-ExecCmds=mc.Water.Curves 1' }
if ($BridgeTerrainLighting -or $BridgeHardwareRayTracing) { $viewerArgs += @('-dx12', '-sm6') }
if ($BridgeNoHardwareRayTracing) {
    $viewerArgs += @('-noraytracing', '-ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0')
}
if ($BridgeReleaseShortcut) { $viewerArgs += '-BridgeReleaseShortcut' }
if ($BridgeCpuHud) { $viewerArgs += '-BridgeCpuHud' }
if ($BridgeHideDebugPanel) { $viewerArgs += '-BridgeHideDebugPanel' }
if ($PerformanceCapture -ne 'Off') {
    $session = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), ([guid]::NewGuid().ToString('N').Substring(0, 8))
    $profileDir = Join-Path $PSScriptRoot "ue-renderer\Saved\Profiling\BridgePerformance\$session"
    New-Item -ItemType Directory -Path $profileDir -Force | Out-Null
    $request = Join-Path $profileDir 'capture.request'
    if ($PerformanceCapture -eq 'OnReady') { New-Item -ItemType File -Path $request | Out-Null }
    $viewerArgs += @("-BridgePerformanceDir=$profileDir", '-csvGpuStats', '-csvCompression=0')
    Write-Host "性能采集目录 $profileDir"
    Write-Host "执行后切回游戏，3 秒后提交采集请求"
    Write-Host "Start-Sleep -Seconds 3; New-Item -ItemType File -Path '$request' -Force"
}
$rendererCommandFile = [IO.Path]::GetTempFileName()
$priorRendererCommand = $env:VOXGLINT_DEV_RENDERER_COMMAND
$priorSession = $env:VOXGLINT_SESSION_DIR
if ($env:VG_PERF -ne '0') {
    try {
        $mc = if ($MinecraftVersion) { $MinecraftVersion } else { 'default' }
        $session = & python -B (Join-Path $PSScriptRoot 'tools/session_perf.py') start --parent $PID --version $mc
        if ($LASTEXITCODE -eq 0 -and $session) {
            $env:VOXGLINT_SESSION_DIR = $session
            Write-Host "VoxGlint P95 · $session/report.html"
        }
    } catch { Write-Warning "VoxGlint session capture unavailable: $_" }
}
try {
    [IO.File]::WriteAllLines($rendererCommandFile, [string[]]$viewerArgs, [Text.UTF8Encoding]::new($false))
    $env:VOXGLINT_DEV_RENDERER_COMMAND = $rendererCommandFile
    Push-Location (Join-Path $PSScriptRoot 'fabric-bridge')
    try {
        $gradleArgs = @('--offline', 'runClient')
        if ($MinecraftVersion) { $gradleArgs += "-Pminecraft_version=$MinecraftVersion" }
        if ($BridgeGradientNormals) { $gradleArgs += '-PgradientNormals' }
        if ($MinecraftArgs) { $gradleArgs += "--args=$MinecraftArgs" }
        & .\gradlew.bat @gradleArgs
        if ($LASTEXITCODE -ne 0) { throw 'Minecraft 启动或运行失败。' }
    } finally {
        Pop-Location
    }
} finally {
    if ($env:VOXGLINT_SESSION_DIR -and $env:VOXGLINT_SESSION_DIR -ne $priorSession) {
        New-Item -ItemType File -Path (Join-Path $env:VOXGLINT_SESSION_DIR 'stop') -Force -ErrorAction SilentlyContinue | Out-Null
    }
    $env:VOXGLINT_SESSION_DIR = $priorSession
    $env:VOXGLINT_DEV_RENDERER_COMMAND = $priorRendererCommand
    Remove-Item -LiteralPath $rendererCommandFile -ErrorAction SilentlyContinue
}
