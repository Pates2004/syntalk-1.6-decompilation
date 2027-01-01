function Join-ProjectMaterialPath {
    param([string]$ProjectRoot, [string]$RelativePath)
    $source = [IO.Path]::GetFullPath($ProjectRoot).TrimEnd('\', '/')
    $parts = $RelativePath -split '[\\/]', 2
    $drive = if ([IO.Directory]::GetLogicalDrives() -contains 'D:\') { 'D:\' } else { 'C:\' }
    $base = $source
    if ($parts[0] -iin @('Forme', 'Workspace', 'Snapshots', 'Trash')) {
        $category = (Get-Culture).TextInfo.ToTitleCase($parts[0].ToLowerInvariant())
        $projectName = [IO.Path]::GetFileName($source)
        $base = [IO.Path]::Combine($drive, 'work', $category, $projectName)
        $RelativePath = if ($parts.Count -eq 2) { $parts[1] } else { '' }
    }
    if ([IO.Path]::IsPathRooted($RelativePath)) { throw "Expected a relative path: $RelativePath" }
    $result = [IO.Path]::GetFullPath([IO.Path]::Combine($base, $RelativePath))
    if ($result -ne $base -and -not $result.StartsWith($base + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "Path escapes the project area: $RelativePath"
    }
    return $result
}

function Test-ProjectMaterialPath {
    param([string]$Path, [string]$ProjectRoot)
    $full = [IO.Path]::GetFullPath($Path)
    $roots = @([IO.Path]::GetFullPath($ProjectRoot).TrimEnd('\', '/'),
               (Join-ProjectMaterialPath $ProjectRoot 'Workspace'))
    foreach ($root in $roots) {
        if ($full.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    return $false
}
