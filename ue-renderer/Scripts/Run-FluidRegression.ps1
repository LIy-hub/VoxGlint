param(
    [Parameter(Mandatory)][string]$Output,
    [string]$BaselineProject,
    [string]$CandidateProject,
    [ValidateSet('scenes','pairs','shipping','mixed')][string]$Suite='scenes',
    [string]$ShippingExe,
    [ValidateRange(24,40)][int]$MixedFrameLimit=40,
    [int[]]$Pairs=@(1,2,3,4,5),
    [int]$Port=39891
)
$ErrorActionPreference='Stop'
if ($Suite -eq 'pairs' -and !(Test-Path -LiteralPath $BaselineProject -PathType Leaf)) { throw 'Pass the original built editor project' }
if ($Suite -eq 'shipping' -and !(Test-Path -LiteralPath $ShippingExe -PathType Leaf)) { throw 'Supply the staged executable' }
$root=(New-Item -ItemType Directory -Path $Output -Force).FullName
function Wait-FluidTestDevice {
    $until=[DateTime]::UtcNow.AddMinutes(15)
    while (Get-Process -Name UnrealEditor,UnrealEditor-Cmd,MinecraftUEViewer-Win64-Shipping -ErrorAction SilentlyContinue) {
        if ([DateTime]::UtcNow -gt $until) { throw 'GPU still occupied by another renderer' }
        Start-Sleep -Seconds 5
    }
}
function Invoke-FluidTrial([string]$Label,[string]$Scenario,[int]$Seconds,[hashtable]$Options=@{}) {
    Wait-FluidTestDevice
    $path=Join-Path $root $Label
    if (Test-Path -LiteralPath $path) { throw "Use a fresh output directory for $Label" }
    # The submerged item visibility check uses a fixed screen-space ROI.
    $width,$height=if ($Scenario -eq 'submerged-items') {1536,864} else {2560,1440}
    $monitor=$null
    $cap=if ($Suite -eq 'mixed') {$MixedFrameLimit} else {24}
    try {
        if ($Seconds -gt 0 -and (Get-Command nvidia-smi -ErrorAction SilentlyContinue)) {
            $query='timestamp,temperature.gpu,clocks.gr,memory.used,utilization.gpu,power.draw'
            if ($Suite -eq 'mixed') {
                $query+=',clocks_event_reasons.sw_thermal_slowdown,clocks_event_reasons.hw_thermal_slowdown'
                $Options.Telemetry="$root/$Label-hardware.csv"
            }
            $monitor=Start-Process nvidia-smi -ArgumentList "--query-gpu=$query --format=csv,nounits -l 1" -RedirectStandardOutput "$root/$Label-hardware.csv" -WindowStyle Hidden -PassThru
        }
        & "$PSScriptRoot/Run-WaterP3Fixture.ps1" -Output $path -Port $Port -Scenario $Scenario -PerfSeconds $Seconds -FrameLimit $cap -Width $width -Height $height -RenderPercent 75 -ExtraCVars "t.MaxFPS $cap" @Options
    } finally {
        if ($monitor -and !$monitor.HasExited) { Stop-Process -InputObject $monitor }
    }
    $log=Join-Path $path 'renderer.log'
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern 'Rejected invalid Minecraft|Fatal error:|Failed to compile Material|Missing cached shadermap for cooked|Invalid shader map' -Quiet)) {
        throw "Renderer reported a failure in $log"
    }
    Start-Sleep -Seconds 3
}
if ($Suite -eq 'pairs') {
    foreach ($i in $Pairs) {
        $order=if ($i % 2) {'AB'} else {'BA'}
        foreach ($variant in $order.ToCharArray()) {
            $opt=@{}
            if ($variant -eq 'A') { $opt.ViewerProject=$BaselineProject }
            elseif ($CandidateProject) { $opt.ViewerProject=$CandidateProject }
            Invoke-FluidTrial "$variant$i" fluid-vanilla 106 $opt
        }
    }
    # Fixed 24 fps, discard 40 seconds including shot setup. Use 60 seconds after that.
    & python "$PSScriptRoot/report_fluid_pairs.py" $root --skip 960 --count 1440 --pairs @Pairs
    if ($LASTEXITCODE) { throw 'Control comparison failed' }
} elseif ($Suite -eq 'mixed') {
    Invoke-FluidTrial before fluid-vanilla 108
    foreach ($count in 1,10,100) {
        Invoke-FluidTrial "id$count" fluid-appearance 108 @{AppearanceCount=$count}
    }
    Invoke-FluidTrial after fluid-vanilla 108
    & python "$PSScriptRoot/report_fluid_pairs.py" $root --mixed
    if ($LASTEXITCODE) { throw 'Mixed scene comparison failed' }
} elseif ($Suite -eq 'shipping') {
    Invoke-FluidTrial shipped fluid-appearance 12 @{ShippingExe=$ShippingExe}
} else {
    Invoke-FluidTrial lifecycle fluid-lifecycle 0
    Invoke-FluidTrial no-extension fluid-vanilla 0 @{DisableFluidProfiles=$true}
    if (!(Select-String -Path "$root/no-extension/results.txt" -Pattern 'identity=False appearance=False' -Quiet)) { throw 'Rollback retained capabilities' }
    Invoke-FluidTrial motion motion 0
    Invoke-FluidTrial storm storm 0
    Invoke-FluidTrial entities entities 0
    Invoke-FluidTrial submerged submerged-items 0
    foreach ($fixture in 'glass-fall','stacked-water') {
        Wait-FluidTestDevice
        & "$PSScriptRoot/Run-WaterV26Fixture.ps1" -Name "v26-$fixture" -Output $root -Port $Port -Protocol 30 -DebugView 0 -Fixture $fixture
    }
    foreach ($fixture in 'flat','slope','dry','reflection-marked','stacked-water') {
        Wait-FluidTestDevice
        & "$PSScriptRoot/Run-WaterP2Fixture.ps1" -Output "$root/p2-$fixture" -Fixture $fixture -Port $Port -ExtraCVars 't.MaxFPS 24'
    }
}
