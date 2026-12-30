#requires -Version 7.0
[CmdletBinding()]
param(
    [string]$EngineRoot = $env:UE_ROOT,
    [string]$ReleaseRef = 'HEAD',
    [string]$ExpectedVersion,
    [string]$ReuseRendererFrom,
    [Parameter(Mandatory)][string]$WorkDirectory,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$Python = 'python',
    [Parameter(Mandatory)][string]$MinecraftInstallation,
    [Parameter(Mandatory)][string]$MinecraftProfile,
    [string]$MinecraftJava,
    [Parameter(Mandatory)][string]$TestSave,
    [switch]$Offline,
    [ValidatePattern('^\d+\.\d+(\.\d+)?$')][string]$MinecraftVersion
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$source = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (!$MinecraftVersion) {
    $MinecraftVersion = (Get-Content -LiteralPath (Join-Path $source 'fabric-bridge\gradle.properties') -Raw | ConvertFrom-StringData).minecraft_version
}
if (!(Test-Path -LiteralPath (Join-Path $source "fabric-bridge\targets\$MinecraftVersion\gradle.properties") -PathType Leaf)) {
    throw "Unsupported Minecraft version $MinecraftVersion"
}
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDirectory)
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)

foreach ($path in $work, $output) {
    if (Test-Path -LiteralPath $path) { throw "Choose a fresh output directory: $path" }
}

