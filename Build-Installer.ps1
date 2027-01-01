[CmdletBinding()]
param([switch]$StageOnly)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$projectRoot = [IO.Path]::GetFullPath($PSScriptRoot)
. (Join-Path $projectRoot 'project_materials.ps1')
$pendingPublication = Join-ProjectMaterialPath $projectRoot 'Workspace\publication-pending.json'
if (Test-Path -LiteralPath $pendingPublication) {
    throw "A preceding publication needs recovery or review before generating another build: $pendingPublication"
}
$payload = Join-ProjectMaterialPath $projectRoot 'Workspace\build\NativePayload'
$prereqs = Join-ProjectMaterialPath $projectRoot 'Workspace\prerequisites'
$stagedRelease = Join-ProjectMaterialPath $projectRoot ("Workspace\release-" + [guid]::NewGuid().ToString('N'))

$runtimeHashes = @{
    'windowsdesktop-runtime-10.0.16-win-x86.exe' = '3ADF9D9441361E5CC1DC220AB89CC94CDF11A0EDFA81991A8C7F543DA555F6A30ED1F024CD873F70267B5D18E20C2AD22CA2833F39AA80AE40AFE571F377E91D'
    'windowsdesktop-runtime-10.0.16-win-x64.exe' = '1E4789B5CAE57483BF4F2F1E8FE7580E0FEC466FB440EEFD39230765B2EED77F32BCBE661CA3BC68450446FFB082798C3E628A0388F53096A738A464BF13D58D'
}
New-Item -ItemType Directory -Path $prereqs -Force | Out-Null
foreach ($file in $runtimeHashes.Keys) {
    $runtimePath = Join-Path $prereqs $file
    if (-not (Test-Path -LiteralPath $runtimePath -PathType Leaf)) {
        $downloadPath = "$runtimePath.download"
        Invoke-WebRequest -UseBasicParsing -Uri "https://builds.dotnet.microsoft.com/dotnet/WindowsDesktop/10.0.16/$file" -OutFile $downloadPath
        if ((Get-FileHash -LiteralPath $downloadPath -Algorithm SHA512).Hash -ne $runtimeHashes[$file]) {
            throw "Unexpected checksum: $downloadPath"
        }
        Move-Item -LiteralPath $downloadPath -Destination $runtimePath
    }
    if ((Get-FileHash -LiteralPath $runtimePath -Algorithm SHA512).Hash -ne $runtimeHashes[$file]) {
        throw "Unexpected checksum: $runtimePath"
    }
}

$candidates = @(
    (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'),
    (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe')
)
$compiler = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if (-not $compiler) {
    $command = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($command) { $compiler = $command.Source }
}
if (-not $compiler) {
    throw 'Inno Setup 6 was not found. Install JRSoftware.InnoSetup and run this script again.'
}

& (Join-Path $projectRoot 'Build-Package.ps1') -PayloadPath $payload
New-Item -ItemType Directory -Path $stagedRelease | Out-Null
$script = Join-Path $projectRoot 'installer\SynTalk-SAPI5.iss'
foreach ($architecture in @('x86', 'x64')) {
    & $compiler '/Qp' "/O$stagedRelease" "/DTargetArch=$architecture" "/DPayloadRoot=$payload" "/DPrereqRoot=$prereqs" $script
    if ($LASTEXITCODE -ne 0) { throw "Inno Setup compilation failed for $architecture." }
}

$installfiles = Join-Path $projectRoot 'installfiles'
$names = @('SynTalk-SAPI5-x86-Setup.exe', 'SynTalk-SAPI5-x64-Setup.exe')
foreach ($name in $names) {
    if (-not (Test-Path -LiteralPath (Join-Path $stagedRelease $name) -PathType Leaf)) {
        throw "Missing release artifact: $name"
    }
    if (-not $StageOnly -and (Test-Path -LiteralPath (Join-Path $installfiles $name))) {
        throw "Move the existing release through the project archive before publishing: $name"
    }
}
if ($StageOnly) {
    Write-Host "Release staged for validation: $stagedRelease"
    return
}
New-Item -ItemType Directory -Path $installfiles -Force | Out-Null
foreach ($name in $names) {
    Move-Item -LiteralPath (Join-Path $stagedRelease $name) -Destination (Join-Path $installfiles $name)
}

Get-ChildItem -LiteralPath $installfiles -File | Select-Object Name, Length
