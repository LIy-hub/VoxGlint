# Host-only checks. No Unreal, Gradle, game launch or GPU timing.
[CmdletBinding()]
param([string] $Compiler = "cl.exe", [string] $RevisionGridSource)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$check = Join-Path $root ('.habitat-check-' + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $check | Out-Null
Push-Location $root
try {
    $core = 'fabric-bridge/src/core/java/dev/minecraftue/bridge'
    $contract = 'fabric-bridge/src/coreContract/java/dev/minecraftue/bridge/WaterHabitatContract.java'
    $grid = if ($RevisionGridSource) { $RevisionGridSource } else { "$core/WaterGridColumn.java" }
    $mode = if ($RevisionGridSource) { "linked" } else { "legacy" }
    & javac -proc:none -d $check "$core/BridgeWire.java" $grid "$core/WaterHabitatCodec.java" $contract
    if ($LASTEXITCODE) { throw "Java compilation failed" }
    $fixture = Join-Path $check 'fixture.bin'
    & java -cp $check dev.minecraftue.bridge.WaterHabitatContract $fixture $mode
    if ($LASTEXITCODE) { throw "Java wire validation failed" }
    $exe = Join-Path $check 'habitat.exe'
    $obj = Join-Path $check 'habitat.obj'
    $src = Join-Path $PSScriptRoot 'FluidHabitatContract.cpp'
    if ($Compiler -eq 'cl.exe') {
        & $Compiler /nologo /std:c++20 /EHsc /W4 /WX /permissive- /Od "/Fo:$obj" "/Fe:$exe" $src
    } else {
        & $Compiler -std=c++20 -Wall -Wextra -Werror $src -o $exe
    }
    if ($LASTEXITCODE) { throw "C++ compilation failed" }
    & $exe $fixture
    if ($LASTEXITCODE) { throw "C++ habitat contract failed" }
    & python -B -c "import pathlib,ast; ast.parse(pathlib.Path('ue-renderer/Scripts/mc_fluid_habitat.py').read_text(encoding='utf8'))"
    if ($LASTEXITCODE) { throw "Material script syntax check failed" }
    & python -B ue-renderer/Scripts/run_fluid_habitat.py --self-test
    if ($LASTEXITCODE) { throw "Invalid habitat replay parser or stage plan" }
} finally {
    Pop-Location
    if ((Split-Path -Parent $check) -eq $root -and (Split-Path -Leaf $check) -match '^\.habitat-check-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $check -Recurse -Force
    }
}
