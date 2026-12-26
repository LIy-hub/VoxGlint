param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory, ParameterSetName='Shipping')][string]$RendererExe,
    [Parameter(Mandatory, ParameterSetName='Editor')][string]$EngineRoot,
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
} else {
    $arguments += @('--executable', (Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe'),
        '--project', (Join-Path $PSScriptRoot '..\MinecraftUEViewer.uproject'))
}
if ($Software) { $arguments += '--software' }
if ($StandardWindow) { $arguments += '--standard-window' }
if ($RequireVendorRuntimes) { $arguments += '--require-vendor-runtimes' }
if ($ExpectVendorRendering) { $arguments += '--expect-vendor-rendering' }
if ($ExpectPollution) { $arguments += '--expect-pollution' }
& $Python @arguments
if ($LASTEXITCODE -ne 0) { throw "Quality persistence and renderer smoke failed ($LASTEXITCODE)." }
if (!(Test-Path -LiteralPath (Join-Path $OutputDirectory 'results.json') -PathType Leaf)) {
    throw 'Quality smoke did not produce results.json.'
}
