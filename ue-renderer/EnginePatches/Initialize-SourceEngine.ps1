# Shared by the Windows launcher, package, test and release entry points.
$script:VoxGlintPatchDirectory = $PSScriptRoot

function Resolve-VoxGlintEngine([string]$Root) {
    if ($Root) {
        $candidates = @($Root)
    } else {
        $folder = 'UnrealEngine-5.8.4-release'
        $candidates = @(
            (Join-Path $script:VoxGlintPatchDirectory "..\..\..\$folder")
            (Join-Path $HOME "Downloads\$folder")
            "D:\$folder"
            "C:\$folder"
            if ($env:ProgramData) {
                $manifest = Join-Path $env:ProgramData 'Epic\UnrealEngineLauncher\LauncherInstalled.dat'
                if (Test-Path -LiteralPath $manifest -PathType Leaf) {
                    try {
                        (Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json -ErrorAction Stop).InstallationList |
                            Where-Object AppName -EQ 'UE_5.8' | ForEach-Object { $_.InstallLocation }
                    } catch { Write-Warning "Cannot read UE install locations in $manifest" }
                }
            }
            if ($env:ProgramFiles) { Join-Path $env:ProgramFiles 'Epic Games\UE_5.8' }
        )
    }
    $installed = $null
    foreach ($path in $candidates) {
        if (!$path -or !(Test-Path -LiteralPath $path -PathType Container -ErrorAction SilentlyContinue)) { continue }
        if (!(Test-Path -LiteralPath (Join-Path $path 'Engine\Build\BatchFiles\Build.bat') -PathType Leaf)) { continue }
        $resolved = (Resolve-Path -LiteralPath $path).Path
        if (!(Test-VoxGlintInstalledEngine $resolved)) {
            Write-Host "VoxGlint: using source engine at $resolved"
            return $resolved
        }
        if (!$installed) { $installed = $resolved }
    }
    if ($installed) {
        Write-Warning "VoxGlint: using installed engine at $installed. Skipping source patches (native colored transmission, distributed Rect Lights and Lumen optimizations). Voxel GI requires the private GI hook. Set UE_ROOT or -EngineRoot to UE 5.8.4 source for full support."
        return $installed
    }
    throw "Cannot find a UE 5.8.4 source tree or UE 5.8 installed build. Set UE_ROOT to the directory containing Engine or pass -EngineRoot. Requested path: $Root"
}

function Test-VoxGlintInstalledEngine([string]$Root) {
    Test-Path -LiteralPath (Join-Path $Root 'Engine\Build\InstalledBuild.txt') -PathType Leaf
}

function Get-VoxGlintGitBash {
    foreach ($git in (Get-Command git.exe -CommandType Application -All -ErrorAction Stop)) {
        $root = Split-Path (Split-Path $git.Source)
        foreach ($base in @($root, (Split-Path $root))) {
            if (!$base) { continue }
            $bash = Join-Path $base 'bin\bash.exe'
            if (Test-Path -LiteralPath $bash -PathType Leaf) { return $bash }
        }
    }
    throw 'Git for Windows with Bash required. No matching bin\bash.exe found.'
}

function Initialize-VoxGlintEngine([string]$Root, [string]$Project, [switch]$Packaging) {
    $builder = Join-Path $Root 'Engine\Build\BatchFiles\Build.bat'
    if (!(Test-VoxGlintInstalledEngine $Root)) {
        $bash = Get-VoxGlintGitBash
        & $bash --noprofile --norc ($script:VoxGlintPatchDirectory.Replace('\','/') + '/Apply.sh') ($Root.Replace('\','/'))
        if ($LASTEXITCODE -ne 0) { throw 'Engine patch check failed. No build was started.' }

        # Fetch missing dependencies without installing Git hooks or registering an engine.
        if (!(Test-Path -LiteralPath (Join-Path $Root 'Engine\Binaries\Win64\UnrealEditor.exe')) -and
            !(Test-Path -LiteralPath (Join-Path $Root '.uedependencies'))) {
            Push-Location -LiteralPath $Root
            try {
                & '.\Engine\Binaries\DotNET\GitDependencies\win-x64\GitDependencies.exe' --prompt
                if ($LASTEXITCODE -ne 0) { throw 'UE dependency setup failed.' }
            } finally { Pop-Location }
        }

        # Existing executables can predate the patch. Let UBT decide what is stale.
        $targets = @('ShaderCompileWorker', 'UnrealEditor')
        if ($Packaging) { $targets += 'UnrealPak' }
        foreach ($target in $targets) {
            & $builder $target Win64 Development -WaitMutex -NoHotReload -NoHotReloadFromIDE
            if ($LASTEXITCODE -ne 0) { throw "Failed to build $target." }
        }
    }
    & $builder MinecraftUEViewerEditor Win64 Development "-Project=$Project" -WaitMutex -NoHotReload -NoHotReloadFromIDE -NoLiveCoding
    if ($LASTEXITCODE -ne 0) { throw 'MinecraftUEViewerEditor build failed.' }
}
