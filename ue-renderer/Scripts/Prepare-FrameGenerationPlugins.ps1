# Apply VoxGlint HUD hooks to locally installed UE plugins. No vendor source is shipped.
param([string[]]$SelectedPlugins)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$pluginsRoot = Join-Path $PSScriptRoot '..\Plugins\Upscalers'
$utf8 = [Text.UTF8Encoding]::new($false, $true)

function Get-VoxGlintTextHash([string]$Text) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($sha.ComputeHash($utf8.GetBytes($Text))).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function Get-VoxGlintLocalEdit([string]$Source, $Spec) {
    # Coordinates refer to the original file. Lines start at 1, columns at 0.
    # Splice only the specified spans, leaving all other text on the user's machine.
    $lines = $Source.Split([char]10)
    foreach ($edit in ($Spec.edits | Sort-Object line, column -Descending)) {
        $index = [int]$edit.line - 1
        $column = [int]$edit.column
        $count = [int]$edit.remove
        if ($index -lt 0 -or $index -ge $lines.Length -or $column -lt 0 -or $count -lt 0 -or
            $column + $count -gt $lines[$index].Length) {
            throw "Invalid edit for $($Spec.file) at line $($edit.line)."
        }
        $lines[$index] = $lines[$index].Remove($column, $count).Insert($column, ($edit.insert -join [char]10))
    }
    $result = $lines -join [char]10
    if ((Get-VoxGlintTextHash $result) -cne $Spec.patched) {
        throw "VoxGlint HUD edit failed output verification for $($Spec.file)."
    }
    return $result
}

# Validate the entire selection before writing even the first plugin.
$plan = [Collections.Generic.List[object]]::new()
foreach ($name in 'FSR', 'XeSS', 'StreamlineCore') {
    if ($PSBoundParameters.ContainsKey('SelectedPlugins') -and $name -notin $SelectedPlugins) { continue }
    $root = Join-Path $pluginsRoot $name
    $descriptor = Join-Path $root "$name.uplugin"
    if (!(Test-Path -LiteralPath $descriptor -PathType Leaf)) { continue }

    $manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot "FrameGeneration\$name.json") -Encoding UTF8 -Raw | ConvertFrom-Json
    $version = (Get-Content -LiteralPath $descriptor -Encoding UTF8 -Raw | ConvertFrom-Json).VersionName
    if ($manifest.plugin -cne $name -or $manifest.version -cne $version) {
        throw "VoxGlint HUD hooks require $name $($manifest.version), found $version."
    }
    $pluginNewline = [Environment]::NewLine
    foreach ($spec in $manifest.files) {
        if ($spec.file -cnotmatch '^Source/[A-Za-z0-9_]+/(Private|Public)/[A-Za-z0-9_]+\.(h|cpp)$') {
            throw "Invalid $name source path: $($spec.file)"
        }
        $path = Join-Path $root $spec.file
        $original = $null
        $source = ''
        $bom = ''
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            $original = $utf8.GetString([IO.File]::ReadAllBytes($path))
            $source = $original.Replace("`r`n", "`n")
            if ($source.StartsWith([string][char]0xFEFF, [StringComparison]::Ordinal)) {
                $bom = [string][char]0xFEFF
                $source = $source.Substring(1)
            }
            $hash = Get-VoxGlintTextHash $source
            $pluginNewline = if ($original.Contains("`r`n")) { "`r`n" } else { "`n" }
            if ($hash -ceq $spec.patched) { continue }
            if ($hash -cne $spec.original) {
                throw "Unknown or modified $name $version source: $path. Restore the matching plugin or retain your changes separately."
            }
            if ((Get-Item -LiteralPath $path).IsReadOnly) { throw "Read-only plugin source: $path" }
        } elseif ($null -ne $spec.original -or (Test-Path -LiteralPath $path)) {
            throw "Missing or invalid $name source file: $path"
        }
        $edited = Get-VoxGlintLocalEdit $source $spec
        $plan.Add([pscustomobject]@{
            Path = $path; Original = $original; Output = $bom + $edited.Replace("`n", $pluginNewline)
            Backup = "$path.$([Guid]::NewGuid().ToString('N')).bak"
        })
    }
}

# Stage beside each destination so replacement is atomic. Keep backups until all
# files have been written and checked, and never roll back over a concurrent edit.
$applied = [Collections.Generic.List[object]]::new()
try {
    foreach ($item in $plan) {
        $path = $item.Path
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        $stage = "$path.$([Guid]::NewGuid().ToString('N')).tmp"
        try {
            [IO.File]::WriteAllBytes($stage, $utf8.GetBytes($item.Output))
            if ($null -eq $item.Original) {
                [IO.File]::Move($stage, $path)
            } else {
                if (!$item.Original.Equals($utf8.GetString([IO.File]::ReadAllBytes($path)))) {
                    throw "Source changed during HUD preparation: $path"
                }
                [IO.File]::Replace($stage, $path, $item.Backup)
            }
            $applied.Add($item)
            if (!$item.Output.Equals($utf8.GetString([IO.File]::ReadAllBytes($path)))) {
                throw "Failed to verify installed HUD hook: $path"
            }
        } finally {
            if ([IO.File]::Exists($stage)) { [IO.File]::Delete($stage) }
        }
    }
} catch {
    for ($i = $applied.Count - 1; $i -ge 0; --$i) {
        $item = $applied[$i]
        try {
            if (!$item.Output.Equals($utf8.GetString([IO.File]::ReadAllBytes($item.Path)))) {
                throw "Source changed during HUD preparation: $($item.Path)"
            }
            if ($null -eq $item.Original) {
                [IO.File]::Delete($item.Path)
            } else {
                [IO.File]::Replace($item.Backup, $item.Path, $item.Backup + '.tmp')
                [IO.File]::Delete($item.Backup + '.tmp')
            }
        } catch {
            Write-Warning "Could not roll back $($item.Path). Check $($item.Backup). $_"
        }
    }
    throw
}
foreach ($item in $applied) {
    if ([IO.File]::Exists($item.Backup)) { [IO.File]::Delete($item.Backup) }
}
