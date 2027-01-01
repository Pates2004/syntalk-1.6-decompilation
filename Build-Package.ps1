[CmdletBinding()]
param([string]$PayloadPath)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'project_materials.ps1')

if (-not $PayloadPath) {
    $PayloadPath = Join-ProjectMaterialPath $PSScriptRoot 'Workspace\build\NativePayload'
}
if (-not (Test-ProjectMaterialPath $PayloadPath $PSScriptRoot)) {
    throw "Invalid staging directory: $PayloadPath"
}

$commonRoot = Join-Path $PayloadPath 'Common'
$voiceData = Join-Path $commonRoot 'runtime'
$runtimeRoot = Join-Path $PSScriptRoot 'Syntalk.LegacyHost\runtime'
New-Item -ItemType Directory -Path $voiceData -Force | Out-Null
foreach ($name in @('pln_11.als', 'pln_22.als')) {
    Copy-Item -LiteralPath (Join-Path $runtimeRoot $name) -Destination $voiceData -Force
}
& (Join-Path $PSScriptRoot 'packaging\Copy-PolishDictionary.ps1') -Destination (Join-Path $voiceData 'client.exp')

$engines = @(
    @{ Arch = 'x64'; Assembly = 'Syntalk.Sapi5Engine' },
    @{ Arch = 'x86'; Assembly = 'Syntalk.Sapi5Engine.x86' }
)
foreach ($engine in $engines) {
    $project = Join-Path $PSScriptRoot "$($engine.Assembly)\$($engine.Assembly).csproj"
    $dest = Join-Path $PayloadPath $engine.Arch
    dotnet build $project -c Release -p:DebugType=None -p:DebugSymbols=false -o $dest
    if ($LASTEXITCODE -ne 0) { throw "Building the $($engine.Arch) engine failed." }
    if (-not (Test-Path -LiteralPath (Join-Path $dest "$($engine.Assembly).comhost.dll") -PathType Leaf)) {
        throw "The $($engine.Arch) COM server was not emitted."
    }
    $panel = Join-Path $PSScriptRoot 'Syntalk.ControlPanel\Syntalk.ControlPanel.csproj'
    $panelOutput = Join-Path $PayloadPath "Panel-$($engine.Arch)"
    dotnet publish $panel -c Release -r "win-$($engine.Arch)" --self-contained false -p:DebugType=None -p:DebugSymbols=false -o $panelOutput
    if ($LASTEXITCODE -ne 0) { throw "Publishing the $($engine.Arch) control panel failed." }
}
& (Join-Path $PSScriptRoot 'packaging\Build-NativeVoice.ps1') -PayloadPath $PayloadPath
& (Join-Path $PSScriptRoot 'packaging\Build-Sonic.ps1') -PayloadPath $PayloadPath
Write-Host "Staged x86 and x64 engines: $PayloadPath"
