param(
    [Parameter(Mandatory)][string]$Project,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$EngineRoot = $(if ($env:UE_ROOT) { $env:UE_ROOT } else { Join-Path $env:ProgramFiles 'Epic Games\UE_5.8' }),
    [ValidateRange(1024, 65531)][int]$Port = 40692,
    [ValidateSet('active', 'missing', 'disabled', 'declined')][string[]]$Mode = @('active', 'missing', 'disabled', 'declined')
)

$ErrorActionPreference = 'Stop'
$projectFile = (Resolve-Path -LiteralPath $Project).Path
$projectDirectory = Split-Path -Parent $projectFile
$mainProject = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\MinecraftUEViewer.uproject')).Path
if ($projectFile -eq $mainProject) {
    throw 'Pass an isolated copy of the Unreal project. The fixture saves a test Blueprint into its Content directory.'
}
if (Test-Path -LiteralPath $OutputDirectory) { throw "Output directory already exists ($OutputDirectory)." }
$output = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
$editor = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'
$commandlet = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
$python = (Get-Command python -CommandType Application | Select-Object -First 1).Source
$adapterClasses = @{
    active   = '/Game/VoxGlintTest/UDW/BP_UdwFixture.BP_UdwFixture_C'
    missing  = '/Game/VoxGlintTest/UDW/BP_Missing.BP_Missing_C'
    disabled = '/Game/VoxGlintTest/UDW/BP_UdwFixture.BP_UdwFixture_C'
    declined = '/Game/VoxGlintTest/UDW/BP_UdwDecliningFixture.BP_UdwDecliningFixture_C'
}
$createLog = Join-Path $output 'create-fixture.log'
$createProfile = (New-Item -ItemType Directory -Path (Join-Path $output 'editor-user')).FullName
$createScript = Join-Path $PSScriptRoot 'create_udw_fixture.py'
$common = '-nullrhi -unattended -Multiprocess -NoSplash -NoLiveCoding -NoSound -NoCrashDialog'
$createArgs = '"{0}" -run=pythonscript -script="{1}" -EnablePlugins=PythonScriptPlugin {2} -AbsLog="{3}" -UserDir="{4}"' -f `
    $projectFile, $createScript, $common, $createLog, $createProfile
$creator = Start-Process -FilePath $commandlet -ArgumentList $createArgs -WorkingDirectory $projectDirectory -WindowStyle Hidden -PassThru
try {
    if (!$creator.WaitForExit(120000) -or $creator.ExitCode -ne 0 -or
        !(Select-String -LiteralPath $createLog -SimpleMatch 'VOXGLINT_UDW_FIXTURE_READY' -Quiet)) {
        throw "Could not create the synthetic UDW adapter. See $createLog."
    }
} finally {
    if (!$creator.HasExited) { Stop-Process -InputObject $creator }
}

$replay = Join-Path $PSScriptRoot 'validate_udw_runtime.py'
foreach ($name in $Mode) {
    if (Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $Port -State Listen -ErrorAction SilentlyContinue) {
        throw "UDW fixture port $Port is in use."
    }
    $run = (New-Item -ItemType Directory -Path (Join-Path $output $name)).FullName
    $log = Join-Path $run 'renderer.log'
    $quality = Join-Path $run 'quality.txt'
    $profile = (New-Item -ItemType Directory -Path (Join-Path $run 'renderer-user')).FullName
    $requested = if ($name -eq 'missing') { 1 } else { 0 }
    if ($name -in @('active', 'declined')) {
        Set-Content -LiteralPath (Join-Path $run 'minecraftue-graphics.txt') -Value 'weatherBackend=1' -Encoding ascii
    }
    $adapter = $adapterClasses[$name]
    $launch = '"{0}" -game {1} -NoPauseWhenUnfocused -ForceLogFlush -BridgeTraceUDW -BridgeWeatherProbeDir="{2}" ' +
        '-BridgePort={3} -AbsLog="{4}" -UserDir="{5}" -BridgeQualityFile="{6}" ' +
        '-ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient ' +
        '-ini:Engine:[VoxGlint.UDW]:AdapterClass={7} -ini:Engine:[SystemSettings]:r.VoxGlint.WeatherBackend={8}'
    $launch = $launch -f $projectFile, $common, $run, $Port, $log, $profile, $quality, $adapter, $requested
    $viewer = Start-Process -FilePath $editor -ArgumentList $launch -WorkingDirectory $projectDirectory -WindowStyle Hidden -PassThru
    try {
        $deadline = [DateTime]::UtcNow.AddMinutes(3)
        while (!(Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $Port -OwningProcess $viewer.Id -State Listen -ErrorAction SilentlyContinue)) {
            if ($viewer.HasExited -or [DateTime]::UtcNow -ge $deadline) { throw "UE listener failed. See $log." }
            Start-Sleep -Milliseconds 400
        }
        & $python -B $replay $run --port $Port --mode $name | Tee-Object -FilePath (Join-Path $run 'results.txt')
        if ($LASTEXITCODE -ne 0) { throw "UDW replay failed in $name mode. See $run." }
    } finally {
        if (!$viewer.HasExited) { Stop-Process -InputObject $viewer }
    }
    $Port++
}
