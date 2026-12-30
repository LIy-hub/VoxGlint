# Standalone CPU verification only. No Unreal build, world access or GPU dispatch.
[CmdletBinding()]
param(
    [string]$Dxc,
    [string]$Output = (Join-Path $PSScriptRoot '..\Intermediate\FallsStandalone')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$tests = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\Tests')).Path
$directory = New-Item -ItemType Directory -Force -Path $Output
if (-not $Dxc) {
    $bin = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
    $Dxc = Get-ChildItem -LiteralPath $bin -Directory |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
        Sort-Object { [Version]$_.Name } -Descending |
        ForEach-Object { Join-Path $_.FullName 'x64\dxc.exe' } |
        Where-Object { Test-Path -LiteralPath $_ } |
        Select-Object -First 1
}
if (-not $Dxc) { throw 'DXC not found. Pass the Windows SDK path with -Dxc.' }
$Dxc = (Resolve-Path -LiteralPath $Dxc).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'Visual Studio C++ x64 Build Tools not found.' }
$setup = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
Push-Location -LiteralPath $directory.FullName
try {
    $line = 'call "{0}" > nul && cl.exe /EHsc /W4 /WX /O2 /std:c++20 /UNDEBUG /nologo "{1}\FluidFalls.cpp" && cl.exe /EHsc /W4 /WX /O2 /std:c++20 /UNDEBUG /nologo "{1}\FluidFallsNozzle.cpp"' -f $setup,$tests
    & $env:ComSpec /d /c $line
    if ($LASTEXITCODE -ne 0) { throw "MSVC failed with $LASTEXITCODE." }
    foreach ($name in @('FluidFalls', 'FluidFallsNozzle')) {
        $rows = & ".\$name.exe"
        if ($LASTEXITCODE -ne 0) { throw "$name failed with $LASTEXITCODE." }
        $rows | Set-Content -LiteralPath ".\$name.csv" -Encoding Ascii
        $rows
    }
    & $Dxc -T ps_6_0 -E Main -O3 -WX -Fo Falls.dxil (Join-Path $tests 'FluidFalls.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "DXC failed with $LASTEXITCODE." }
    Get-FileHash -LiteralPath .\Falls.dxil
}
finally {
    Pop-Location
}
