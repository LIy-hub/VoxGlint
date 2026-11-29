[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$EngineRoot,
    [Parameter(Mandatory)][string]$WorkDirectory,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$Python = 'python',
    [Parameter(Mandatory)][string]$MinecraftInstallation,
    [Parameter(Mandatory)][string]$MinecraftProfile,
    [Parameter(Mandatory)][string]$TestSave,
    [switch]$Offline
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$source = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$engine = (Resolve-Path -LiteralPath $EngineRoot).Path
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDirectory)
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)

foreach ($path in $work, $output) {
    if (Test-Path -LiteralPath $path) { throw "Choose a fresh output directory: $path" }
}

$commit = (git -C $source rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Could not resolve the checked-out source commit.' }
$releaseCommit = (git -C $source rev-parse --verify refs/heads/release/0.30.0).Trim()
if ($LASTEXITCODE -ne 0 -or $releaseCommit -ne $commit) { throw 'Check out the integrated release/0.30.0 commit.' }
if (git -C $source status --porcelain) { throw 'Release build requires a clean Git working copy.' }

$gradleProperties = Get-Content -LiteralPath (Join-Path $source 'fabric-bridge\gradle.properties') -Raw | ConvertFrom-StringData
$version = $gradleProperties.mod_version
$projectSettings = Get-Content -LiteralPath (Join-Path $source 'ue-renderer\Config\DefaultGame.ini') -Raw
$projectVersion = [regex]::Match($projectSettings, '(?m)^ProjectVersion=([\d.]+)\s*$').Groups[1].Value
$wire = Get-Content -LiteralPath (Join-Path $source 'fabric-bridge\src\main\java\dev\minecraftue\bridge\BridgeWire.java') -Raw
$protocol = [int][regex]::Match($wire, '\bVERSION\s*=\s*(\d+)').Groups[1].Value
if ($version -ne '0.30.0' -or $version -ne $projectVersion -or $protocol -ne 30) {
    throw "Unexpected versions in the release source (Fabric $version, UE $projectVersion, bridge $protocol)."
}
$unrealPak = Join-Path $engine 'Engine\Binaries\Win64\UnrealPak.exe'
if (!(Test-Path -LiteralPath $unrealPak -PathType Leaf)) { throw "Missing UnrealPak: $unrealPak" }
$pwsh = (Get-Process -Id $PID).Path

$lock = [Threading.Mutex]::new($false, 'Global\VoxGlintReleaseBuild')
$locked = $false
try {
    try { $locked = $lock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw 'Another VoxGlint release build holds the build mutex.' }
    $activeBuilds = @(Get-CimInstance Win32_Process -Filter (
        "Name='UnrealEditor.exe' OR Name='UnrealEditor-Cmd.exe' OR Name='UnrealBuildTool.exe' OR " +
        "Name='AutomationTool.exe' OR Name='ShaderCompileWorker.exe' OR Name='dotnet.exe' OR Name='java.exe'") |
        Where-Object {
            $_.Name -in @('UnrealEditor-Cmd.exe', 'UnrealBuildTool.exe', 'AutomationTool.exe', 'ShaderCompileWorker.exe') -or
            ($_.Name -eq 'UnrealEditor.exe' -and $_.CommandLine -match '(?i)(?:^|\s)-(?:run(?:=|\s+)(?:Cook|CookOnTheFly)|cook(?:onthefly)?)(?:\s|"|$)') -or
            ($_.Name -eq 'dotnet.exe' -and $_.CommandLine -match '(?i)UnrealBuildTool\.dll|AutomationTool\.dll') -or
            ($_.Name -eq 'java.exe' -and $_.CommandLine -match 'org\.gradle\.wrapper\.GradleWrapperMain')
        })
    if ($activeBuilds.Count -gt 0) {
        $buildPids = $activeBuilds.ProcessId -join ', '
        throw "An active UE or Gradle build prevents serial release execution (PIDs $buildPids)."
    }
    $null = New-Item -ItemType Directory -Path $work
    $logs = (New-Item -ItemType Directory -Path (Join-Path $work 'logs')).FullName
    $candidate = (New-Item -ItemType Directory -Path (Join-Path $work 'candidate')).FullName
    $symbols = (New-Item -ItemType Directory -Path (Join-Path $candidate 'symbols')).FullName
    $renderer = Join-Path $work 'renderer'
    $started = [DateTimeOffset]::UtcNow
    $engineVersion = Get-Content -LiteralPath (Join-Path $engine 'Engine\Build\Build.version') -Raw | ConvertFrom-Json

    function Invoke-Logged([string]$Name, [string]$Executable, [string[]]$Arguments) {
        Write-Host "Running $Name"
        & $Executable @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $logs "$Name.log")
        if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE. Logs: $logs" }
    }

    $gradle = Join-Path $source 'fabric-bridge\gradlew.bat'
    $gradleOptions = @('--no-daemon', '--console=plain')
    if ($Offline) { $gradleOptions += '--offline' }
    Push-Location -LiteralPath (Join-Path $source 'fabric-bridge')
    try {
        Invoke-Logged 'gradle-clean' $gradle ($gradleOptions + @('clean'))
        Invoke-Logged 'gradle-release' $gradle ($gradleOptions + @('build', 'verifyNativeWeatherWorld'))
    } finally { Pop-Location }
    $jarName = "voxglint-$version.jar"
    $builtJar = Join-Path $source "fabric-bridge\build\libs\$jarName"
    if (!(Test-Path -LiteralPath $builtJar -PathType Leaf)) { throw "Release JAR missing: $builtJar" }
    Copy-Item -LiteralPath $builtJar -Destination $candidate

    $symbolsPath = Join-Path $symbols "VoxGlint-Renderer-v$version-Windows-x64-symbols.zip"
    Invoke-Logged 'ue-build-cook-stage' $pwsh @('-NoProfile', '-NonInteractive', '-File',
        (Join-Path $source 'Package-Renderer.ps1'), '-EngineRoot', $engine, '-OutputDirectory', $renderer,
        '-ArchiveSymbols', '-SymbolsArchivePath', $symbolsPath, '-IncludeVendorUpscalers')
    if (!(Test-Path -LiteralPath $symbolsPath -PathType Leaf)) { throw 'Local PDB archive missing.' }

    $uatLog = Join-Path $logs 'ue-build-cook-stage.log'
    $diagnostics = @(Select-String -LiteralPath $uatLog -Pattern '\b(?:warning|error)\b|warnings?' |
        ForEach-Object { "$($_.LineNumber) $($_.Line)" })
    [IO.File]::WriteAllLines((Join-Path $logs 'ue-diagnostics.txt'), [string[]]$diagnostics)
    $assetErrors = @(Select-String -LiteralPath $uatLog -Pattern "(?i)(LogLinker|LogStreaming|LogMaterial|LogShaderCompilers|LogCook): (?:Warning|Error):.*(?:Can't find|failed to load|missing package|missing asset|default material will be used|failed to compile|does not exist|could not find)")
    if ($assetErrors.Count) { throw "Cook reported missing packages or material fallback. Inspect $uatLog" }
    $cookFailures = @(Select-String -LiteralPath $uatLog -Pattern '(?i)\bLogCook: Error:|\bFailure - [1-9][0-9]* error\(s\)')
    if ($cookFailures.Count) { throw "Cook reported errors. Inspect $uatLog" }

    $container = Join-Path $renderer 'MinecraftUEViewer\Content\Paks\MinecraftUEViewer-Windows.utoc'
    $cookInventory = Join-Path $logs 'cooked-assets.csv'
    Invoke-Logged 'iostore-inventory' $unrealPak @("-ListContainer=$container", "-CSV=$cookInventory", '-unattended')
    $cooked = Get-Content -Raw -LiteralPath $cookInventory
    $expectedPackages = @([regex]::Matches($projectSettings, '(?m)^\+MapsToCook=\(FilePath="([^"]+)"\)') |
        ForEach-Object { $_.Groups[1].Value })
    if ($expectedPackages.Count -eq 0) { throw 'Expected an explicit project Cook list.' }
    $rows = @(Import-Csv -LiteralPath $cookInventory)
    $packageNames = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $cookedFilenames = foreach ($row in $rows) {
        if ($row.PackageName) { $null = $packageNames.Add($row.PackageName.Trim()) }
        if ($row.Filename) { $row.Filename.Trim().Replace('\', '/') }
    }
    $missingCooked = @($expectedPackages | Where-Object {
        if ($packageNames.Contains($_)) { return $false }
        # An independent UnrealPak process may not have the project's mount points registered.
        $mount, $asset = $_.TrimStart('/') -split '/', 2
        $path = switch ($mount) {
            'Game' { "MinecraftUEViewer/Content/$asset" }
            'Engine' { "Engine/Content/$asset" }
            default { "Plugins/$mount/Content/$asset" }
        }
        -not ($cookedFilenames -match ('(?:^|/)' + [regex]::Escape($path) + '\.(?:uasset|umap)$'))
    })
    if ($missingCooked.Count) { throw "Cooked packages missing: $($missingCooked -join ', ')" }
    if ($cooked -match '(?i)/(VoxGlintTest|Developers|UltraDynamicSky|UltraDynamicWeather)/') {
        throw "Development or externally licensed assets found in $cookInventory"
    }

    $archiveName = "VoxGlint-Renderer-v$version-Windows-x64.zip"
    $archive = Join-Path $candidate $archiveName
    Invoke-Logged 'renderer-archive' $Python @((Join-Path $PSScriptRoot 'package_renderer.py'), '--renderer', $renderer,
        '--output', $archive, '--version', $version, '--protocol', "$protocol",
        '--report', (Join-Path $logs 'renderer-archive.json'), '--upscalers', 'DLSS', 'FSR', 'XeSS')

    $game = Join-Path $work 'clean-instance'
    Push-Location -LiteralPath (Join-Path $source 'fabric-bridge')
    try {
        Invoke-Logged 'renderer-offline-install' $gradle ($gradleOptions + @('verifyRendererInstall',
            "-PbridgeRendererArchive=$archive", "-PbridgeGameDirectory=$game"))
    } finally { Pop-Location }
    $shippingExe = Join-Path $game "voxglint-renderers\$version\MinecraftUEViewer\Binaries\Win64\MinecraftUEViewer-Win64-Shipping.exe"
    $qualityTest = Join-Path $source 'ue-renderer\Scripts\Test-BridgeQualityPersistence.ps1'
    $testOptions = @('-NoProfile', '-NonInteractive', '-File', $qualityTest, '-RendererExe', $shippingExe,
        '-Python', $Python, '-StandardWindow', '-RequireVendorRuntimes')
    Invoke-Logged 'shipping-hardware' $pwsh ($testOptions + @('-ExpectVendorRendering',
        '-OutputDirectory', (Join-Path $logs 'shipping-hardware')))
    Invoke-Logged 'shipping-software' $pwsh ($testOptions + @('-OutputDirectory', (Join-Path $logs 'shipping-software'), '-Software'))

    $java = Join-Path $env:JAVA_HOME 'bin\java.exe'
    Invoke-Logged 'minecraft-shipping-smoke' $Python @((Join-Path $PSScriptRoot 'smoke_minecraft.py'),
        '--java', $java, '--minecraft', $MinecraftInstallation, '--profile', $MinecraftProfile,
        '--game', $game, '--jar', $builtJar, '--save', $TestSave, '--version', $version,
        '--output', (Join-Path $logs 'minecraft-shipping-smoke'))

    $metadata = foreach ($item in @(Get-Item -LiteralPath (Join-Path $candidate $jarName), $archive, $symbolsPath)) {
        $relative = [IO.Path]::GetRelativePath($candidate, $item.FullName).Replace('\', '/')
        [pscustomobject]@{
            file = $relative
            bytes = $item.Length
            sha256 = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }
    ($metadata | Where-Object { $_.file -notlike 'symbols/*' } |
        ForEach-Object { "$($_.sha256)  $($_.file)" }) |
        Set-Content -LiteralPath (Join-Path $candidate 'SHA256SUMS.txt') -Encoding ascii
    ($metadata | Where-Object { $_.file -like 'symbols/*' } |
        ForEach-Object { "$($_.sha256)  $([IO.Path]::GetFileName($_.file))" }) |
        Set-Content -LiteralPath (Join-Path $symbols 'SHA256SUMS.txt') -Encoding ascii
    [pscustomobject]@{
        version = $version
        protocol = $protocol
        commit = $commit
        unreal = $engineVersion
        finishedUtc = [DateTimeOffset]::UtcNow.ToString('o')
        startedUtc = $started.ToString('o')
        cookedProjectPackages = $expectedPackages.Count
        vendorRuntimes = @('DLSS', 'Streamline', 'FSR 4.1.2', 'XeSS 3.2.1')
        acceptance = [ordered]@{
            qualityHardware = 'logs/shipping-hardware/results.json'
            qualitySoftware = 'logs/shipping-software/results.json'
            minecraft = 'logs/minecraft-shipping-smoke/results.json'
        }
        artifacts = @($metadata)
    } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $candidate 'build-metadata.json') -Encoding utf8

    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $output) -Force
    Copy-Item -LiteralPath $logs -Destination $candidate -Recurse
    [IO.Directory]::Move($candidate, $output)
    Write-Host "Local release staging completed: $output"
} finally {
    if ($locked) { $lock.ReleaseMutex() }
    $lock.Dispose()
}
