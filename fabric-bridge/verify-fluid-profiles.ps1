param(
    [Parameter(Mandatory)][string] $GsonJar,
    [string] $JavaHome = $env:JAVA_HOME
)
$ErrorActionPreference = 'Stop'
$jar = (Resolve-Path -LiteralPath $GsonJar).Path
$javac = if ($JavaHome) { Join-Path $JavaHome 'bin/javac.exe' } else { 'javac.exe' }
$java = if ($JavaHome) { Join-Path $JavaHome 'bin/java.exe' } else { 'java.exe' }
$main = "$PSScriptRoot/src/main/java/dev/minecraftue/bridge"
$core = "$PSScriptRoot/src/core/java/dev/minecraftue/bridge"
$contract = "$PSScriptRoot/src/atlasContract/java/dev/minecraftue/bridge"
$data = "$PSScriptRoot/src/mc1.20.1/resources/assets/minecraft_ue_bridge/fluid-defaults.json"
$root = (Resolve-Path -LiteralPath $PSScriptRoot).Path
$out = (New-Item -ItemType Directory -Path (Join-Path $root ('.fluid-check-' + [guid]::NewGuid()))).FullName
try {
    & $javac --release 17 -encoding UTF-8 -proc:none -cp $jar -d $out "$core/BridgeWire.java" "$core/WaterGridColumn.java" "$main/FluidRuns.java" "$main/FluidProfileConfig.java" "$contract/FluidProfileWireContract.java"
    if ($LASTEXITCODE) { throw "javac failed ($LASTEXITCODE)" }
    & $java -cp "$out;$jar" dev.minecraftue.bridge.FluidProfileWireContract $data
    if ($LASTEXITCODE) { throw "contract failed ($LASTEXITCODE)" }
} finally {
    $target = (Resolve-Path -LiteralPath $out).Path
    if ((Split-Path -Parent $target) -eq $root -and (Split-Path -Leaf $target) -match '^\.fluid-check-[a-f0-9-]{36}$') {
        Remove-Item -LiteralPath $target -Recurse -Force
    }
}
