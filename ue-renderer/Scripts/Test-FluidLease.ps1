# Standalone CPU policy and offline shader verification only. No Unreal build, world access or GPU dispatch.
[CmdletBinding()]
param(
    [string]$Dxc,
    [string]$Output = (Join-Path $PSScriptRoot '..\Intermediate\FluidLeaseStandalone')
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

    $line = 'call "{0}" > nul && cl.exe /EHsc /W4 /WX /O2 /std:c++20 /UNDEBUG /nologo "{1}\FluidLease.cpp"' -f $setup,$tests
    & $env:ComSpec /d /c $line
    if ($LASTEXITCODE -ne 0) { throw "MSVC failed with $LASTEXITCODE." }
    $rows = & ".\FluidLease.exe"
    if ($LASTEXITCODE -ne 0) { throw "Policy regression failed with $LASTEXITCODE." }
    $rows | Set-Content -LiteralPath ".\FluidLease.csv" -Encoding Ascii
    $rows
    & $Dxc -D MC_LEASE_STANDALONE=1 -T cs_6_0 -E FluidLeaseActivityCS -O3 -WX -Fo FluidLease.dxil (Join-Path $tests '..\Shaders\Private\McFluidLeaseActivity.usf')
    if ($LASTEXITCODE -ne 0) { throw "DXC failed with $LASTEXITCODE." }
    Get-FileHash -LiteralPath .\FluidLease.dxil
}
finally {
    Pop-Location
}
