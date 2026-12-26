param(
    [string]$EngineRoot = $env:UE_ROOT,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'dist\minecraftue-renderer'),
    [switch]$ArchiveSymbols,
    [string]$SymbolsArchivePath,
    [switch]$SkipBuildCook,
    [switch]$IncludeVendorUpscalers,
    [ValidateSet('DLSS', 'FSR', 'XeSS')]
    [string[]]$IncludeUpscalers
)

$ErrorActionPreference = 'Stop'
$projectDirectory = Join-Path $PSScriptRoot 'ue-renderer'
$project = Join-Path $projectDirectory 'MinecraftUEViewer.uproject'
$shippingExe = 'MinecraftUEViewer\Binaries\Win64\MinecraftUEViewer-Win64-Shipping.exe'
$buildExe = Join-Path $projectDirectory 'Binaries\Win64\MinecraftUEViewer-Win64-Shipping.exe'
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)

function Get-RendererSha256([string]$Path) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($Path)
        try {
            $digest = $algorithm.ComputeHash($stream)
            return [BitConverter]::ToString($digest).Replace('-', '').ToLowerInvariant()
        } finally {
            $stream.Dispose()
        }
    } finally {
        $algorithm.Dispose()
    }
}

function Write-RendererSymbolsArchive([string]$Executable, [string]$Archive) {
    $pdb = [IO.Path]::ChangeExtension($Executable, '.pdb')
    if (-not (Test-Path -LiteralPath $Executable -PathType Leaf) -or
        -not (Test-Path -LiteralPath $pdb -PathType Leaf)) {
        throw "Shipping executable and PDB must be present together in $([IO.Path]::GetDirectoryName($Executable))."
    }

    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $parent = Split-Path -Parent $Archive
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
    $temporary = Join-Path $parent ".renderer-symbols-$([Guid]::NewGuid().ToString('N')).tmp"
    try {
        $zip = [IO.Compression.ZipFile]::Open($temporary, [IO.Compression.ZipArchiveMode]::Create)
        try {
            $pdbEntry = [IO.Path]::ChangeExtension($shippingExe, '.pdb').Replace('\', '/')
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $pdb, $pdbEntry, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
            $digest = Get-RendererSha256 -Path $Executable
            $writer = [IO.StreamWriter]::new($zip.CreateEntry('shipping-executable.sha256').Open())
            try {
                $writer.WriteLine("$digest  $($shippingExe.Replace('\', '/'))")
            } finally {
                $writer.Dispose()
            }
        } finally {
            $zip.Dispose()
        }
        [IO.File]::Move($temporary, $Archive)
    } finally {
        if (Test-Path -LiteralPath $temporary -PathType Leaf) {
            [IO.File]::Delete($temporary)
        }
    }
    Write-Host "Private Shipping symbols archived: $Archive"
}

if (-not $ArchiveSymbols -and ($SkipBuildCook -or $SymbolsArchivePath)) {
    throw '-SkipBuildCook and -SymbolsArchivePath require -ArchiveSymbols.'
}
if ($IncludeVendorUpscalers -and $PSBoundParameters.ContainsKey('IncludeUpscalers')) {
    throw 'Use -IncludeVendorUpscalers or -IncludeUpscalers.'
}
if ($ArchiveSymbols) {
    if (-not $SymbolsArchivePath) {
        $gameConfig = Join-Path $projectDirectory 'Config\DefaultGame.ini'
        $version = Select-String -LiteralPath $gameConfig -Pattern '^ProjectVersion=(\d+\.\d+\.\d+)$'
        if (@($version).Count -ne 1) {
            throw "Expected a single ProjectVersion in $gameConfig"
        }
        $SymbolsArchivePath = Join-Path (Split-Path -Parent $output) "Renderer-$($version.Matches[0].Groups[1].Value)-symbols.zip"
    }
    $symbols = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($SymbolsArchivePath)
    $outputPrefix = $output.TrimEnd('\', '/') + '\'
    if ([IO.Path]::GetExtension($symbols) -ine '.zip' -or $symbols -ieq $output -or
        $symbols.StartsWith($outputPrefix, [StringComparison]::OrdinalIgnoreCase) -or
        (Test-Path -LiteralPath $symbols)) {
        throw "Choose a new .zip path outside the Shipping output directory for -SymbolsArchivePath: $symbols"
    }
    if ($SkipBuildCook) {
        Write-RendererSymbolsArchive -Executable $buildExe -Archive $symbols
        return
    }
}

. (Join-Path $PSScriptRoot 'ue-renderer\EnginePatches\Initialize-SourceEngine.ps1')
$EngineRoot = Resolve-VoxGlintEngine $EngineRoot
$uat = Join-Path $EngineRoot 'Engine\Build\BatchFiles\RunUAT.bat'
$engineLicenses = Join-Path $EngineRoot 'Engine\Source\ThirdParty\Licenses'
if (-not (Test-Path -LiteralPath $uat -PathType Leaf)) {
    throw "RunUAT.bat not found: $uat"
}
if (-not (Test-Path -LiteralPath $engineLicenses -PathType Container)) {
    throw "Unreal Engine third-party notices not found: $engineLicenses"
}
$engineLicenseFiles = @(Get-ChildItem -LiteralPath $engineLicenses -File)
if (-not $engineLicenseFiles) {
    throw "Unreal Engine third-party notices directory is empty: $engineLicenses"
}
if (Test-Path -LiteralPath $output) {
    throw "Output already exists. Choose another -OutputDirectory: $output"
}

$releaseTools = Join-Path $PSScriptRoot 'tools\release'
$catalogPath = Join-Path $releaseTools 'upscaler_runtime.json'
$catalog = Get-Content -LiteralPath $catalogPath -Raw | ConvertFrom-Json
$vendorSources = Join-Path $projectDirectory 'Plugins\Upscalers'
$vendorStageRoot = 'MinecraftUEViewer/Plugins/Upscalers'
if ($IncludeVendorUpscalers) {
    $IncludeUpscalers = @($catalog.name)
}
$selectedVendors = @($catalog | Where-Object { $_.name -in $IncludeUpscalers })
$selectedPlugins = @($selectedVendors | ForEach-Object { $_.plugins })
$approvedVendorBinaries = @{}
$allowedVendorDescriptors = @{}
foreach ($plugin in $selectedPlugins) {
    $pluginRoot = Join-Path $vendorSources $plugin.name
    $descriptor = Join-Path $pluginRoot "$($plugin.name).uplugin"
    if (-not (Test-Path -LiteralPath $descriptor -PathType Leaf) -or
        (Get-Content -LiteralPath $descriptor -Raw | ConvertFrom-Json).VersionName -cne $plugin.version) {
        throw "Expected $($plugin.name) version $($plugin.version) in $pluginRoot"
    }
    $allowedVendorDescriptors["$vendorStageRoot/$($plugin.name)/$($plugin.name).uplugin"] =
        Get-RendererSha256 -Path $descriptor
    foreach ($binary in $plugin.binaries) {
        $source = Join-Path $pluginRoot $binary.path
        if ($binary.source) { $source = Join-Path $pluginRoot $binary.source }
        if (-not (Test-Path -LiteralPath $source -PathType Leaf) -or
            (Get-RendererSha256 -Path $source) -cne $binary.sha256) {
            throw "Missing or changed $($plugin.name) runtime: $source"
        }
        $approvedVendorBinaries["$vendorStageRoot/$($plugin.name)/$($binary.path)"] = $binary.sha256
    }
}

$noticesToCopy = @{}
if ('DLSS' -in $IncludeUpscalers) {
    $noticesToCopy['licenses/nvidia/NVIDIA-RTX-SDK-LICENSE.txt'] =
        Join-Path $vendorSources 'DLSS\Source\ThirdParty\NGX\LICENSE.txt'
    $noticesToCopy['licenses/nvidia/Streamline-v2.14.16-license.txt'] =
        Join-Path $releaseTools 'licenses\Streamline-v2.14.16-license.txt'
}
if ('FSR' -in $IncludeUpscalers) {
    $noticesToCopy['licenses/amd/FidelityFX-SDK-license.md'] =
        Join-Path $vendorSources 'FSR\Source\fidelityfx-sdk\Kits\FidelityFX\docs\license.md'
    $fsrLicenseSource = Join-Path $vendorSources 'FSR\Source\FFXD3D12\FFXD3D12.Build.cs'
    $pluginSource = Get-Content -LiteralPath $fsrLicenseSource -Raw
    $fsrPluginLicense = (($pluginSource -split '(?:\r?\n){2}using ', 2)[0] -replace '(?m)^// ?', '')
    if ($fsrPluginLicense -notmatch 'Permission is hereby granted' -or $fsrPluginLicense -match '(?m)^using ') {
        throw "Could not read the FSR plugin's MIT notice: $fsrLicenseSource"
    }
}
if ('XeSS' -in $IncludeUpscalers) {
    foreach ($name in @('LICENSE.txt', 'xess-sdk-license.txt', 'xess-sdk-third-party-programs.txt')) {
        $noticesToCopy["licenses/intel/$name"] = Join-Path $vendorSources "XeSS\Licenses\$name"
    }
}
foreach ($noticeSource in $noticesToCopy.Values) {
    if (-not (Test-Path -LiteralPath $noticeSource -PathType Leaf) -or
        (Get-Item -LiteralPath $noticeSource).Length -eq 0) {
        throw "Missing vendor notice: $noticeSource"
    }
}

$parent = Split-Path -Parent $output
New-Item -ItemType Directory -Path $parent -Force | Out-Null
$staging = Join-Path $parent ".ue-stage-$([Guid]::NewGuid().ToString('N'))"
$uatArguments = @('BuildCookRun', "-project=$project", '-target=MinecraftUEViewer', '-platform=Win64',
    '-clientconfig=Shipping', '-build', '-cook', '-stage', '-package', '-pak', '-iostore', '-compressed',
    '-nodebuginfo', '-SkipCookingEditorContent', '-nop4', '-unattended', '-utf8output',
    '-UbtArgs=-WaitMutex', "-stagingdirectory=$staging")
$originalDescriptor = [IO.File]::ReadAllBytes($project)
$projectSettings = Get-Content -LiteralPath $project -Raw | ConvertFrom-Json
$vendorPluginNames = @(($catalog | ForEach-Object { $_.plugins }).name)
$pluginReferences = @($projectSettings.Plugins | Where-Object { $_.Name -in $vendorPluginNames })
$missingReferences = @($selectedPlugins | Where-Object { $_.name -notin $pluginReferences.Name })
if ($missingReferences.Count) {
    throw "Missing project plugin references: $($missingReferences.name -join ', ')"
}
if ($selectedPlugins) {
    & (Join-Path $projectDirectory 'Scripts\Prepare-FrameGenerationPlugins.ps1') -SelectedPlugins $selectedPlugins.name
}
$changedDescriptor = $false
foreach ($reference in $pluginReferences) {
    $enabled = $reference.Name -in $selectedPlugins.name
    $changedDescriptor = $changedDescriptor -or ($reference.Enabled -ne $enabled)
    $reference.Enabled = $enabled
}
try {
    if ($changedDescriptor) {
        # The installed Engine's shared Shipping target requires project plugin references.
        $selectedDescriptor = ($projectSettings | ConvertTo-Json -Depth 32) + [Environment]::NewLine
        [IO.File]::WriteAllText($project, $selectedDescriptor, [Text.UTF8Encoding]::new($false))
    }
    $sourceEngine = !(Test-VoxGlintInstalledEngine $EngineRoot)
    if ($sourceEngine) {
        Initialize-VoxGlintEngine $EngineRoot $project -Packaging
    }
    & (Join-Path $PSScriptRoot 'Prepare-RendererAssets.ps1') -EngineRoot $EngineRoot -SkipEditorBuild:$sourceEngine
    & $uat @uatArguments
    if ($LASTEXITCODE -ne 0) {
        throw "Unreal BuildCookRun failed with exit code $LASTEXITCODE. Staging: $staging"
    }
} finally {
    if ($changedDescriptor) {
        [IO.File]::WriteAllBytes($project, $originalDescriptor)
    }
}

if ($selectedPlugins) {
    $receiptPath = Join-Path $projectDirectory 'Binaries\Win64\MinecraftUEViewer-Win64-Shipping.target'
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
    $runtimeDependencies = @($receipt.RuntimeDependencies | ForEach-Object { $_.Path.Replace('\', '/') })
    $missingPlugins = @($selectedPlugins.name | Where-Object {
        ('$(ProjectDir)/Plugins/Upscalers/{0}/{0}.uplugin' -f $_) -notin $runtimeDependencies
    })
    if ($receipt.Configuration -ne 'Shipping' -or $missingPlugins.Count) {
        throw "Shipping receipt is missing enabled plugins: $($missingPlugins -join ', ')"
    }
    Write-Host "Win64 Shipping receipt enables: $($selectedPlugins.name -join ', ')"
}

$windows = Join-Path $staging 'Windows'
foreach ($executable in @('MinecraftUEViewer.exe', $shippingExe)) {
    if (-not (Test-Path -LiteralPath (Join-Path $windows $executable) -PathType Leaf)) {
        throw "Missing Shipping executable $executable in $windows"
    }
}
$containers = Join-Path $windows 'MinecraftUEViewer\Content\Paks'
$projectPak = Get-ChildItem -LiteralPath $containers -Filter 'MinecraftUEViewer-*.pak' -File | Select-Object -First 1
if (-not $projectPak -or $projectPak.Length -eq 0) {
    throw "Project .pak missing or empty: $containers"
}
foreach ($extension in @('.utoc', '.ucas')) {
    $container = Get-Item -LiteralPath ([IO.Path]::ChangeExtension($projectPak.FullName, $extension))
    if ($container.Length -eq 0) {
        throw "Empty IoStore container: $($container.FullName)"
    }
}

$foundVendorBinaries = @{}
$excludedDirectories = '(?i)(?:^|/)(?:DerivedDataCache|Intermediate|Saved|Developers|VoxGlintTest|UltraDynamicSky|UltraDynamicWeather)(?:/|$)'
$vendorNames = ($catalog | ForEach-Object { $_.plugins } | ForEach-Object { [regex]::Escape($_.name) }) -join '|'
$externalPlugins = "(?:^|/)(?:Upscalers|$vendorNames)(?:/|\.uplugin$)"
$externalRuntime = '(?i)^(nvngx_|sl\.|amd_fidelityfx_|libxess|libxell).*\.dll$'
$excludedExtensions = @('.pdb', '.map', '.ipdb', '.iobj', '.obj', '.exp', '.lib')
foreach ($file in Get-ChildItem -LiteralPath $windows -Recurse -Force -File) {
    $relative = $file.FullName.Substring($windows.Length + 1).Replace('\', '/')
    if ($relative -match $excludedDirectories -or $file.Extension -in $excludedExtensions -or
        $file.Name -match '^(?:vc_redist.*\.exe|GameInputRedist\.msi|UEPrereqSetup.*\.exe)$') {
        throw "Excluded from the Shipping renderer: $relative. Staging: $staging"
    }
    if ($relative -match $externalPlugins -or $file.Name -match $externalRuntime) {
        $expected = $approvedVendorBinaries[$relative]
        $descriptorDigest = $allowedVendorDescriptors[$relative]
        if ($descriptorDigest -and (Get-RendererSha256 -Path $file.FullName) -ceq $descriptorDigest) {
            continue
        }
        if (-not $expected -or $foundVendorBinaries.ContainsKey($relative) -or
            (Get-RendererSha256 -Path $file.FullName) -ne $expected) {
            throw "Unexpected or changed vendor runtime: $relative. Staging: $staging"
        }
        $foundVendorBinaries[$relative] = $true
    }
}
$missingVendorBinaries = @($approvedVendorBinaries.Keys | Where-Object { !$foundVendorBinaries.ContainsKey($_) })
if ($missingVendorBinaries) {
    throw "Selected vendor runtime binaries omitted by UAT: $($missingVendorBinaries -join ', '). Staging: $staging"
}

foreach ($notice in @('LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md')) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $notice) -Destination $windows
}
$runtimeTerms = Join-Path $PSScriptRoot 'docs\windows-runtime-terms.md'
Copy-Item -LiteralPath $runtimeTerms -Destination (Join-Path $windows 'WINDOWS-RUNTIME-TERMS.md')
$licenses = Join-Path $windows 'licenses'
$engineLicenseDestination = Join-Path $licenses 'unreal-engine'
New-Item -ItemType Directory -Path $engineLicenseDestination -Force | Out-Null
# The nested Marketplace and Studio license sets are for separate products.
Copy-Item -LiteralPath $engineLicenseFiles.FullName -Destination $engineLicenseDestination

foreach ($notice in $noticesToCopy.GetEnumerator()) {
    $destination = Join-Path $windows $notice.Key
    New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
    Copy-Item -LiteralPath $notice.Value -Destination $destination
}
if ('FSR' -in $IncludeUpscalers) {
    $amdLicenses = Join-Path $licenses 'amd'
    [IO.File]::WriteAllText((Join-Path $amdLicenses 'FSR-Unreal-Plugin-MIT.txt'), $fsrPluginLicense,
        [Text.UTF8Encoding]::new($false))
}

[IO.Directory]::Move($windows, $output)
if (-not (Get-ChildItem -LiteralPath $staging -Force | Select-Object -First 1)) {
    [IO.Directory]::Delete($staging)
}
Write-Host "Shipping renderer packaged: $output"

if ($ArchiveSymbols) {
    Write-RendererSymbolsArchive -Executable $buildExe -Archive $symbols
}
