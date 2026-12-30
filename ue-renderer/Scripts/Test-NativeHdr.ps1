param(
    [Parameter(Mandatory)][string]$Output,
    [ValidateSet("scRGB","HDR10","NoHDR","Disabled","Unsupported")][string]$Expected="scRGB",
    [string]$ShippingBinary,
    [string]$EngineRoot="D:\Program Files\Epic Games\UE_5.8",
    [ValidateRange(1024,65534)][int]$Port=58718,
    [ValidateSet("FSR","DLSS","XeSS")][string]$Backend="FSR",
    [switch]$ExitInSdr,
    [switch]$FrameGeneration,
    [switch]$DebugLayer
)
$ErrorActionPreference="Stop"
if ($FrameGeneration -and $Backend -ne "FSR") { throw "-FrameGeneration requires the FSR backend" }
$backendId=@{XeSS=1;FSR=2;DLSS=3}[$Backend]
$folder=(New-Item -ItemType Directory -Path $Output).FullName
$project=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "../MinecraftUEViewer.uproject")).Path
Set-Content -LiteralPath "$folder\quality.txt" -Value "Performance" -Encoding ascii
Set-Content -LiteralPath "$folder\minecraftue-graphics.txt" -Value @("exposureMode=0","localExposure=0","frameGenBackend=$backendId","frameGenMultiplier=0") -Encoding ascii
$probeArgs=@((Join-Path $PSScriptRoot "validate_native_hdr.py"),$folder,$Port,"--expected",$Expected,"--backend",$Backend)
if ($ExitInSdr) { $probeArgs+="--exit-in-sdr" }
if ($ShippingBinary) {
    $binary=(Resolve-Path -LiteralPath $ShippingBinary).Path
    $line=""
    $probeArgs+="--shipping"
} else {
    $binary=Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'
    $line='"{0}" -game -BridgeHdrCaptureExr -BridgeWaterP2CaptureDir="{1}" -LogCmds="LogD3D12RHI Verbose"' -f $project,$folder
}
if ($Expected -eq "Disabled") { $line+=' -nohdr' }
if ($Expected -eq "Unsupported") { $line+=' -RenderOffscreen' }
if ($DebugLayer) { $line+=' -d3ddebug' }
if ($FrameGeneration) { $probeArgs+='--fg' }
$line+=' -unattended -windowed -WinX=60 -WinY=80 -ResX=960 -ResY=540 -ForceRes -d3d12 -sm6 -NoSound -NoSplash -NoLiveCoding -NoCrashDialog -NoScreenMessages -NoPauseWhenUnfocused -BridgeQuality=Performance -BridgeTrace -BridgeQualityTrace -BridgeHideDebugPanel -BridgeNoHardwareRayTracing -noraytracing -ExecCmds="t.MaxFPS 30,r.VSync 0"'
$line+=' -BridgePort={0} -BridgeQualityFile="{1}/quality.txt" -AbsLog="{1}/renderer.log" -UserDir="{1}/profile"' -f $Port,$folder
$viewer=Start-Process -FilePath $binary -ArgumentList $line -WindowStyle Hidden -PassThru
try {
    $deadline=[DateTime]::UtcNow.AddMinutes(5)
    while (!(Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $Port -OwningProcess $viewer.Id -State Listen -ErrorAction SilentlyContinue)) {
        if ($viewer.HasExited -or [DateTime]::UtcNow -ge $deadline) { throw "Renderer did not listen. See $folder" }
        Start-Sleep -Milliseconds 500
    }
    & python @probeArgs
    if ($LASTEXITCODE -ne 0) { throw "HDR probe failed. See $folder" }
    if (!$viewer.WaitForExit(50000)) { throw "No orderly exit. See $folder" }
    if ($viewer.ExitCode -ne 0) { throw "Renderer exited with code $($viewer.ExitCode)" }
    if (Test-Path -LiteralPath "$folder\renderer.log") {
        $bad=Select-String -LiteralPath "$folder\renderer.log" -Pattern "Fatal error|Ensure condition failed|Assertion failed|unable to set color space|LogD3D12RHI: Error:|Failed to compile"
        if ($bad) { throw ($bad -join [Environment]::NewLine) }
    }
    if (!$ShippingBinary -and $Expected -eq "scRGB") {
        & python (Join-Path $PSScriptRoot "validate_hdr_calibration.py") "$folder\calibration.exr" --peak 400 --paper 160 --ui 120 --probe-hud |
            Tee-Object -FilePath "$folder\calibration.json"
        if ($LASTEXITCODE -ne 0) { throw "HDR EXR failed calibration" }
    }
    $configs = @(Get-ChildItem "$folder\profile" -Filter GameUserSettings.ini -File -Recurse)
    if (!$configs) { throw "No isolated GameUserSettings.ini saved after shutdown" }
    $configs | ForEach-Object {
        if (Select-String -LiteralPath $_.FullName -Pattern '^bUseHDRDisplayOutput=True') {
            throw "HDR setting leaked to the next instance in $($_.FullName)"
        }
    }
} finally {
    if (!$viewer.HasExited) { Stop-Process -InputObject $viewer }
}
