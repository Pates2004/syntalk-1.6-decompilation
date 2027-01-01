param([string]$PayloadPath)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$projectRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $projectRoot 'project_materials.ps1')
$buildRoot = Join-ProjectMaterialPath $projectRoot 'Workspace\native-port'
$source = Join-Path $projectRoot 'Syntalk.Native'

foreach ($architecture in @('x86', 'x64')) {
    $platform = if ($architecture -eq 'x86') { 'Win32' } else { 'x64' }
    $build = Join-Path $buildRoot $platform
    & cmake -S $source -B $build -A $platform '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded' '-DCMAKE_CXX_FLAGS=/W4 /WX'
    if ($LASTEXITCODE -ne 0) { throw "Configuring SynTalk for $architecture failed." }
    & cmake --build $build --config Release --target SynTalkNative
    if ($LASTEXITCODE -ne 0) { throw "Building SynTalk for $architecture failed." }
    if ($PayloadPath) {
        $destination = Join-Path $PayloadPath $architecture
        $library = Join-Path $build 'Release\SynTalkNative.dll'
        New-Item -ItemType Directory -Path $destination -Force | Out-Null
        Copy-Item -LiteralPath $library -Destination $destination -Force
    }
}
