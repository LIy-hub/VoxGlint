#requires -Version 7.0
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$plan = Join-Path $PSScriptRoot 'Get-ReleasePlan.ps1'
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$temp = [IO.Path]::GetTempPath()
$fixture = (New-Item -ItemType Directory -Path (Join-Path $temp ("voxglint-release-" + [guid]::NewGuid().ToString('N')))).FullName

function Assert-ReleaseRejected([scriptblock]$Action, [string]$Reason) {
    try { $null = & $Action } catch {
        if ($_.Exception.Message -notmatch $Reason) { throw }
        return
    }
    throw "Invalid plan accepted: $Reason"
}

try {
    foreach ($relative in 'fabric-bridge\src\core\java\dev\minecraftue\bridge\BridgeWire.java',
            'ue-renderer\Source\MinecraftUEViewer\Private\BridgeWire.h', 'ue-renderer\Scripts\bridge_v27_replay.py',
            'ue-renderer\Scripts\Test-BridgeQualityPersistence.ps1') {
        $file = Join-Path $fixture $relative
        $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $file)
        Copy-Item -LiteralPath (Join-Path $source $relative) -Destination $file
    }
    $resource = Join-Path $fixture 'fabric-bridge\src\main\resources\assets\minecraft_ue_bridge\renderer-release.properties'
    $ini = Join-Path $fixture 'ue-renderer\Config\DefaultGame.ini'
    $gradle = Join-Path $fixture 'fabric-bridge\gradle.properties'
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $ini), (Split-Path -Parent $resource)
    $protocol = [int]((Get-Content -Raw -LiteralPath (Join-Path $source 'fabric-bridge\gradle.properties') | ConvertFrom-StringData).bridge_protocol)
    'version=${version}','protocol=${bridgeProtocol}' | Set-Content -LiteralPath $resource
    'ProjectVersion=1.2.4' | Set-Content -LiteralPath $ini
    'mod_version=1.2.4', "bridge_protocol=$protocol" | Set-Content -LiteralPath $gradle
    $fresh = & $plan -SourceRoot $fixture -ExpectedVersion '1.2.4'
    if ($fresh.RendererVersion -ne '1.2.4' -or $fresh.Reuse) { throw 'Incorrect default release plan' }
    Assert-ReleaseRejected { & $plan -SourceRoot $fixture -ExpectedVersion '1.2.3' } 'version mismatch'
    'ProjectVersion=1.2.3' | Set-Content -LiteralPath $ini
    Assert-ReleaseRejected { & $plan -SourceRoot $fixture } 'version mismatch'
    'ProjectVersion=1.2.4' | Set-Content -LiteralPath $ini
    'mod_version=1.2.4', "bridge_protocol=$($protocol+1)" | Set-Content -LiteralPath $gradle
    Assert-ReleaseRejected { & $plan -SourceRoot $fixture } 'Protocol mismatch'
    'mod_version=1.2.4', "bridge_protocol=$protocol" | Set-Content -LiteralPath $gradle

    $previous = (New-Item -ItemType Directory -Path (Join-Path $fixture 'Previous candidate')).FullName
    $archive = 'VoxGlint-Renderer-v1.2.3-Windows-x64.zip'
    $symbols = 'symbols/VoxGlint-Renderer-v1.2.3-Windows-x64-symbols.zip'
    $null = New-Item -ItemType Directory -Path (Join-Path $previous 'symbols')
    Set-Content -LiteralPath (Join-Path $previous $symbols) -Value 'fixture for hash check'
    $manifest = [Text.Encoding]::ASCII.GetBytes("schema=1" + [char]10 + "version=1.2.3")
    $zip = [IO.Compression.ZipFile]::Open((Join-Path $previous $archive), 'Create')
    try {
        $stream = $zip.CreateEntry('minecraftue-renderer/voxglint-renderer-manifest.properties').Open()
        try { $stream.Write($manifest, 0, $manifest.Length) } finally { $stream.Dispose() }
    } finally { $zip.Dispose() }
    $digest = (Get-FileHash -InputStream ([IO.MemoryStream]::new($manifest)) -Algorithm SHA256).Hash.ToLowerInvariant()
    $artifacts = foreach ($name in $archive, $symbols) {
        $file = Get-Item -LiteralPath (Join-Path $previous $name)
        @{ file = $name; bytes = $file.Length; sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash }
    }
    @{ version = '1.2.3'; protocol = $protocol; commit = 'a' * 40; cookedProjectPackages = 1; artifacts = $artifacts } |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $previous 'build-metadata.json')
    foreach ($name in 'shipping-hardware','shipping-software','minecraft-shipping-smoke') {
        $dir = New-Item -ItemType Directory -Path (Join-Path $previous "logs\$name")
        $result = @{ protocol = $protocol; gracefulExitCodes = @(0,0) }
        if ($name -eq 'minecraft-shipping-smoke') {
            $result = @{}
            foreach ($phase in 'graceful-exit','unexpected-disconnect','startup-title') { $result[$phase] = @{ minecraftExitCode = 0 } }
        }
        $result | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dir.FullName 'results.json')
    }
    $reuse = { & $plan -SourceRoot $fixture -ReuseRendererFrom $previous }
    Assert-ReleaseRejected $reuse 'exact, different rendererVersion'
    'rendererVersion=1.2.3' | Add-Content -LiteralPath $resource
    Assert-ReleaseRejected $reuse 'exact, different rendererVersion'
    "manifestSha256=$digest" | Add-Content -LiteralPath $resource
    Assert-ReleaseRejected { & $plan -SourceRoot $fixture } 'requires -ReuseRendererFrom'
    $paired = & $reuse
    if ($paired.RendererVersion -ne '1.2.3' -or $paired.Reuse.ManifestSha256 -ne $digest) { throw 'Incorrect pairing' }
    Add-Content -LiteralPath (Join-Path $previous $symbols) -Value 'changed'
    Assert-ReleaseRejected $reuse 'recorded digest or length'
    'Release plan OK (versions, protocol, Shipping interface, exact renderer pairing, artifact checks)'
} finally {
    $resolved = (Resolve-Path -LiteralPath $fixture).Path
    if ($resolved -eq $fixture -and (Split-Path -Leaf $resolved) -match '^voxglint-release-[a-f0-9]{32}$' -and
        [IO.Path]::GetRelativePath($temp, $resolved) -eq (Split-Path -Leaf $resolved)) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
