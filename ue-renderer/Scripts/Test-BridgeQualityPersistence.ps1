param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$RendererExe,
    [string]$EngineRoot,
    [string]$Python = 'python',
    [switch]$ExpectPollution,
    [switch]$Software,
    [switch]$StandardWindow,
    [switch]$RequireVendorRuntimes,
    [switch]$ExpectVendorRendering
)
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot '..\..\tools\release\smoke_shipping.py'
$arguments = @($script, '--output', $OutputDirectory)
if ($RendererExe) {
    $arguments += @('--executable', $RendererExe)
} elseif ($EngineRoot) {
    $arguments += @('--executable', (Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'),
        '--project', (Join-Path $PSScriptRoot '..\MinecraftUEViewer.uproject'))
} else {
    throw 'Specify either -RendererExe or -EngineRoot.'
}
if ($Software) { $arguments += '--software' }
if ($StandardWindow) { $arguments += '--standard-window' }
if ($RequireVendorRuntimes) { $arguments += '--require-vendor-runtimes' }
if ($ExpectVendorRendering) { $arguments += '--expect-vendor-rendering' }
if ($ExpectPollution) { $arguments += '--expect-pollution' }
& $Python @arguments
if ($LASTEXITCODE -ne 0) { throw "Quality persistence and renderer smoke failed ($LASTEXITCODE)." }