function Get-CleanReleaseCommit {
    $head = git -C $source rev-parse --verify HEAD
    if ($LASTEXITCODE -ne 0 -or !$head) { throw 'Could not resolve the checked-out source commit.' }
    $expected = git -C $source rev-parse --verify --end-of-options "$ReleaseRef^{commit}"
    if ($LASTEXITCODE -ne 0 -or $head -ne $expected) { throw "HEAD does not match release ref $ReleaseRef." }
    $changes = git -C $source status --porcelain --untracked-files=normal
    if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Release build requires a clean Git working copy.' }
    return $head
}
$commit = Get-CleanReleaseCommit
$plan = & (Join-Path $PSScriptRoot 'Get-ReleasePlan.ps1') -ExpectedVersion $ExpectedVersion -ReuseRendererFrom $ReuseRendererFrom
$version = $plan.Version
$rendererVersion = $plan.RendererVersion
$protocol = $plan.Protocol
if (!$plan.Reuse) {
    . (Join-Path $source 'ue-renderer\EnginePatches\Initialize-SourceEngine.ps1')
    $engine = Resolve-VoxGlintEngine $EngineRoot
    $projectSettings = Get-Content -LiteralPath (Join-Path $source 'ue-renderer\Config\DefaultGame.ini') -Raw
    $unrealPak = Join-Path $engine 'Engine\Binaries\Win64\UnrealPak.exe'
    # Package-Renderer builds UnrealPak on demand for a fresh source engine.
    if ((Test-VoxGlintInstalledEngine $engine) -and !(Test-Path -LiteralPath $unrealPak -PathType Leaf)) {
        throw "Missing UnrealPak: $unrealPak"
    }
}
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

    function Invoke-Logged([string]$Name, [string]$Executable, [string[]]$Arguments) {
        Write-Host "Running $Name"
        & $Executable @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $logs "$Name.log")
        if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE. Logs: $logs" }
    }

    $gradle = Join-Path $source 'fabric-bridge\gradlew.bat'
    $gradleOptions = @('--no-daemon', '--console=plain', "-Pminecraft_version=$MinecraftVersion")
    if ($Offline) { $gradleOptions += '--offline' }
    $symbolsPath = Join-Path $symbols "VoxGlint-Renderer-v$rendererVersion-Windows-x64-symbols.zip"
    $archive = Join-Path $candidate "VoxGlint-Renderer-v$rendererVersion-Windows-x64.zip"
    if ($plan.Reuse) {
        $previous = $plan.Reuse.Metadata
        Copy-Item -LiteralPath $plan.Reuse.Archive -Destination $archive
        Copy-Item -LiteralPath $plan.Reuse.Symbols -Destination $symbolsPath
        $engineVersion = $previous.unreal
        $rendererCommit = $previous.commit
        $packageCount = $previous.cookedProjectPackages
        $manifestSha256 = $plan.Reuse.ManifestSha256
    } else {
        $rendererCommit = $commit
        $engineVersion = Get-Content -LiteralPath (Join-Path $engine 'Engine\Build\Build.version') -Raw | ConvertFrom-Json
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
        if (!(Test-Path -LiteralPath $unrealPak -PathType Leaf)) { throw "Missing UnrealPak: $unrealPak" }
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

        Invoke-Logged 'renderer-archive' $Python @((Join-Path $PSScriptRoot 'package_renderer.py'), '--renderer', $renderer,
            '--output', $archive, '--version', $version, '--protocol', "$protocol",
            '--report', (Join-Path $logs 'renderer-archive.json'), '--upscalers', 'DLSS', 'FSR', 'XeSS')
        $packageCount = $expectedPackages.Count
        $manifestSha256 = (Get-Content -LiteralPath (Join-Path $logs 'renderer-archive.json') -Raw | ConvertFrom-Json).manifestSha256
    }

    # Bind the actual renderer manifest before building or testing any player JAR.
    # The reuse path already pins it in renderer-release.properties.
    if (!$plan.Reuse) {
        if ($manifestSha256 -cnotmatch '^[a-f0-9]{64}$') { throw 'Invalid renderer manifest digest.' }
        $gradleOptions += "-PbridgeRendererManifestSha256=$manifestSha256"
    }
    Push-Location -LiteralPath (Join-Path $source 'fabric-bridge')
    try {
        Invoke-Logged 'gradle-clean' $gradle ($gradleOptions + @('clean'))
        Invoke-Logged 'gradle-release' $gradle ($gradleOptions + @('build', 'apiJar', 'verifyNativeWeatherWorld'))
    } finally { Pop-Location }
    $suffix = if ($MinecraftVersion -eq '26.2') { '' } else { "-mc$MinecraftVersion" }
    $libs = Join-Path $source "fabric-bridge\build$suffix\libs"
    $jarName = "voxglint$suffix-$version.jar"
    $builtJar = Join-Path $libs $jarName
    if (!(Test-Path -LiteralPath $builtJar -PathType Leaf)) { throw "Release JAR missing: $builtJar" }
    Copy-Item -LiteralPath $builtJar -Destination $candidate

    $apiName = "voxglint$suffix-$version-api.jar"
    Copy-Item -LiteralPath (Join-Path $libs $apiName) -Destination $candidate
    $game = Join-Path $work 'clean-instance'
    Push-Location -LiteralPath (Join-Path $source 'fabric-bridge')
    try {
        Invoke-Logged 'renderer-offline-install' $gradle ($gradleOptions + @('verifyRendererInstall',
            "-PbridgeRendererArchive=$archive", "-PbridgeGameDirectory=$game"))
    } finally { Pop-Location }
    $shippingExe = Join-Path $game "voxglint-renderers\$rendererVersion\MinecraftUEViewer\Binaries\Win64\MinecraftUEViewer-Win64-Shipping.exe"
    $qualityTest = Join-Path $source 'ue-renderer\Scripts\Test-BridgeQualityPersistence.ps1'
    $testOptions = @('-NoProfile', '-NonInteractive', '-File', $qualityTest, '-RendererExe', $shippingExe,
        '-Python', $Python, '-StandardWindow', '-RequireVendorRuntimes')
    Invoke-Logged 'shipping-hardware' $pwsh ($testOptions + @('-ExpectVendorRendering',
        '-OutputDirectory', (Join-Path $logs 'shipping-hardware')))
    Invoke-Logged 'shipping-software' $pwsh ($testOptions + @('-OutputDirectory', (Join-Path $logs 'shipping-software'), '-Software'))

    $java = if ($MinecraftJava) { (Resolve-Path -LiteralPath $MinecraftJava).Path } else { Join-Path $env:JAVA_HOME 'bin\java.exe' }
    Invoke-Logged 'minecraft-shipping-smoke' $Python @((Join-Path $PSScriptRoot 'smoke_minecraft.py'),
        '--java', $java, '--minecraft', $MinecraftInstallation, '--profile', $MinecraftProfile,
        '--game', $game, '--jar', $builtJar, '--save', $TestSave, '--version', $rendererVersion,
        '--output', (Join-Path $logs 'minecraft-shipping-smoke'))

    if ((Get-CleanReleaseCommit) -ne $commit) { throw 'The source commit changed during the build.' }
    $metadata = foreach ($item in @(Get-Item -LiteralPath (Join-Path $candidate $jarName), (Join-Path $candidate $apiName), $archive, $symbolsPath)) {
        $relative = [IO.Path]::GetRelativePath($candidate, $item.FullName).Replace('\', '/')
        $digest = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($plan.Reuse -and $relative -like '*.zip') {
            $original = $previous.artifacts | Where-Object { $_.file -ceq $relative }
            if ($original.sha256 -ne $digest) { throw "Reused archive changed during staging: $relative" }
        }
        [pscustomobject]@{
            file = $relative
            bytes = $item.Length
            sha256 = $digest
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
        minecraftVersion = $MinecraftVersion
        protocol = $protocol
        commit = $commit
        unreal = $engineVersion
        finishedUtc = [DateTimeOffset]::UtcNow.ToString('o')
        startedUtc = $started.ToString('o')
        cookedProjectPackages = $packageCount
        rendererVersion = $rendererVersion
        rendererCommit = $rendererCommit
        rendererManifestSha256 = $manifestSha256
        rendererReused = [bool]$plan.Reuse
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
