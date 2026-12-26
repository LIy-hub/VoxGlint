[CmdletBinding()]
param(
    [string]$ExpectedVersion,
    [string]$ReuseRendererFrom,
    [string]$SourceRoot = (Join-Path $PSScriptRoot '..\..')
)
$ErrorActionPreference = 'Stop'

function Get-ReleaseField([string]$RelativePath, [string]$Pattern) {
    $text = Get-Content -LiteralPath (Join-Path $SourceRoot $RelativePath) -Raw
    $fields = [regex]::Matches($text, $Pattern)
    if ($fields.Count -ne 1) { throw "Expected one $Pattern in $RelativePath" }
    return $fields[0].Groups[1].Value
}

$gradle = Get-Content -LiteralPath (Join-Path $SourceRoot 'fabric-bridge\gradle.properties') -Raw | ConvertFrom-StringData
$version = $gradle.mod_version
$ueVersion = Get-ReleaseField 'ue-renderer\Config\DefaultGame.ini' '(?m)^ProjectVersion=([\d.]+)\s*$'
$protocol = [int]$gradle.bridge_protocol
$javaProtocol = Get-ReleaseField 'fabric-bridge\src\core\java\dev\minecraftue\bridge\BridgeWire.java' '\bVERSION\s*=\s*(\d+);'
$nativeProtocol = Get-ReleaseField 'ue-renderer\Source\MinecraftUEViewer\Private\BridgeWire.h' '\bVersion\s*=\s*(\d+);'
$replayProtocol = Get-ReleaseField 'ue-renderer\Scripts\bridge_v27_replay.py' '(?m)^VERSION\s*=\s*(\d+)\s*$'
if (!$version -or $version -notmatch '^\d{1,8}\.\d{1,8}\.\d{1,8}$' -or
    ($ExpectedVersion -and $version -ne $ExpectedVersion) -or $version -ne $ueVersion) {
    throw "Release version mismatch (Gradle $version, UE $ueVersion, requested $ExpectedVersion)."
}
if ($protocol -le 0 -or $protocol -ne $javaProtocol -or $protocol -ne $nativeProtocol -or $protocol -ne $replayProtocol) {
    throw "Protocol mismatch (Gradle $protocol, Java $javaProtocol, UE $nativeProtocol, replay $replayProtocol)."
}
$quality = Get-Command -Name (Join-Path $SourceRoot 'ue-renderer\Scripts\Test-BridgeQualityPersistence.ps1')
foreach ($name in 'RendererExe','OutputDirectory','Python','StandardWindow','Software','RequireVendorRuntimes','ExpectVendorRendering') {
    if (!$quality.Parameters.ContainsKey($name)) { throw "Shipping test wrapper is missing -$name" }
}

$resource = 'fabric-bridge\src\main\resources\assets\minecraft_ue_bridge\renderer-release.properties'
$pair = Get-Content -LiteralPath (Join-Path $SourceRoot $resource) -Raw | ConvertFrom-StringData
if ($pair.version -cne '${version}' -or $pair.protocol -cne '${bridgeProtocol}') {
    throw "Keep the Gradle version and protocol placeholders in $resource"
}
$plan = [ordered]@{ Version = $version; Protocol = $protocol; RendererVersion = $version; Reuse = $null }
if (!$ReuseRendererFrom) {
    if ($pair.ContainsKey('rendererVersion') -or $pair.ContainsKey('manifestSha256')) {
        throw "A pinned renderer requires -ReuseRendererFrom. Remove both pins for a fresh build."
    }
    return [pscustomobject]$plan
}

# A previous local candidate is an input, never a substitute for the new pair's smoke tests.
$rendererVersion = $pair.rendererVersion
if (!$rendererVersion -or $rendererVersion -notmatch '^\d{1,8}\.\d{1,8}\.\d{1,8}$' -or
    $rendererVersion -eq $version -or !$pair.manifestSha256 -or $pair.manifestSha256 -cnotmatch '^[a-f0-9]{64}$') {
    throw 'Reuse requires an exact, different rendererVersion and manifestSha256 in renderer-release.properties.'
}
$previous = (Resolve-Path -LiteralPath $ReuseRendererFrom).Path
$metadata = Get-Content -LiteralPath (Join-Path $previous 'build-metadata.json') -Raw | ConvertFrom-Json
if ($metadata.version -ne $rendererVersion -or $protocol -ne $metadata.protocol -or
    !$metadata.commit -or $metadata.commit -notmatch '^[0-9a-f]{40}$' -or $metadata.cookedProjectPackages -lt 1 -or
    $metadata.rendererReused) {
    throw 'Previous renderer source, version, cook inventory or protocol is missing or incompatible.'
}
foreach ($test in 'shipping-hardware','shipping-software','minecraft-shipping-smoke') {
    $result = Get-Content -LiteralPath (Join-Path $previous "logs\$test\results.json") -Raw | ConvertFrom-Json
    if ($test -eq 'minecraft-shipping-smoke') {
        foreach ($phase in 'graceful-exit','unexpected-disconnect','startup-title') {
            if ($result.$phase.minecraftExitCode -ne 0) { throw "Missing successful Minecraft phase: $phase" }
        }
    } elseif ($result.protocol -ne $protocol -or ($result.gracefulExitCodes -join ',') -ne '0,0') {
        throw "Missing successful $test results"
    }
}
$archiveName = "VoxGlint-Renderer-v$rendererVersion-Windows-x64.zip"
$symbolName = "symbols/VoxGlint-Renderer-v$rendererVersion-Windows-x64-symbols.zip"
foreach ($name in $archiveName, $symbolName) {
    $file = Get-Item -LiteralPath (Join-Path $previous $name)
    $record = @($metadata.artifacts | Where-Object { $_.file -ceq $name })
    if ($record.Count -ne 1 -or $file.Length -ne $record[0].bytes -or
        (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ne $record[0].sha256) {
        throw "Previous artifact differs from its recorded digest or length: $name"
    }
}
$archive = Join-Path $previous $archiveName
$zip = [IO.Compression.ZipFile]::OpenRead($archive)
try {
    $entry = $zip.GetEntry('minecraftue-renderer/voxglint-renderer-manifest.properties')
    if (!$entry -or $entry.Length -gt 2MB) { throw 'Previous renderer ZIP has no valid manifest.' }
    $stream = $entry.Open()
    try { $digest = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash } finally { $stream.Dispose() }
    if ($digest -ne $pair.manifestSha256) { throw 'Previous renderer manifest differs from the pinned SHA-256.' }
} finally { $zip.Dispose() }
$plan.RendererVersion = $rendererVersion
$plan.Reuse = [pscustomobject]@{
    Archive = $archive
    Symbols = Join-Path $previous $symbolName
    Metadata = $metadata
    ManifestSha256 = $pair.manifestSha256
}
[pscustomobject]$plan
