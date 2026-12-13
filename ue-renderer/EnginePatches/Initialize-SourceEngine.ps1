# Dot-sourced by the Windows launcher and packager. Keep stdout free for callers.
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
        )
    }
    foreach ($path in $candidates) {
        if (!(Test-Path -LiteralPath $path -PathType Container -ErrorAction SilentlyContinue)) { continue }
        if ((Test-Path -LiteralPath (Join-Path $path 'Engine\Build\BatchFiles\Build.bat') -PathType Leaf) -and
            !(Test-Path -LiteralPath (Join-Path $path 'Engine\Build\InstalledBuild.txt'))) {
            return (Resolve-Path -LiteralPath $path).Path
        }
    }
    throw 'UE 5.8.4 source required. Set UE_ROOT to the directory containing Engine or pass -EngineRoot.'
}

function Initialize-VoxGlintEngine([string]$Root, [string]$Project) {
    $git = (Get-Command git.exe -CommandType Application -ErrorAction Stop).Source
    $gitDir = Split-Path $git
    $bash = Join-Path (Split-Path $gitDir) 'bin\bash.exe'
    if (!(Test-Path -LiteralPath $bash)) {
        $bash = Join-Path (Split-Path (Split-Path $gitDir)) 'bin\bash.exe'
    }
    if (!(Test-Path -LiteralPath $bash)) { throw "Git for Windows with Bash required. Missing $bash" }
    & $bash --noprofile --norc ($script:VoxGlintPatchDirectory.Replace('\','/') + '/Apply.sh') ($Root.Replace('\','/')) | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'Engine patch check failed.' }

    # Fetch missing source dependencies without replacing Git hooks or registering an engine.
    if (!(Test-Path -LiteralPath (Join-Path $Root 'Engine\Binaries\Win64\UnrealEditor.exe') -ErrorAction SilentlyContinue) -and
        !(Test-Path -LiteralPath (Join-Path $Root '.uedependencies'))) {
        Push-Location -LiteralPath $Root
        try {
            & '.\Engine\Binaries\DotNET\GitDependencies\win-x64\GitDependencies.exe' --prompt
            if ($LASTEXITCODE -ne 0) { throw 'UE dependency setup failed.' }
        } finally { Pop-Location }
    }
    $builder = Join-Path $Root 'Engine\Build\BatchFiles\Build.bat'
    $bin = Join-Path $Root 'Engine\Binaries\Win64'
    foreach ($target in 'ShaderCompileWorker', 'UnrealEditor') {
        if (!(Test-Path -LiteralPath (Join-Path $bin "$target.exe") -PathType Leaf)) {
            & $builder $target Win64 Development -WaitMutex
            if ($LASTEXITCODE -ne 0) { throw "Failed to build $target." }
        }
    }
    # UBT checks timestamps and dependencies, including after an interrupted first build.
    & $builder MinecraftUEViewerEditor Win64 Development "-Project=$Project" -WaitMutex -NoHotReload -NoHotReloadFromIDE
    if ($LASTEXITCODE -ne 0) { throw 'MinecraftUEViewerEditor build failed.' }
}
