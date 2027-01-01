[CmdletBinding()]
param([string]$OutputDirectory, [string]$SonicPayload)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'project_materials.ps1')
if (-not $OutputDirectory) {
    $OutputDirectory = Join-ProjectMaterialPath $PSScriptRoot 'installfiles'
}
if (-not (Test-ProjectMaterialPath $OutputDirectory $PSScriptRoot)) {
    throw "Invalid output directory: $OutputDirectory"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)

$work = Join-ProjectMaterialPath $PSScriptRoot 'Workspace\nvda-native\native-port'
New-Item -ItemType Directory -Path $work -Force | Out-Null
$build = Join-ProjectMaterialPath $PSScriptRoot 'Workspace\native-port'
& (Join-Path $PSScriptRoot 'packaging\Build-NativeVoice.ps1')
if (-not $SonicPayload) {
    $SonicPayload = Join-Path $work 'sonic'
    foreach ($architecture in @('x86','x64')) {
        New-Item -ItemType Directory -Force -Path (Join-Path $SonicPayload $architecture) | Out-Null
    }
    & (Join-Path $PSScriptRoot 'packaging\Build-Sonic.ps1') -PayloadPath $SonicPayload
}

Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$sourceRoot = Join-Path $PSScriptRoot 'nvda-addon'
$manifest = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $sourceRoot 'manifest.ini')
$version = [regex]::Match($manifest, '(?m)^version\s*=\s*([0-9.]+)').Groups[1].Value
if (-not $version) { throw 'The add-on manifest is missing its version.' }
$runtimeRoot = Join-Path $PSScriptRoot 'Syntalk.LegacyHost\runtime'
$runtimeFiles = @('pln_11.als', 'pln_22.als')
foreach ($name in $runtimeFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $runtimeRoot $name) -PathType Leaf)) { throw "Missing voice data: $name" }
}

$bundle = Join-Path $OutputDirectory "SynTalk-$version.nvda-addon"
if (Test-Path -LiteralPath $bundle) { throw "The add-on already exists: $bundle" }
$dictionary = Join-Path $work 'client.exp'
& (Join-Path $PSScriptRoot 'packaging\Copy-PolishDictionary.ps1') -Destination $dictionary
$temporary = Join-Path $work ([guid]::NewGuid().ToString('N') + '.nvda-addon')
$archive = [IO.Compression.ZipFile]::Open($temporary, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in Get-ChildItem -LiteralPath $sourceRoot -Recurse -File) {
        if ($file.Extension -notin @('.ini', '.py', '.html')) { continue }
        $relative = $file.FullName.Substring($sourceRoot.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $archive, $file.FullName, $relative, [IO.Compression.CompressionLevel]::Optimal)
    }
    foreach ($architecture in @('x86', 'x64')) {
        $platform = if ($architecture -eq 'x86') { 'Win32' } else { 'x64' }
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,
            (Join-Path $build "$platform\Release\SynTalkNative.dll"), "engine/$architecture/SynTalkNative.dll")
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,
            (Join-Path $SonicPayload "$architecture\SynTalkSonic.dll"), "engine/$architecture/SynTalkSonic.dll")
    }
    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,
        (Join-Path $SonicPayload 'x64\Sonic-LICENSE.txt'), 'engine/Sonic-LICENSE.txt')
    foreach ($name in $runtimeFiles) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $archive, (Join-Path $runtimeRoot $name), "engine/runtime/$name")
    }
    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,
        $dictionary, 'engine/runtime/client.exp', [IO.Compression.CompressionLevel]::Optimal)
}
finally { $archive.Dispose() }
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
Move-Item -LiteralPath $temporary -Destination $bundle
Get-Item -LiteralPath $bundle
