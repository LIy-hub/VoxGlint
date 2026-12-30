$ErrorActionPreference = 'Stop'
$install = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $install) { throw "MSVC C++ build tools required" }
Import-Module "$install\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $install -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'
$test = Join-Path $PSScriptRoot "impact-$([guid]::NewGuid().ToString('N'))"
try {
    & cl.exe /std:c++20 /W4 /WX /EHsc /O2 /nologo "$PSScriptRoot/test_fluid_impacts.cpp" "/Fo$test.obj" "/Fe$test.exe"
    if ($LASTEXITCODE) { throw 'Compile failed' }
    & "$test.exe"
    if ($LASTEXITCODE) { throw "Impact replay failed ($LASTEXITCODE)" }
} finally {
    foreach ($ext in 'obj','exe') {
        if (Test-Path -LiteralPath "$test.$ext") { Remove-Item -LiteralPath "$test.$ext" }
    }
}
$dxc = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\dxc.exe" | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $dxc) { throw 'Windows SDK DXC required for shader unit checks' }
foreach ($stage in 'vs', 'ps') {
    $pixel = [int]($stage -eq 'ps')
    & $dxc.FullName -WX -T "${stage}_6_0" -E $stage.ToUpperInvariant() "-DPIXELSHADER=$pixel" "$PSScriptRoot/test_fluid_impact_shaders.hlsl" | Out-Null
    if ($LASTEXITCODE) { throw "$stage shader unit check failed" }
    Write-Output "DXC $stage passed"
}
